#include "cueframe/ipc/local_bridge_server.hpp"

#include "cueframe/import/pdf_vision_analyzer.hpp"
#include "cueframe/security/security.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <list>
#include <netinet/in.h>
#include <poll.h>
#include <simdjson.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace cueframe::ipc {

namespace {

// RFC 3174 SHA-1 + Base64 used strictly for RFC 6455 WebSocket Sec-WebSocket-Accept calculation.
constexpr std::uint32_t rol32(std::uint32_t value, unsigned int bits) noexcept {
  return (value << bits) | (value >> (32U - bits));
}

std::array<std::uint8_t, 20> sha1_digest(std::string_view input) {
  std::uint32_t h0 = 0x67452301U;
  std::uint32_t h1 = 0xEFCDAB89U;
  std::uint32_t h2 = 0x98BADCFEU;
  std::uint32_t h3 = 0x10325476U;
  std::uint32_t h4 = 0xC3D2E1F0U;

  std::vector<std::uint8_t> msg(input.begin(), input.end());
  const std::uint64_t bit_len = static_cast<std::uint64_t>(msg.size()) * 8ULL;
  msg.push_back(0x80U);
  while ((msg.size() % 64U) != 56U) {
    msg.push_back(0x00U);
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    msg.push_back(static_cast<std::uint8_t>((bit_len >> static_cast<unsigned>(shift)) & 0xFFULL));
  }

  std::array<std::uint32_t, 80> w{};
  for (std::size_t chunk = 0U; chunk < msg.size(); chunk += 64U) {
    for (std::size_t i = 0U; i < 16U; ++i) {
      const std::size_t b = chunk + i * 4U;
      w[i] = (static_cast<std::uint32_t>(msg[b]) << 24U) |
             (static_cast<std::uint32_t>(msg[b + 1U]) << 16U) |
             (static_cast<std::uint32_t>(msg[b + 2U]) << 8U) |
             static_cast<std::uint32_t>(msg[b + 3U]);
    }
    for (std::size_t i = 16U; i < 80U; ++i) {
      w[i] = rol32(w[i - 3U] ^ w[i - 8U] ^ w[i - 14U] ^ w[i - 16U], 1U);
    }

    std::uint32_t a = h0;
    std::uint32_t b = h1;
    std::uint32_t c = h2;
    std::uint32_t d = h3;
    std::uint32_t e = h4;

    for (std::size_t i = 0U; i < 80U; ++i) {
      std::uint32_t f = 0U;
      std::uint32_t k = 0U;
      if (i < 20U) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999U;
      } else if (i < 40U) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1U;
      } else if (i < 60U) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCU;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6U;
      }
      const std::uint32_t temp = rol32(a, 5U) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol32(b, 30U);
      b = a;
      a = temp;
    }

    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  }

  std::array<std::uint8_t, 20> out{};
  const std::array<std::uint32_t, 5> hs = {h0, h1, h2, h3, h4};
  for (std::size_t i = 0U; i < 5U; ++i) {
    out[i * 4U] = static_cast<std::uint8_t>((hs[i] >> 24U) & 0xFFU);
    out[i * 4U + 1U] = static_cast<std::uint8_t>((hs[i] >> 16U) & 0xFFU);
    out[i * 4U + 2U] = static_cast<std::uint8_t>((hs[i] >> 8U) & 0xFFU);
    out[i * 4U + 3U] = static_cast<std::uint8_t>(hs[i] & 0xFFU);
  }
  return out;
}

std::string base64_encode(std::span<const std::uint8_t> bytes) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2U) / 3U) * 4U);

  for (std::size_t i = 0U; i < bytes.size(); i += 3U) {
    const std::uint32_t b0 = bytes[i];
    const std::uint32_t b1 = (i + 1U < bytes.size()) ? bytes[i + 1U] : 0U;
    const std::uint32_t b2 = (i + 2U < bytes.size()) ? bytes[i + 2U] : 0U;
    const std::uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;

    out.push_back(kTable[(triple >> 18U) & 0x3FU]);
    out.push_back(kTable[(triple >> 12U) & 0x3FU]);
    out.push_back((i + 1U < bytes.size()) ? kTable[(triple >> 6U) & 0x3FU] : '=');
    out.push_back((i + 2U < bytes.size()) ? kTable[triple & 0x3FU] : '=');
  }
  return out;
}

std::string compute_websocket_accept(std::string_view client_key) {
  std::string concat(client_key);
  concat += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  const auto digest = sha1_digest(concat);
  return base64_encode(digest);
}

bool set_nonblocking_and_nosigpipe(int fd) noexcept {
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    return false;
  }
#ifdef SO_NOSIGPIPE
  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  return true;
}

