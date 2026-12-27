#include "deckavox/deck/deck_loader.hpp"
#include "deckavox/ipc/local_bridge_server.hpp"
#include "deckavox/ipc/studio_api.hpp"
#include "test_harness.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#ifndef DECKAVOX_SOURCE_DIR
#define DECKAVOX_SOURCE_DIR "."
#endif

namespace {

int connect_loopback(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

std::vector<std::uint8_t> build_masked_client_ws_frame(std::string_view text) {
  const std::array<std::uint8_t, 4> mask = {0x37U, 0xFAU, 0x21U, 0x3DU};
  std::vector<std::uint8_t> f;
  f.push_back(0x81U); // FIN | TEXT

  const std::size_t len = text.size();
  if (len <= 125U) {
    f.push_back(static_cast<std::uint8_t>(0x80U | len));
  } else {
    f.push_back(static_cast<std::uint8_t>(0x80U | 126U));
    f.push_back(static_cast<std::uint8_t>((len >> 8U) & 0xFFU));
    f.push_back(static_cast<std::uint8_t>(len & 0xFFU));
  }

  f.insert(f.end(), mask.begin(), mask.end());
  for (std::size_t i = 0U; i < len; ++i) {
    f.push_back(static_cast<std::uint8_t>(static_cast<std::uint8_t>(text[i]) ^ mask[i & 3U]));
  }
  return f;
}

} // namespace

DECKAVOX_TEST(local_bridge_server_rejects_non_loopback_and_escapes_json) {
  deckavox::ipc::LocalBridgeServer bad_srv({
      .bind_host = "0.0.0.0",
      .port = 0U,
      .ui_root_dir = ".",
      .deck_root_dir = ".",
  });
  const std::string err = bad_srv.start();
  CF_REQUIRE(!err.empty());

  CF_REQUIRE_EQ(deckavox::ipc::json_escape("a\"b\\c\n"), std::string("a\\\"b\\\\c\\n"));
}

DECKAVOX_TEST(local_bridge_server_http_csp_ws_origin_auth_and_bidirectional_ipc) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  deckavox::ipc::LocalBridgeServer srv({
      .bind_host = "127.0.0.1",
      .port = 0U,
      .ui_root_dir = repo_root / "ui",
      .deck_root_dir = repo_root / "examples",
  });

  const std::string start_err = srv.start();
  if (!start_err.empty()) {
    // Restricted CI sandboxes that forbid AF_INET loopback bind return Operation not permitted.
    if (start_err.find("Operation not permitted") != std::string::npos) {
      return;
    }
    CF_REQUIRE(start_err.empty());
  }

  const std::uint16_t port = srv.bound_port();
  CF_REQUIRE(port > 0U);

  int authed_id = 0;
  std::string received_focus_target;
  srv.set_on_client_authenticated([&](int cid) { authed_id = cid; });
  srv.set_on_command([&](const deckavox::ipc::ClientCommandMessage& cmd) {
    if (cmd.type == "manual_focus") {
      received_focus_target = cmd.target_id;
    }
  });

  // 1. Confined HTTP GET / returns 200 OK + Content-Security-Policy, while traversal returns 404.
  {
    const int http_fd = connect_loopback(port);
    CF_REQUIRE(http_fd >= 0);
    const std::string req = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    CF_REQUIRE(::send(http_fd, req.data(), req.size(), 0) > 0);
    for (int i = 0; i < 10; ++i) {
      srv.poll_once(5);
    }
    std::array<char, 4096> buf{};
    const ssize_t n = ::recv(http_fd, buf.data(), buf.size() - 1U, 0);
    CF_REQUIRE(n > 0);
    const std::string resp(buf.data(), static_cast<std::size_t>(n));
    CF_REQUIRE(resp.find("200 OK") != std::string::npos);
    CF_REQUIRE(resp.find("Content-Security-Policy:") != std::string::npos);
    ::close(http_fd);
  }