std::string trim_ascii(std::string_view sv) {
  std::size_t first = 0U;
  while (first < sv.size() && (sv[first] == ' ' || sv[first] == '\t' || sv[first] == '\r')) {
    ++first;
  }
  std::size_t last = sv.size();
  while (last > first && (sv[last - 1U] == ' ' || sv[last - 1U] == '\t' || sv[last - 1U] == '\r')) {
    --last;
  }
  return std::string(sv.substr(first, last - first));
}

std::string ascii_lower(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (const char c : sv) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

std::string_view guess_mime_type(const std::filesystem::path& p) noexcept {
  const std::string ext = p.extension().string();
  if (ext == ".html") {
    return "text/html; charset=utf-8";
  }
  if (ext == ".css") {
    return "text/css; charset=utf-8";
  }
  if (ext == ".js") {
    return "application/javascript; charset=utf-8";
  }
  if (ext == ".json") {
    return "application/json; charset=utf-8";
  }
  if (ext == ".csv") {
    return "text/csv; charset=utf-8";
  }
  if (ext == ".pdf") {
    return "application/pdf";
  }
  if (ext == ".svg") {
    return "image/svg+xml";
  }
  if (ext == ".png") {
    return "image/png";
  }
  return "application/octet-stream";
}

std::vector<std::uint8_t> encode_ws_frame(std::uint8_t opcode, std::string_view payload) {
  std::vector<std::uint8_t> frame;
  frame.reserve(payload.size() + 10U);
  frame.push_back(static_cast<std::uint8_t>(0x80U | (opcode & 0x0FU)));

  const std::size_t len = payload.size();
  if (len <= 125U) {
    frame.push_back(static_cast<std::uint8_t>(len));
  } else if (len <= 65535U) {
    frame.push_back(126U);
    frame.push_back(static_cast<std::uint8_t>((len >> 8U) & 0xFFU));
    frame.push_back(static_cast<std::uint8_t>(len & 0xFFU));
  } else {
    frame.push_back(127U);
    const auto len64 = static_cast<std::uint64_t>(len);
    for (int shift = 56; shift >= 0; shift -= 8) {
      frame.push_back(
          static_cast<std::uint8_t>((len64 >> static_cast<unsigned>(shift)) & 0xFFULL));
    }
  }

  const auto* ptr = reinterpret_cast<const std::uint8_t*>(payload.data());
  frame.insert(frame.end(), ptr, ptr + payload.size());
  return frame;
}

} // namespace

std::string json_escape(std::string_view raw) {
  std::string out;
  out.reserve(raw.size() + 8U);
  for (const char c : raw) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (static_cast<unsigned char>(c) >= 0x20U) {
        out.push_back(c);
      }
      break;
    }
  }
  return out;
}

struct LocalBridgeServer::Impl {
  enum class ConnMode {
    kHttpHandshake,
    kHttpBody,
    kWebSocketUnauthed,
    kWebSocketAuthed,
    kClosing
  };

  struct ClientConn {
    int id{0};
    int fd{-1};
    ConnMode mode{ConnMode::kHttpHandshake};
    std::vector<std::uint8_t> rx_buf;
    std::vector<std::uint8_t> tx_buf;
    bool close_after_tx{false};
    std::size_t expected_body_len{0U};
    std::string post_path;
    std::string post_query;
    std::string post_filename;
  };

  BridgeServerConfig config;
  std::string session_token;
  int listen_fd{-1};
  std::uint16_t actual_port{0U};
  int next_client_id{1};
  std::vector<ClientConn> clients;

  CommandCallback on_command;
  ClientAuthenticatedCallback on_client_authed;
  HttpPostCallback on_http_post;

  // O(1) LRU cache for rendered 4K PDF page PNGs (bounded by both entry count and memory budget).
  static constexpr std::size_t kMaxPngCacheEntries = 220U;
  static constexpr std::size_t kMaxPngCacheBytes = 160U * 1024U * 1024U;
  using PngLruList = std::list<std::pair<std::string, std::string>>;
  PngLruList pdf_png_lru;
  std::unordered_map<std::string, PngLruList::iterator> pdf_png_index;
  std::size_t pdf_png_cache_bytes{0U};

  explicit Impl(BridgeServerConfig cfg)
      : config(std::move(cfg)), session_token(security::generate_session_token_hex()) {}

  void queue_bytes(ClientConn& c, std::span<const std::uint8_t> data) {
    c.tx_buf.insert(c.tx_buf.end(), data.begin(), data.end());
  }

  void queue_http_response(ClientConn& c, std::string_view status, std::string_view content_type,
                           std::string_view body, std::string_view extra_headers = {},
                           std::string_view cache_control = "no-store") {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "X-Content-Type-Options: nosniff\r\n"
        << "Cache-Control: " << cache_control << "\r\n"
        << "Connection: close\r\n"
        << extra_headers << "\r\n";
    const std::string h = hdr.str();
    queue_bytes(c, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(h.data()),
                                                 h.size()));
    queue_bytes(c, std::span<const std::uint8_t>(
                       reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
    c.close_after_tx = true;
  }

  void handle_http_request(ClientConn& c, std::string_view header_block) {
    const std::size_t line_end = header_block.find("\r\n");
    if (line_end == std::string_view::npos) {
      queue_http_response(c, "400 Bad Request", "text/plain", "Bad Request");
      return;
    }

    const std::string_view req_line = header_block.substr(0U, line_end);
    const std::size_t sp1 = req_line.find(' ');
    const std::size_t sp2 = (sp1 != std::string_view::npos) ? req_line.find(' ', sp1 + 1U)
                                                            : std::string_view::npos;
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
      queue_http_response(c, "400 Bad Request", "text/plain", "Bad Request");
      return;
    }
    const std::string_view method = req_line.substr(0U, sp1);
    if (method != "GET" && method != "POST") {
      queue_http_response(c, "405 Method Not Allowed", "text/plain", "Only GET/POST allowed");
      return;
    }

    std::string_view target_uri = req_line.substr(sp1 + 1U, sp2 - sp1 - 1U);
    std::string_view query_str;
    const std::size_t qpos = target_uri.find('?');
    if (qpos != std::string_view::npos) {
      query_str = target_uri.substr(qpos + 1U);
      target_uri = target_uri.substr(0U, qpos);
    }

    // Parse relevant headers.
    std::string host_hdr;
    std::string upgrade_hdr;
    std::string ws_key_hdr;
    std::string origin_hdr;
    std::string token_hdr;
    std::string filename_hdr;
    std::size_t content_length = 0U;
    bool has_content_length = false;

    std::size_t pos = line_end + 2U;
    while (pos < header_block.size()) {
      const std::size_t next_end = header_block.find("\r\n", pos);
      const std::string_view line =
          (next_end == std::string_view::npos) ? header_block.substr(pos)
                                               : header_block.substr(pos, next_end - pos);
      if (line.empty()) {
        break;
      }
      const std::size_t colon = line.find(':');
      if (colon != std::string_view::npos) {
        const std::string name = ascii_lower(line.substr(0U, colon));
        const std::string val = trim_ascii(line.substr(colon + 1U));
        if (name == "host") {
          host_hdr = ascii_lower(val);
        } else if (name == "upgrade") {
          upgrade_hdr = ascii_lower(val);
        } else if (name == "sec-websocket-key") {
          ws_key_hdr = val;
        } else if (name == "origin") {
          origin_hdr = val;
        } else if (name == "x-cueframe-token") {
          token_hdr = val;
        } else if (name == "x-cueframe-filename") {
          filename_hdr = val;
        } else if (name == "content-length") {
          try {
            content_length = static_cast<std::size_t>(std::stoull(val));
            has_content_length = true;
          } catch (...) {
            queue_http_response(c, "400 Bad Request", "text/plain", "Invalid Content-Length");
            return;
          }
        }
      }
      if (next_end == std::string_view::npos) {
        break;
      }
      pos = next_end + 2U;
    }

    // DNS-rebinding defense: reject non-loopback Host headers.
    if (!host_hdr.empty()) {
      const std::string port_s = std::to_string(actual_port);
      const bool valid_host = (host_hdr == "127.0.0.1" || host_hdr == "localhost" ||
                               host_hdr == ("127.0.0.1:" + port_s) ||
                               host_hdr == ("localhost:" + port_s));
      if (!valid_host) {
        queue_http_response(c, "403 Forbidden", "text/plain", "Forbidden Host");
        return;
      }
    }

    // Branch 0: Authenticated POST /api/* endpoints (Origin + constant-time 256-bit token guard)
    if (method == "POST") {
      if (target_uri.rfind("/api/", 0U) != 0U) {
        queue_http_response(c, "404 Not Found", "application/json", "{\"error\":\"Not Found\"}");
        return;
      }
      const std::string o1 = "http://127.0.0.1:" + std::to_string(actual_port);
      const std::string o2 = "http://localhost:" + std::to_string(actual_port);
      const std::array<std::string_view, 2> allowed = {o1, o2};
      if (!origin_hdr.empty() && !security::validate_origin(origin_hdr, allowed)) {
        queue_http_response(c, "403 Forbidden", "application/json",
                            "{\"error\":\"Forbidden Origin\"}");
        return;
      }
      if (!security::verify_token_constant_time(session_token, token_hdr)) {
        queue_http_response(c, "403 Forbidden", "application/json",
                            "{\"error\":\"Invalid X-Cueframe-Token\"}");
        return;
      }
      constexpr std::size_t kMaxPostBodyBytes = 32U * 1024U * 1024U; // 32 MB cap
      if (has_content_length && content_length > kMaxPostBodyBytes) {
        queue_http_response(c, "413 Payload Too Large", "application/json",
                            "{\"error\":\"Payload exceeds 32 MB limit\"}");
        return;
      }
      c.expected_body_len = has_content_length ? content_length : 0U;
      c.post_path = std::string(target_uri);
      c.post_query = std::string(query_str);
      c.post_filename = std::move(filename_hdr);
      c.mode = ConnMode::kHttpBody;
      return;
    }

    // Branch 1: WebSocket Upgrade on /ws
    if (target_uri == "/ws" && upgrade_hdr == "websocket") {
      const std::string o1 = "http://127.0.0.1:" + std::to_string(actual_port);
      const std::string o2 = "http://localhost:" + std::to_string(actual_port);
      const std::array<std::string_view, 2> allowed = {o1, o2};

      if (!security::validate_origin(origin_hdr, allowed) || ws_key_hdr.empty()) {
        queue_http_response(c, "403 Forbidden", "text/plain", "Forbidden Origin");
        return;
      }

      const std::string accept_key = compute_websocket_accept(ws_key_hdr);
      std::ostringstream resp;
      resp << "HTTP/1.1 101 Switching Protocols\r\n"
           << "Upgrade: websocket\r\n"
           << "Connection: Upgrade\r\n"
           << "Sec-WebSocket-Accept: " << accept_key << "\r\n\r\n";
      const std::string r = resp.str();
      queue_bytes(c, std::span<const std::uint8_t>(
                         reinterpret_cast<const std::uint8_t*>(r.data()), r.size()));
      c.mode = ConnMode::kWebSocketUnauthed;
      return;
    }

    // Branch 1b: Isolated single-page Retina PNG render of a confined PDF page
    // (/deck-pdf-page?asset=slides/arch.pdf&page=1) so browser renders strictly ONE page with
    // full 120fps GPU camera zoom (never multi-page continuous scroll plugin bleed).
#ifdef __APPLE__
    if (target_uri == "/deck-pdf-page") {
      auto read_q = [&](std::string_view key) -> std::string {
        std::size_t p = 0U;
        while (p < query_str.size()) {
          const std::size_t amp = query_str.find('&', p);
          const std::string_view pair = (amp == std::string_view::npos)
                                            ? query_str.substr(p)
                                            : query_str.substr(p, amp - p);
          const std::size_t eq = pair.find('=');
          if (eq != std::string_view::npos && pair.substr(0U, eq) == key) {
            std::string raw(pair.substr(eq + 1U));
            std::string dec;
            dec.reserve(raw.size());
            for (std::size_t i = 0U; i < raw.size(); ++i) {
              if (raw[i] == '%' && i + 2U < raw.size()) {
                const auto hv = [](char ch) -> int {
                  if (ch >= '0' && ch <= '9') return ch - '0';
                  if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
                  if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
                  return -1;
                };
                const int hi = hv(raw[i + 1U]);
                const int lo = hv(raw[i + 2U]);
                if (hi >= 0 && lo >= 0) {
                  dec.push_back(static_cast<char>((hi << 4) | lo));
                  i += 2U;
                  continue;
                }
              }
              dec.push_back(raw[i]);
            }
            return dec;
          }
          if (amp == std::string_view::npos) {
            break;
          }
          p = amp + 1U;
        }
        return {};
      };

      const std::string asset_rel = read_q("asset");
      int page_num = 1;
      const std::string p_str = read_q("page");
      if (!p_str.empty()) {
        try {
          page_num = std::max(1, std::stoi(p_str));
        } catch (...) {
        }
      }
      int req_w = 3840;
      const std::string w_str = read_q("w");
      if (!w_str.empty()) {
        try {
          req_w = std::clamp(std::stoi(w_str), 320, 3840);
        } catch (...) {
        }
      }
      auto confined = security::resolve_confined_path(config.deck_root_dir, asset_rel);
      // Graceful fallback if a saved deck references <stem>.pdf while <stem>_rendered.pdf exists
      if (confined.has_value() && !std::filesystem::is_regular_file(*confined) &&
          confined->extension() == ".pdf") {
        const std::filesystem::path alt =
            confined->parent_path() / (confined->stem().string() + "_rendered.pdf");
        if (std::filesystem::is_regular_file(alt)) {
          confined = alt;
        }
      }
      if (!confined.has_value() || !std::filesystem::is_regular_file(*confined)) {
        queue_http_response(c, "404 Not Found", "text/plain", "PDF not found");
        return;
      }
      std::error_code mtime_ec;
      const auto ftime = std::filesystem::last_write_time(*confined, mtime_ec);
      const long long mtime_ticks =
          mtime_ec ? 0LL : static_cast<long long>(ftime.time_since_epoch().count());
      const std::string cache_key = confined->string() + "#" + std::to_string(page_num) + "@" +
                                    std::to_string(req_w) + ":" + std::to_string(mtime_ticks);
      auto it = pdf_png_index.find(cache_key);
      if (it != pdf_png_index.end()) {
        pdf_png_lru.splice(pdf_png_lru.begin(), pdf_png_lru, it->second);
        queue_http_response(c, "200 OK", "image/png", it->second->second, {},
                            "private, max-age=3600");
        return;
      }
      const auto png_bytes = import::render_pdf_page_to_png(*confined, page_num, req_w);
      if (png_bytes.empty()) {
        queue_http_response(c, "500 Internal Server Error", "text/plain",
                            "PDF page render failed");
        return;
      }
      std::string png_str(reinterpret_cast<const char*>(png_bytes.data()), png_bytes.size());
      const std::size_t entry_bytes = png_str.size();
      while (!pdf_png_lru.empty() && (pdf_png_lru.size() >= kMaxPngCacheEntries ||
                                      pdf_png_cache_bytes + entry_bytes > kMaxPngCacheBytes)) {
        const auto& victim = pdf_png_lru.back();
        pdf_png_cache_bytes =
            (pdf_png_cache_bytes >= victim.second.size()) ? (pdf_png_cache_bytes - victim.second.size()) : 0U;
        pdf_png_index.erase(victim.first);
        pdf_png_lru.pop_back();
      }
      pdf_png_lru.emplace_front(cache_key, std::move(png_str));
      pdf_png_index[cache_key] = pdf_png_lru.begin();
      pdf_png_cache_bytes += entry_bytes;
      queue_http_response(c, "200 OK", "image/png", pdf_png_lru.front().second, {},
                          "private, max-age=3600");
      return;
    }
#endif

    // Branch 2: Static confined UI or Deck asset serving.
    std::optional<std::filesystem::path> resolved_file;
    if (target_uri == "/" || target_uri == "/preview.html") {
      resolved_file = security::resolve_confined_path(config.ui_root_dir, "preview.html");
    } else if (target_uri.rfind("/src/", 0U) == 0U) {
      resolved_file =
          security::resolve_confined_path(config.ui_root_dir, target_uri.substr(1U));
    } else if (target_uri.rfind("/deck-asset/", 0U) == 0U) {
      resolved_file =
          security::resolve_confined_path(config.deck_root_dir, target_uri.substr(12U));
    }

    if (!resolved_file.has_value() || !std::filesystem::is_regular_file(*resolved_file)) {
      queue_http_response(c, "404 Not Found", "text/plain", "Not Found");
      return;
    }

    std::ifstream file(*resolved_file, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
      queue_http_response(c, "404 Not Found", "text/plain", "Cannot open asset");
      return;
    }
    std::ostringstream body;
    body << file.rdbuf();

    std::string extra_hdrs;
    if (resolved_file->extension() == ".html") {
      const std::string port_s = std::to_string(actual_port);
      extra_hdrs = "Content-Security-Policy: default-src 'none'; style-src 'self'; "
                   "script-src 'self'; img-src 'self' data:; object-src 'self'; frame-src 'self'; "
                   "connect-src ws://127.0.0.1:" +
                   port_s + " http://127.0.0.1:" + port_s + ";\r\n";
    }

    queue_http_response(c, "200 OK", guess_mime_type(*resolved_file), body.str(), extra_hdrs);
  }