  // 2. WebSocket upgrade from untrusted Origin is rejected with 403 Forbidden.
  {
    const int evil_fd = connect_loopback(port);
    CF_REQUIRE(evil_fd >= 0);
    const std::string evil_req = "GET /ws HTTP/1.1\r\n"
                                 "Host: 127.0.0.1\r\n"
                                 "Upgrade: websocket\r\n"
                                 "Connection: Upgrade\r\n"
                                 "Origin: https://evil.example.com\r\n"
                                 "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    CF_REQUIRE(::send(evil_fd, evil_req.data(), evil_req.size(), 0) > 0);
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }
    std::array<char, 1024> buf{};
    const ssize_t n = ::recv(evil_fd, buf.data(), buf.size() - 1U, 0);
    CF_REQUIRE(n > 0);
    const std::string resp(buf.data(), static_cast<std::size_t>(n));
    CF_REQUIRE(resp.find("403 Forbidden") != std::string::npos);
    ::close(evil_fd);
  }

  // 3. Valid Origin + RFC 6455 Handshake + 256-bit Token Auth + Bidirectional Messaging.
  {
    const int ws_fd = connect_loopback(port);
    CF_REQUIRE(ws_fd >= 0);
    const std::string ws_req = "GET /ws HTTP/1.1\r\n"
                               "Host: 127.0.0.1:" +
                               std::to_string(port) +
                               "\r\n"
                               "Upgrade: websocket\r\n"
                               "Connection: Upgrade\r\n"
                               "Origin: http://127.0.0.1:" +
                               std::to_string(port) +
                               "\r\n"
                               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    CF_REQUIRE(::send(ws_fd, ws_req.data(), ws_req.size(), 0) > 0);
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }

    std::array<char, 1024> hs_buf{};
    const ssize_t hs_n = ::recv(ws_fd, hs_buf.data(), hs_buf.size() - 1U, 0);
    CF_REQUIRE(hs_n > 0);
    const std::string hs_resp(hs_buf.data(), static_cast<std::size_t>(hs_n));
    // RFC 6455 standard Sec-WebSocket-Accept vector for "dGhlIHNhbXBsZSBub25jZQ==":
    CF_REQUIRE(hs_resp.find("101 Switching Protocols") != std::string::npos);
    CF_REQUIRE(hs_resp.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);

    const std::string auth_json =
        "{\"v\":1,\"type\":\"auth\",\"token\":\"" + srv.session_token() + "\"}";
    const auto auth_frame = build_masked_client_ws_frame(auth_json);
    CF_REQUIRE(::send(ws_fd, auth_frame.data(), auth_frame.size(), 0) > 0);
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }
    CF_REQUIRE(authed_id > 0);
    CF_REQUIRE_EQ(srv.authenticated_client_count(), 1U);

    const auto cmd_frame = build_masked_client_ws_frame(
        "{\"v\":1,\"type\":\"manual_focus\",\"target_id\":\"code-sync-barrier\"}");
    CF_REQUIRE(::send(ws_fd, cmd_frame.data(), cmd_frame.size(), 0) > 0);
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }
    CF_REQUIRE_EQ(received_focus_target, std::string("code-sync-barrier"));

    srv.broadcast_json("{\"v\":1,\"type\":\"reset_focus\",\"ts_ms\":100}");
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }
    std::array<std::uint8_t, 256> rx{};
    const ssize_t rn = ::recv(ws_fd, rx.data(), rx.size(), 0);
    CF_REQUIRE(rn > 2);
    CF_REQUIRE_EQ(rx[0], static_cast<std::uint8_t>(0x81U));
    const std::size_t plen = rx[1] & 0x7FU;
    const std::string server_json(reinterpret_cast<const char*>(rx.data() + 2), plen);
    CF_REQUIRE(server_json.find("reset_focus") != std::string::npos);

    ::close(ws_fd);
  }

  // 4. Authenticated POST /api/* rejects invalid X-Deckavox-Token (403) and accepts valid token (200).
  {
    std::string received_body;
    srv.set_on_http_post([&](const deckavox::ipc::HttpPostRequest& req) {
      received_body.assign(req.body.begin(), req.body.end());
      return deckavox::ipc::HttpPostResponse{
          .status = "200 OK",
          .content_type = "application/json",
          .body = "{\"ok\":true}",
      };
    });

    const int bad_post_fd = connect_loopback(port);
    CF_REQUIRE(bad_post_fd >= 0);
    const std::string bad_post = "POST /api/save-deck HTTP/1.1\r\n"
                                 "Host: 127.0.0.1\r\n"
                                 "X-Deckavox-Token: wrong-token\r\n"
                                 "Content-Length: 2\r\n\r\n{}";
    CF_REQUIRE(::send(bad_post_fd, bad_post.data(), bad_post.size(), 0) > 0);
    for (int i = 0; i < 5; ++i) {
      srv.poll_once(5);
    }
    std::array<char, 512> resp_buf{};
    const ssize_t bn = ::recv(bad_post_fd, resp_buf.data(), resp_buf.size() - 1U, 0);
    CF_REQUIRE(bn > 0);
    CF_REQUIRE(std::string(resp_buf.data(), static_cast<std::size_t>(bn)).find("403 Forbidden") !=
               std::string::npos);
    ::close(bad_post_fd);

    const int ok_post_fd = connect_loopback(port);
    CF_REQUIRE(ok_post_fd >= 0);
    const std::string ok_post = "POST /api/save-deck HTTP/1.1\r\n"
                                "Host: 127.0.0.1\r\n"
                                "X-Deckavox-Token: " +
                                srv.session_token() +
                                "\r\n"
                                "Content-Length: 11\r\n\r\n{\"test\":42}";
    CF_REQUIRE(::send(ok_post_fd, ok_post.data(), ok_post.size(), 0) > 0);
    for (int i = 0; i < 8; ++i) {
      srv.poll_once(5);
    }
    const ssize_t gn = ::recv(ok_post_fd, resp_buf.data(), resp_buf.size() - 1U, 0);
    CF_REQUIRE(gn > 0);
    CF_REQUIRE(std::string(resp_buf.data(), static_cast<std::size_t>(gn)).find("200 OK") !=
               std::string::npos);
    CF_REQUIRE_EQ(received_body, std::string("{\"test\":42}"));
    ::close(ok_post_fd);
  }

  srv.stop();
}