  void handle_ws_message(ClientConn& c, std::string_view json_text) {
    simdjson::dom::parser parser;
    simdjson::dom::object obj;
    const simdjson::padded_string padded(json_text.data(), json_text.size());
    if (parser.parse(padded).get(obj) != simdjson::SUCCESS) {
      c.mode = ConnMode::kClosing;
      return;
    }

    std::int64_t ver = 0;
    std::string_view type_sv;
    if (obj["v"].get(ver) != simdjson::SUCCESS || ver != 1 ||
        obj["type"].get(type_sv) != simdjson::SUCCESS) {
      c.mode = ConnMode::kClosing;
      return;
    }

    if (c.mode == ConnMode::kWebSocketUnauthed) {
      std::string_view provided_token;
      if (type_sv != "auth" || obj["token"].get(provided_token) != simdjson::SUCCESS ||
          !security::verify_token_constant_time(session_token, provided_token)) {
        const auto close_frame = encode_ws_frame(0x8U, "");
        queue_bytes(c, close_frame);
        c.close_after_tx = true;
        return;
      }
      c.mode = ConnMode::kWebSocketAuthed;
      if (on_client_authed) {
        on_client_authed(c.id);
      }
      return;
    }

    // Authenticated client commands.
    ClientCommandMessage cmd;
    cmd.type = std::string(type_sv);

    std::string_view sv;
    if (obj["slide_id"].get(sv) == simdjson::SUCCESS) {
      cmd.slide_id = std::string(sv);
    }
    if (obj["target_id"].get(sv) == simdjson::SUCCESS) {
      cmd.target_id = std::string(sv);
    }
    if (obj["device_uid"].get(sv) == simdjson::SUCCESS) {
      cmd.device_uid = std::string(sv);
    }
    if (obj["language"].get(sv) == simdjson::SUCCESS) {
      cmd.language = std::string(sv);
    }
    if (obj["canonical"].get(sv) == simdjson::SUCCESS) {
      cmd.canonical = std::string(sv);
    }
    if (obj["alias"].get(sv) == simdjson::SUCCESS) {
      cmd.alias = std::string(sv);
    }
    bool frozen_val = false;
    if (obj["frozen"].get(frozen_val) == simdjson::SUCCESS) {
      cmd.frozen = frozen_val;
    }
    bool enabled_val = true;
    if (obj["enabled"].get(enabled_val) == simdjson::SUCCESS) {
      cmd.enabled = enabled_val;
    }
    double thr_val = 0.78;
    if (obj["threshold"].get(thr_val) == simdjson::SUCCESS) {
      cmd.threshold = static_cast<float>(thr_val);
    }

    if (on_command) {
      on_command(cmd);
    }
  }

  void process_rx_buffer(ClientConn& c) {
    if (c.mode == ConnMode::kHttpHandshake) {
      const std::string_view view(reinterpret_cast<const char*>(c.rx_buf.data()), c.rx_buf.size());
      const std::size_t hdr_end = view.find("\r\n\r\n");
      if (hdr_end == std::string_view::npos) {
        if (c.rx_buf.size() > 16384U) {
          c.mode = ConnMode::kClosing;
        }
        return;
      }
      const std::string hdr_copy(view.substr(0U, hdr_end));
      c.rx_buf.erase(c.rx_buf.begin(),
                     c.rx_buf.begin() + static_cast<std::ptrdiff_t>(hdr_end + 4U));
      handle_http_request(c, hdr_copy);
    }

    if (c.mode == ConnMode::kHttpBody) {
      if (c.rx_buf.size() < c.expected_body_len) {
        return;
      }
      HttpPostRequest req;
      req.path = std::move(c.post_path);
      req.query = std::move(c.post_query);
      req.filename = std::move(c.post_filename);
      req.body.assign(c.rx_buf.begin(),
                      c.rx_buf.begin() + static_cast<std::ptrdiff_t>(c.expected_body_len));
      c.rx_buf.erase(c.rx_buf.begin(),
                     c.rx_buf.begin() + static_cast<std::ptrdiff_t>(c.expected_body_len));
      c.expected_body_len = 0U;

      if (on_http_post) {
        const HttpPostResponse resp = on_http_post(req);
        queue_http_response(c, resp.status, resp.content_type, resp.body);
      } else {
        queue_http_response(c, "501 Not Implemented", "application/json",
                            "{\"error\":\"No POST handler configured\"}");
      }
      c.mode = ConnMode::kHttpHandshake;
      return;
    }

    // Parse zero or more RFC 6455 WebSocket frames.
    while ((c.mode == ConnMode::kWebSocketUnauthed || c.mode == ConnMode::kWebSocketAuthed) &&
           c.rx_buf.size() >= 2U) {
      const std::uint8_t b0 = c.rx_buf[0];
      const std::uint8_t b1 = c.rx_buf[1];
      const std::uint8_t opcode = b0 & 0x0FU;
      const bool masked = (b1 & 0x80U) != 0U;
      if (!masked) {
        // RFC 6455 Section 5.1: server MUST close connection on unmasked client frame.
        c.mode = ConnMode::kClosing;
        return;
      }

      std::uint64_t payload_len = b1 & 0x7FU;
      std::size_t header_len = 2U;
      if (payload_len == 126U) {
        if (c.rx_buf.size() < 4U) {
          return;
        }
        payload_len = (static_cast<std::uint64_t>(c.rx_buf[2]) << 8U) | c.rx_buf[3];
        header_len = 4U;
      } else if (payload_len == 127U) {
        if (c.rx_buf.size() < 10U) {
          return;
        }
        payload_len = 0U;
        for (std::size_t i = 0U; i < 8U; ++i) {
          payload_len = (payload_len << 8U) | c.rx_buf[2U + i];
        }
        header_len = 10U;
      }

      if (payload_len > 65536ULL) {
        c.mode = ConnMode::kClosing;
        return;
      }

      const std::size_t total_frame_len = header_len + 4U + static_cast<std::size_t>(payload_len);
      if (c.rx_buf.size() < total_frame_len) {
        return;
      }

      const std::uint8_t* mask_key = c.rx_buf.data() + header_len;
      std::string payload(static_cast<std::size_t>(payload_len), '\0');
      const std::uint8_t* enc = mask_key + 4U;
      for (std::size_t i = 0U; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(enc[i] ^ mask_key[i & 3U]);
      }

      c.rx_buf.erase(c.rx_buf.begin(),
                     c.rx_buf.begin() + static_cast<std::ptrdiff_t>(total_frame_len));

      if (opcode == 0x8U) {
        c.mode = ConnMode::kClosing;
        return;
      }
      if (opcode == 0x9U) {
        const auto pong = encode_ws_frame(0xAU, payload);
        queue_bytes(c, pong);
      } else if (opcode == 0x1U) {
        handle_ws_message(c, payload);
      }
    }
  }
};