DECKAVOX_TEST(studio_api_save_deck_unique_overwrite_and_orphan_import_cleanup) {
  const std::filesystem::path tmp_root =
      std::filesystem::temp_directory_path() / "deckavox_studio_api_safety_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_root, ec);
  std::filesystem::create_directories(tmp_root / "imports", ec);

  // Create two import assets: one referenced by our deck, one orphaned.
  const std::filesystem::path live_pdf = tmp_root / "imports" / "live_talk.pdf";
  const std::filesystem::path orphan_pdf = tmp_root / "imports" / "orphan_old.pdf";
  {
    std::ofstream f1(live_pdf, std::ios::binary);
    f1 << "%PDF-1.4\n%%EOF\n";
    std::ofstream f2(orphan_pdf, std::ios::binary);
    f2 << "%PDF-1.4\n%%EOF\n";
  }

  const std::string deck_json = R"({
    "schema_version": "1.0",
    "id": "safety-demo",
    "title": "Safety Demo",
    "theme": "studio-dark",
    "language": "en",
    "slides": [{
      "id": "s1",
      "title": "Slide 1",
      "layout": "single",
      "hotwords": [],
      "elements": [{
        "id": "pdf-1",
        "type": "pdf_hotspot",
        "asset_path": "imports/live_talk.pdf",
        "page": 1,
        "targets": []
      }]
    }]
  })";

  const auto loaded = deckavox::deck::load_deck_from_string(deck_json, tmp_root, true);
  CF_REQUIRE(loaded.ok());

  deckavox::deck::Deck deck = *loaded.deck;
  std::string raw_json = deck_json;
  std::filesystem::path deck_file = tmp_root / "safety.dvox";
  std::size_t slide_idx = 0U;
  int deck_changed_calls = 0;

  deckavox::ipc::StudioApiContext ctx{
      .deck = deck,
      .raw_deck_json = raw_json,
      .deck_file_path = deck_file,
      .slide_idx = slide_idx,
      .activate_slide = [&](std::size_t) {},
      .send_full_sync = [&](int, bool) {},
      .on_deck_changed = [&]() { ++deck_changed_calls; },
  };

  auto make_save_req = [&](std::string q) {
    return deckavox::ipc::HttpPostRequest{
        .path = "/api/save-deck",
        .query = std::move(q),
        .filename = "",
        .body = std::vector<std::uint8_t>(deck_json.begin(), deck_json.end()),
    };
  };

  // 1. unique=1 creates distinct .dvox archives and prunes orphaned imports (keeping live_talk.pdf!)
  const auto r1 = deckavox::ipc::handle_studio_api_post(make_save_req("save_as=talk&unique=1"), ctx);
  CF_REQUIRE_EQ(r1.status, std::string("200 OK"));
  CF_REQUIRE(r1.body.find("\"saved_file\":\"talk.dvox\"") != std::string::npos);
  CF_REQUIRE(std::filesystem::exists(tmp_root / "talk.dvox"));
  CF_REQUIRE(std::filesystem::exists(live_pdf));
  CF_REQUIRE(!std::filesystem::exists(orphan_pdf));
  CF_REQUIRE(deck_changed_calls >= 1);

  const auto r2 = deckavox::ipc::handle_studio_api_post(make_save_req("save_as=talk&unique=1"), ctx);
  CF_REQUIRE_EQ(r2.status, std::string("200 OK"));
  CF_REQUIRE(r2.body.find("\"saved_file\":\"talk-2.dvox\"") != std::string::npos);
  CF_REQUIRE(std::filesystem::exists(tmp_root / "talk-2.dvox"));

  // 2. overwrite=0 MUST refuse overwriting existing .dvox with 409 Conflict!
  const auto r3 =
      deckavox::ipc::handle_studio_api_post(make_save_req("save_as=talk&overwrite=0"), ctx);
  CF_REQUIRE_EQ(r3.status, std::string("409 Conflict"));
  CF_REQUIRE(r3.body.find("\"code\":\"exists\"") != std::string::npos);

  // 3. Explicit overwrite=1 succeeds cleanly
  const auto r4 =
      deckavox::ipc::handle_studio_api_post(make_save_req("save_as=talk&overwrite=1"), ctx);
  CF_REQUIRE_EQ(r4.status, std::string("200 OK"));

  std::filesystem::remove_all(tmp_root, ec);
}