LocalBridgeServer::LocalBridgeServer(BridgeServerConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

LocalBridgeServer::~LocalBridgeServer() { stop(); }

std::string LocalBridgeServer::start() {
  if (impl_->listen_fd >= 0) {
    return {};
  }
  if (!security::validate_loopback_bind(impl_->config.bind_host)) {
    return "Security violation: LocalBridgeServer refuses non-loopback bind host '" +
           impl_->config.bind_host + "'";
  }

  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return "socket() failed";
  }

  int reuse = 1;
  (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  if (!set_nonblocking_and_nosigpipe(fd)) {
    ::close(fd);
    return "fcntl(O_NONBLOCK) failed";
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(impl_->config.port);

  if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
    const std::string err = std::strerror(errno);
    ::close(fd);
    return "bind(127.0.0.1:" + std::to_string(impl_->config.port) + ") failed: " + err;
  }

  if (::listen(fd, 128) < 0) {
    ::close(fd);
    return "listen() failed";
  }

  sockaddr_in bound{};
  socklen_t bound_len = sizeof(bound);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
    impl_->actual_port = ntohs(bound.sin_port);
  } else {
    impl_->actual_port = impl_->config.port;
  }

  impl_->listen_fd = fd;
  return {};
}

void LocalBridgeServer::stop() noexcept {
  if (!impl_) {
    return;
  }
  for (auto& c : impl_->clients) {
    if (c.fd >= 0) {
      ::close(c.fd);
      c.fd = -1;
    }
  }
  impl_->clients.clear();
  if (impl_->listen_fd >= 0) {
    ::close(impl_->listen_fd);
    impl_->listen_fd = -1;
  }
}

void LocalBridgeServer::poll_once(int timeout_ms) {
  if (impl_->listen_fd < 0) {
    return;
  }

  std::vector<pollfd> pfds;
  pfds.reserve(1U + impl_->clients.size());
  pfds.push_back(pollfd{.fd = impl_->listen_fd, .events = POLLIN, .revents = 0});

  for (const auto& c : impl_->clients) {
    short ev = POLLIN;
    if (!c.tx_buf.empty()) {
      ev = static_cast<short>(ev | POLLOUT);
    }
    pfds.push_back(pollfd{.fd = c.fd, .events = ev, .revents = 0});
  }

  const int ready = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
  if (ready <= 0) {
    return;
  }

  // 1. Accept incoming loopback connections.
  if ((pfds[0].revents & POLLIN) != 0) {
    while (true) {
      sockaddr_in caddr{};
      socklen_t clen = sizeof(caddr);
      const int cfd = ::accept(impl_->listen_fd, reinterpret_cast<sockaddr*>(&caddr), &clen);
      if (cfd < 0) {
        break;
      }
      if (!set_nonblocking_and_nosigpipe(cfd)) {
        ::close(cfd);
        continue;
      }
      impl_->clients.push_back(Impl::ClientConn{
          .id = impl_->next_client_id++,
          .fd = cfd,
          .mode = Impl::ConnMode::kHttpHandshake,
          .rx_buf = {},
          .tx_buf = {},
          .close_after_tx = false,
      });
    }
  }

  // 2. Service existing client sockets (64 KB buffer for fast local PDF/PPTX uploads).
  std::vector<std::uint8_t> io_buf(65536U);
  for (std::size_t i = 0U; i < impl_->clients.size() && (i + 1U) < pfds.size(); ++i) {
    auto& c = impl_->clients[i];
    const short rev = pfds[i + 1U].revents;

    if ((rev & (POLLERR | POLLNVAL)) != 0) {
      c.mode = Impl::ConnMode::kClosing;
    }

    if (c.mode != Impl::ConnMode::kClosing && (rev & POLLIN) != 0) {
      while (true) {
        const ssize_t n = ::recv(c.fd, io_buf.data(), io_buf.size(), 0);
        if (n < 0) {
          if (errno != EAGAIN && errno != EWOULDBLOCK) {
            c.mode = Impl::ConnMode::kClosing;
          }
          break;
        }
        if (n == 0) {
          c.mode = Impl::ConnMode::kClosing;
          break;
        }
        c.rx_buf.insert(c.rx_buf.end(), io_buf.data(), io_buf.data() + n);
        impl_->process_rx_buffer(c);
        if (c.mode == Impl::ConnMode::kClosing || c.close_after_tx) {
          break;
        }
      }
    } else if ((rev & POLLHUP) != 0 && c.tx_buf.empty()) {
      c.mode = Impl::ConnMode::kClosing;
    }

    while (c.mode != Impl::ConnMode::kClosing && !c.tx_buf.empty()) {
      const ssize_t sent = ::send(c.fd, c.tx_buf.data(), c.tx_buf.size(), 0);
      if (sent > 0) {
        c.tx_buf.erase(c.tx_buf.begin(), c.tx_buf.begin() + sent);
        if (c.tx_buf.empty() && c.close_after_tx) {
          c.mode = Impl::ConnMode::kClosing;
        }
      } else {
        if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          c.mode = Impl::ConnMode::kClosing;
        }
        break;
      }
    }
  }

  // 2b. Flush any newly broadcast frames across ALL clients immediately (e.g. Presenter -> Stage)
  for (auto& c : impl_->clients) {
    while (c.mode != Impl::ConnMode::kClosing && !c.tx_buf.empty()) {
      const ssize_t sent = ::send(c.fd, c.tx_buf.data(), c.tx_buf.size(), 0);
      if (sent > 0) {
        c.tx_buf.erase(c.tx_buf.begin(), c.tx_buf.begin() + sent);
        if (c.tx_buf.empty() && c.close_after_tx) {
          c.mode = Impl::ConnMode::kClosing;
        }
      } else {
        if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          c.mode = Impl::ConnMode::kClosing;
        }
        break;
      }
    }
  }

  // 3. Reap closed connections.
  impl_->clients.erase(
      std::remove_if(impl_->clients.begin(), impl_->clients.end(),
                     [](Impl::ClientConn& c) {
                       if (c.mode == Impl::ConnMode::kClosing) {
                         if (c.fd >= 0) {
                           ::close(c.fd);
                           c.fd = -1;
                         }
                         return true;
                       }
                       return false;
                     }),
      impl_->clients.end());
}

void LocalBridgeServer::send_to_client(int client_id, std::string_view json_payload) {
  const auto frame = encode_ws_frame(0x1U, json_payload);
  for (auto& c : impl_->clients) {
    if (c.id == client_id && c.mode == Impl::ConnMode::kWebSocketAuthed) {
      impl_->queue_bytes(c, frame);
      break;
    }
  }
}

void LocalBridgeServer::broadcast_json(std::string_view json_payload) {
  const auto frame = encode_ws_frame(0x1U, json_payload);
  for (auto& c : impl_->clients) {
    if (c.mode == Impl::ConnMode::kWebSocketAuthed) {
      impl_->queue_bytes(c, frame);
    }
  }
}

void LocalBridgeServer::set_on_command(CommandCallback cb) { impl_->on_command = std::move(cb); }

void LocalBridgeServer::set_on_client_authenticated(ClientAuthenticatedCallback cb) {
  impl_->on_client_authed = std::move(cb);
}

void LocalBridgeServer::set_on_http_post(HttpPostCallback cb) {
  impl_->on_http_post = std::move(cb);
}

std::uint16_t LocalBridgeServer::bound_port() const noexcept { return impl_->actual_port; }

const std::string& LocalBridgeServer::session_token() const noexcept {
  return impl_->session_token;
}

std::string LocalBridgeServer::launch_url() const {
  return "http://127.0.0.1:" + std::to_string(impl_->actual_port) + "/?token=" +
         impl_->session_token;
}

std::size_t LocalBridgeServer::authenticated_client_count() const noexcept {
  std::size_t n = 0U;
  for (const auto& c : impl_->clients) {
    if (c.mode == Impl::ConnMode::kWebSocketAuthed) {
      ++n;
    }
  }
  return n;
}

} // namespace cueframe::ipc
