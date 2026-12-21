#include "cueframe/import/slide_importer.hpp"

#include "cueframe/ipc/local_bridge_server.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <zlib.h>

namespace cueframe::import {

namespace {

constexpr std::size_t kMaxZipEntries = 512U;
constexpr std::size_t kMaxEntryUncompressedBytes = 8U * 1024U * 1024U; // 8 MB per XML/entry

std::uint16_t read_le16(std::span<const std::uint8_t> buf, std::size_t off) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(buf[off]) |
                                    (static_cast<std::uint16_t>(buf[off + 1U]) << 8U));
}

std::uint32_t read_le32(std::span<const std::uint8_t> buf, std::size_t off) noexcept {
  return static_cast<std::uint32_t>(buf[off]) |
         (static_cast<std::uint32_t>(buf[off + 1U]) << 8U) |
         (static_cast<std::uint32_t>(buf[off + 2U]) << 16U) |
         (static_cast<std::uint32_t>(buf[off + 3U]) << 24U);
}

std::string slugify_id(std::string_view raw, std::string_view fallback) {
  std::string out;
  out.reserve(std::min<std::size_t>(raw.size(), 48U));
  bool prev_dash = true;
  for (const char c : raw) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0) {
      out.push_back(static_cast<char>(std::tolower(uc)));
      prev_dash = false;
    } else if (!prev_dash && out.size() < 46U) {
      out.push_back('-');
      prev_dash = true;
    }
    if (out.size() >= 48U) {
      break;
    }
  }
  while (!out.empty() && out.back() == '-') {
    out.pop_back();
  }
  if (out.size() < 2U) {
    return std::string(fallback);
  }
  return out;
}

std::string trim_ws(std::string_view s) {
  std::size_t a = 0U;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])) != 0) {
    ++a;
  }
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1U])) != 0) {
    --b;
  }
  return std::string(s.substr(a, b - a));
}

std::string ascii_lower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

std::string decode_xml_entities(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (std::size_t i = 0U; i < raw.size(); ++i) {
    if (raw[i] == '&') {
      if (raw.substr(i, 5U) == "&amp;") {
        out.push_back('&');
        i += 4U;
        continue;
      }
      if (raw.substr(i, 4U) == "&lt;") {
        out.push_back('<');
        i += 3U;
        continue;
      }
      if (raw.substr(i, 4U) == "&gt;") {
        out.push_back('>');
        i += 3U;
        continue;
      }
      if (raw.substr(i, 6U) == "&quot;") {
        out.push_back('"');
        i += 5U;
        continue;
      }
      if (raw.substr(i, 6U) == "&apos;") {
        out.push_back('\'');
        i += 5U;
        continue;
      }
    }
    out.push_back(raw[i]);
  }
  return out;
}

// Extracts all inner text segments between <tag...>...</tag> (handles namespace prefixes).
std::vector<std::string> extract_xml_tag_texts(std::string_view xml, std::string_view tag_name) {
  std::vector<std::string> out;
  const std::string open_prefix = "<" + std::string(tag_name);
  const std::string close_tag = "</" + std::string(tag_name) + ">";
  std::size_t pos = 0U;
  while (pos < xml.size()) {
    const std::size_t start = xml.find(open_prefix, pos);
    if (start == std::string_view::npos) {
      break;
    }
    const std::size_t after_name = start + open_prefix.size();
    if (after_name < xml.size() && xml[after_name] != '>' && xml[after_name] != ' ' &&
        xml[after_name] != '/') {
      pos = after_name;
      continue;
    }
    const std::size_t gt = xml.find('>', after_name);
    if (gt == std::string_view::npos) {
      break;
    }
    if (gt > 0U && xml[gt - 1U] == '/') {
      pos = gt + 1U;
      continue;
    }
    const std::size_t end = xml.find(close_tag, gt + 1U);
    if (end == std::string_view::npos) {
      break;
    }
    out.push_back(decode_xml_entities(xml.substr(gt + 1U, end - (gt + 1U))));
    pos = end + close_tag.size();
  }
  return out;
}

// Extracts raw inner blocks between <tag...> and </tag>.
std::vector<std::string_view> extract_xml_blocks(std::string_view xml, std::string_view tag_name) {
  std::vector<std::string_view> out;
  const std::string open_prefix = "<" + std::string(tag_name);
  const std::string close_tag = "</" + std::string(tag_name) + ">";
  std::size_t pos = 0U;
  while (pos < xml.size()) {
    const std::size_t start = xml.find(open_prefix, pos);
    if (start == std::string_view::npos) {
      break;
    }
    const std::size_t after_name = start + open_prefix.size();
    if (after_name < xml.size() && xml[after_name] != '>' && xml[after_name] != ' ') {
      pos = after_name;
      continue;
    }
    const std::size_t gt = xml.find('>', after_name);
    if (gt == std::string_view::npos) {
      break;
    }
    const std::size_t end = xml.find(close_tag, gt + 1U);
    if (end == std::string_view::npos) {
      break;
    }
    out.push_back(xml.substr(gt + 1U, end - (gt + 1U)));
    pos = end + close_tag.size();
  }
  return out;
}

// Minimal, zero-subprocess ZIP reader supporting Stored (0) and Deflate (8) via system zlib.
bool extract_zip_entries(std::span<const std::uint8_t> zip,
                         std::unordered_map<std::string, std::string>& files_out,
                         std::string& err_out) {
  if (zip.size() < 22U) {
    err_out = "File is too small to be a valid ZIP/PPTX archive";
    return false;
  }

  // Locate End of Central Directory (EOCD) signature 0x06054b50 from the tail.
  std::size_t eocd_pos = std::string::npos;
  const std::size_t min_scan = (zip.size() > 65557U) ? (zip.size() - 65557U) : 0U;
  for (std::size_t p = zip.size() - 22U;; --p) {
    if (read_le32(zip, p) == 0x06054b50U) {
      eocd_pos = p;
      break;
    }
    if (p == min_scan) {
      break;
    }
  }
  if (eocd_pos == std::string::npos) {
    err_out = "Invalid PPTX/ZIP archive (missing EOCD header)";
    return false;
  }

  const std::uint16_t entry_count = read_le16(zip, eocd_pos + 10U);
  const std::uint32_t cd_size = read_le32(zip, eocd_pos + 12U);
  const std::uint32_t cd_offset = read_le32(zip, eocd_pos + 16U);

  if (entry_count > kMaxZipEntries || static_cast<std::size_t>(cd_offset) + cd_size > zip.size()) {
    err_out = "PPTX archive exceeds safety limits or has truncated central directory";
    return false;
  }

  std::size_t cursor = cd_offset;
  for (std::uint16_t idx = 0U; idx < entry_count; ++idx) {
    if (cursor + 46U > zip.size() || read_le32(zip, cursor) != 0x02014b50U) {
      break;
    }
    const std::uint16_t method = read_le16(zip, cursor + 10U);
    const std::uint32_t comp_size = read_le32(zip, cursor + 20U);
    const std::uint32_t uncomp_size = read_le32(zip, cursor + 24U);
    const std::uint16_t name_len = read_le16(zip, cursor + 28U);
    const std::uint16_t extra_len = read_le16(zip, cursor + 30U);
    const std::uint16_t comment_len = read_le16(zip, cursor + 32U);
    const std::uint32_t local_hdr_off = read_le32(zip, cursor + 42U);

    if (cursor + 46U + name_len > zip.size()) {
      break;
    }
    const std::string name(reinterpret_cast<const char*>(zip.data() + cursor + 46U), name_len);
    cursor += 46U + name_len + extra_len + comment_len;

    // Only extract relevant XML files and reject path-traversal entries.
    if (name.find("..") != std::string::npos || uncomp_size > kMaxEntryUncompressedBytes) {
      continue;
    }
    const bool interesting = (name.rfind("ppt/slides/", 0U) == 0U ||
                              name.rfind("ppt/charts/", 0U) == 0U ||
                              name == "ppt/presentation.xml");
    if (!interesting) {
      continue;
    }

    if (static_cast<std::size_t>(local_hdr_off) + 30U > zip.size() ||
        read_le32(zip, local_hdr_off) != 0x04034b50U) {
      continue;
    }
    const std::uint16_t lh_name_len = read_le16(zip, local_hdr_off + 26U);
    const std::uint16_t lh_extra_len = read_le16(zip, local_hdr_off + 28U);
    const std::size_t data_off = static_cast<std::size_t>(local_hdr_off) + 30U + lh_name_len + lh_extra_len;
    if (data_off + comp_size > zip.size()) {
      continue;
    }

    if (method == 0U) {
      files_out[name] =
          std::string(reinterpret_cast<const char*>(zip.data() + data_off), comp_size);
    } else if (method == 8U) {
      std::string out(uncomp_size, '\0');
      z_stream zs{};
      if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        continue;
      }
      zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(zip.data() + data_off));
      zs.avail_in = static_cast<uInt>(comp_size);
      zs.next_out = reinterpret_cast<Bytef*>(out.data());
      zs.avail_out = static_cast<uInt>(out.size());
      const int ret = inflate(&zs, Z_FINISH);
      const std::size_t produced = zs.total_out;
      inflateEnd(&zs);
      if (ret == Z_STREAM_END || ret == Z_OK) {
        out.resize(produced);
        files_out[name] = std::move(out);
      }
    }
  }
  return true;
}

struct ParsedOoxmlChart {
  std::string title;
  std::vector<std::string> x_categories;
  struct Series {
    std::string name;
    std::vector<double> values;
  };
  std::vector<Series> series;
};

bool parse_ooxml_chart(std::string_view chart_xml, ParsedOoxmlChart& out) {
  const auto title_blocks = extract_xml_blocks(chart_xml, "c:title");
  if (!title_blocks.empty()) {
    const auto ts = extract_xml_tag_texts(title_blocks.front(), "a:t");
    for (const auto& t : ts) {
      out.title += t;
    }
    out.title = trim_ws(out.title);
  }

  const auto ser_blocks = extract_xml_blocks(chart_xml, "c:ser");
  int ser_idx = 0;
  for (std::string_view ser_xml : ser_blocks) {
    ++ser_idx;
    ParsedOoxmlChart::Series s;

    const auto tx_blocks = extract_xml_blocks(ser_xml, "c:tx");
    if (!tx_blocks.empty()) {
      const auto vs = extract_xml_tag_texts(tx_blocks.front(), "c:v");
      if (!vs.empty()) {
        s.name = trim_ws(vs.front());
      }
    }
    if (s.name.empty()) {
      s.name = "Series_" + std::to_string(ser_idx);
    }

    if (out.x_categories.empty()) {
      auto cat_blocks = extract_xml_blocks(ser_xml, "c:cat");
      if (cat_blocks.empty()) {
        cat_blocks = extract_xml_blocks(ser_xml, "c:xVal");
      }
      if (!cat_blocks.empty()) {
        out.x_categories = extract_xml_tag_texts(cat_blocks.front(), "c:v");
      }
    }

    auto val_blocks = extract_xml_blocks(ser_xml, "c:val");
    if (val_blocks.empty()) {
      val_blocks = extract_xml_blocks(ser_xml, "c:yVal");
    }
    if (!val_blocks.empty()) {
      const auto raw_vals = extract_xml_tag_texts(val_blocks.front(), "c:v");
      for (const std::string& rv : raw_vals) {
        try {
          s.values.push_back(std::stod(rv));
        } catch (...) {
          s.values.push_back(0.0);
        }
      }
    }

    if (!s.values.empty()) {
      out.series.push_back(std::move(s));
    }
  }

  if (out.series.empty()) {
    return false;
  }
  const std::size_t n_pts = out.series.front().values.size();
  if (out.x_categories.size() < n_pts) {
    for (std::size_t i = out.x_categories.size(); i < n_pts; ++i) {
      out.x_categories.push_back(std::to_string(i + 1U));
    }
  }
  return n_pts >= 2U;
}

std::string build_csv_from_ooxml_chart(const ParsedOoxmlChart& ch) {
  std::ostringstream oss;
  oss << "x";
  for (std::size_t i = 0U; i < ch.series.size(); ++i) {
    oss << "," << slugify_id(ch.series[i].name, "series_" + std::to_string(i + 1U));
  }
  oss << "\n";

  const std::size_t rows = ch.series.front().values.size();
  for (std::size_t r = 0U; r < rows; ++r) {
    std::string x_clean = (r < ch.x_categories.size()) ? ch.x_categories[r] : std::to_string(r + 1U);
    std::replace(x_clean.begin(), x_clean.end(), ',', ' ');
    oss << x_clean;
    for (const auto& s : ch.series) {
      const double v = (r < s.values.size()) ? s.values[r] : 0.0;
      oss << "," << v;
    }
    oss << "\n";
  }
  return oss.str();
}

std::string json_string_array(const std::vector<std::string>& items) {
  std::ostringstream oss;
  oss << "[";
  for (std::size_t i = 0U; i < items.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    oss << "\"" << ipc::json_escape(items[i]) << "\"";
  }
  oss << "]";
  return oss.str();
}

bool looks_like_code_block(std::string_view text) {
  int cues = 0;
  if (text.find('{') != std::string_view::npos && text.find('}') != std::string_view::npos) {
    cues += 2;
  }
  if (text.find(';') != std::string_view::npos) {
    ++cues;
  }
  if (text.find("#include") != std::string_view::npos ||
      text.find("__global__") != std::string_view::npos ||
      text.find("def ") != std::string_view::npos ||
      text.find("void ") != std::string_view::npos ||
      text.find("for (") != std::string_view::npos) {
    cues += 2;
  }
  return cues >= 2;
}

std::string extract_identifier_trigger(std::string_view line) {
  std::string best;
  std::string cur;
  for (const char c : line) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '_') {
      cur.push_back(c);
    } else {
      if (cur.size() >= 4U && cur != "void" && cur != "const" && cur != "return" &&
          cur != "float" && cur != "double" && cur != "unsigned" && cur != "auto" &&
          cur.size() > best.size()) {
        best = cur;
      }
      cur.clear();
    }
  }
  if (cur.size() >= 4U && cur.size() > best.size()) {
    best = cur;
  }
  return best;
}

} // namespace

std::string sanitize_import_filename(std::string_view raw_name) {
  // Strip any directory component first.
  const std::size_t slash = raw_name.find_last_of("/\\");
  const std::string_view base =
      (slash == std::string_view::npos) ? raw_name : raw_name.substr(slash + 1U);

  std::string out;
  out.reserve(base.size());
  for (const char c : base) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '.' || c == '_' || c == '-') {
      out.push_back(c);
    } else if (c == ' ') {
      out.push_back('_');
    }
  }
  while (!out.empty() && out.front() == '.') {
    out.erase(out.begin());
  }
  if (out.empty()) {
    return "imported_asset.bin";
  }
  return out;
}

ImportedAssetJsonResult build_csv_chart_element_json(std::string_view csv_text,
                                                     std::string_view rel_asset_path,
                                                     std::string_view stem) {
  std::vector<std::string> lines;
  std::istringstream iss{std::string(csv_text)};
  std::string line;
  while (std::getline(iss, line)) {
    const std::string t = trim_ws(line);
    if (!t.empty() && t.front() != '#') {
      lines.push_back(t);
    }
  }
  if (lines.size() < 2U) {
    return {.ok = false, .error = "CSV requires header row and at least 1 data row"};
  }

  auto split_csv = [](std::string_view l) {
    std::vector<std::string> cols;
    std::size_t p = 0U;
    while (p <= l.size()) {
      const std::size_t comma = l.find(',', p);
      if (comma == std::string_view::npos) {
        cols.push_back(trim_ws(l.substr(p)));
        break;
      }
      cols.push_back(trim_ws(l.substr(p, comma - p)));
      p = comma + 1U;
    }
    return cols;
  };

  const std::vector<std::string> headers = split_csv(lines[0]);
  if (headers.size() < 2U) {
    return {.ok = false, .error = "CSV requires at least 2 columns (X and Y)"};
  }

  std::vector<std::string> x_vals;
  for (std::size_t r = 1U; r < lines.size(); ++r) {
    const auto cols = split_csv(lines[r]);
    if (!cols.empty()) {
      x_vals.push_back(cols[0]);
    }
  }
  if (x_vals.empty()) {
    return {.ok = false, .error = "CSV has no valid data rows"};
  }

  const std::string x_col = headers[0];
  std::string ideal_col;
  std::vector<std::string> series_cols;
  for (std::size_t c = 1U; c < headers.size(); ++c) {
    const std::string low = ascii_lower(headers[c]);
    if (ideal_col.empty() &&
        (low.find("ideal") != std::string::npos || low.find("linear") != std::string::npos)) {
      ideal_col = headers[c];
    } else {
      series_cols.push_back(headers[c]);
    }
  }
  if (series_cols.empty() && !ideal_col.empty()) {
    series_cols.push_back(ideal_col);
    ideal_col.clear();
  }

  const std::string el_id = "chart-" + slugify_id(stem, "data");
  const std::array<std::string_view, 3> tones = {"accent", "ok", "warn"};

  std::ostringstream oss;
  oss << "{\"id\":\"" << ipc::json_escape(el_id) << "\",\"type\":\"chart\",\"asset_path\":\""
      << ipc::json_escape(rel_asset_path) << "\",\"chart_kind\":\"line_scaling\",\"x_column\":\""
      << ipc::json_escape(x_col) << "\",\"x_label\":\"" << ipc::json_escape(x_col)
      << "\",\"y_label\":\"Metric\"";
  if (!ideal_col.empty()) {
    oss << ",\"ideal_column\":\"" << ipc::json_escape(ideal_col) << "\"";
  }
  oss << ",\"series_columns\":[";
  for (std::size_t i = 0U; i < series_cols.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    oss << "{\"id\":\"" << ipc::json_escape(series_cols[i]) << "\",\"label\":\""
        << ipc::json_escape(series_cols[i]) << "\",\"tone\":\"" << tones[i % tones.size()] << "\"}";
  }
  oss << "],\"targets\":[";

  const std::string first_s = series_cols.front();
  const std::size_t mid_idx = std::max<std::size_t>(1U, x_vals.size() / 2U);
  const std::string x_start = x_vals.front();
  const std::string x_mid = x_vals[std::min(mid_idx, x_vals.size() - 1U)];
  const std::string x_end = x_vals.back();

  // Target 1: Initial flow segment trace
  oss << "{\"id\":\"" << ipc::json_escape(el_id) << "-flow\",\"label\":\""
      << ipc::json_escape(x_start + "->" + x_mid + " Flow") << "\",\"triggers\":"
      << json_string_array({"initial scaling", x_start + " to " + x_mid, "first regime"})
      << ",\"transition\":{\"action\":\"trace_segment\",\"series\":\"" << ipc::json_escape(first_s)
      << "\",\"x_range\":[\"" << ipc::json_escape(x_start) << "\",\"" << ipc::json_escape(x_mid)
      << "\"],\"duration_ms\":520}}";

  // Target 2: Saturation / second-half delta callout
  if (x_vals.size() >= 3U) {
    oss << ",{\"id\":\"" << ipc::json_escape(el_id) << "-knee\",\"label\":\""
        << ipc::json_escape(x_mid + "->" + x_end + " Bottleneck") << "\",\"triggers\":"
        << json_string_array({"saturation", "bottleneck", "efficiency drop", x_end})
        << ",\"transition\":{\"action\":\"callout_delta\",\"series\":\""
        << ipc::json_escape(first_s) << "\",\"x_range\":[\"" << ipc::json_escape(x_mid) << "\",\""
        << ipc::json_escape(x_end) << "\"],\"callout_x\":\"" << ipc::json_escape(x_end)
        << "\",\"duration_ms\":540}}";
  }

  // Target 3: Isolate second competing series if multi-series CSV
  if (series_cols.size() >= 2U) {
    const std::string second_s = series_cols[1];
    oss << ",{\"id\":\"" << ipc::json_escape(el_id) << "-compare\",\"label\":\""
        << ipc::json_escape(second_s + " Gain") << "\",\"triggers\":"
        << json_string_array({second_s, "optimized curve", "speedup gain"})
        << ",\"transition\":{\"action\":\"isolate_series\",\"series\":\""
        << ipc::json_escape(second_s) << "\",\"callout_x\":\"" << ipc::json_escape(x_end)
        << "\",\"duration_ms\":480}}";
  }

  oss << "]}";
  return {
      .ok = true,
      .error = {},
      .kind = "csv",
      .slides_json = {},
      .element_json = oss.str(),
      .extracted_charts = 1U,
      .extracted_slides = 0U,
  };
}

ImportedAssetJsonResult build_code_element_json(std::string_view source_text, std::string_view ext,
                                                std::string_view stem) {
  std::vector<std::string> lines;
  std::istringstream iss{std::string(source_text)};
  std::string l;
  while (std::getline(iss, l)) {
    if (!l.empty() && l.back() == '\r') {
      l.pop_back();
    }
    lines.push_back(l);
    if (lines.size() >= 40U) {
      break; // Keep slide code focused & readable
    }
  }
  if (lines.empty()) {
    return {.ok = false, .error = "Code file is empty"};
  }

  std::string trimmed_source;
  for (std::size_t i = 0U; i < lines.size(); ++i) {
    if (i > 0U) {
      trimmed_source.push_back('\n');
    }
    trimmed_source += lines[i];
  }

  const std::string low_ext = ascii_lower(ext);
  std::string lang = "cpp";
  if (low_ext == ".py") {
    lang = "python";
  } else if (low_ext == ".rs") {
    lang = "rust";
  } else if (low_ext == ".ts" || low_ext == ".js") {
    lang = "ts";
  } else if (low_ext == ".cu") {
    lang = "cuda";
  }

  // Auto-segment logical code blocks (separated by blank lines or key HPC constructs).
  struct Block {
    int start_line;
    int end_line;
    std::string label;
    std::vector<std::string> triggers;
  };
  std::vector<Block> blocks;
  std::size_t i = 0U;
  while (i < lines.size() && blocks.size() < 4U) {
    while (i < lines.size() && trim_ws(lines[i]).empty()) {
      ++i;
    }
    if (i >= lines.size()) {
      break;
    }
    const std::size_t b_start = i;
    std::string best_ident;
    while (i < lines.size() && !trim_ws(lines[i]).empty() && (i - b_start) < 6U) {
      const std::string id = extract_identifier_trigger(lines[i]);
      if (id.size() > best_ident.size()) {
        best_ident = id;
      }
      ++i;
    }
    const std::size_t b_end = i - 1U;
    const std::string lbl =
        best_ident.empty() ? ("Block L" + std::to_string(b_start + 1U)) : best_ident;
    std::vector<std::string> trigs;
    if (!best_ident.empty()) {
      trigs.push_back(best_ident);
    }
    trigs.push_back("code block " + std::to_string(blocks.size() + 1U));
    blocks.push_back(Block{
        .start_line = static_cast<int>(b_start + 1U),
        .end_line = static_cast<int>(b_end + 1U),
        .label = lbl,
        .triggers = std::move(trigs),
    });
  }

  const std::string el_id = "code-" + slugify_id(stem, "kernel");
  std::ostringstream oss;
  oss << "{\"id\":\"" << ipc::json_escape(el_id) << "\",\"type\":\"code\",\"lang\":\""
      << ipc::json_escape(lang) << "\",\"source\":\"" << ipc::json_escape(trimmed_source)
      << "\",\"targets\":[";
  for (std::size_t b = 0U; b < blocks.size(); ++b) {
    if (b > 0U) {
      oss << ",";
    }
    oss << "{\"id\":\"" << ipc::json_escape(el_id) << "-b" << (b + 1U) << "\",\"label\":\""
        << ipc::json_escape(blocks[b].label) << "\",\"triggers\":"
        << json_string_array(blocks[b].triggers)
        << ",\"transition\":{\"action\":\"spotlight\",\"lines\":[" << blocks[b].start_line << ","
        << blocks[b].end_line << "],\"zoom\":1.12}}";
  }
  oss << "]}";

  return {
      .ok = true,
      .error = {},
      .kind = "code",
      .slides_json = {},
      .element_json = oss.str(),
      .extracted_charts = 0U,
      .extracted_slides = 0U,
  };
}

ImportedAssetJsonResult import_pptx_bytes(std::span<const std::uint8_t> pptx_bytes,
                                          const std::filesystem::path& imports_abs_dir,
                                          std::string_view imports_rel_prefix,
                                          std::string_view stem) {
  std::unordered_map<std::string, std::string> zip_files;
  std::string zip_err;
  if (!extract_zip_entries(pptx_bytes, zip_files, zip_err)) {
    return {.ok = false, .error = zip_err};
  }

  // Collect slides in numeric order (slide1.xml, slide2.xml, ...).
  std::map<int, std::string> slide_xml_by_num;
  for (const auto& [name, content] : zip_files) {
    if (name.rfind("ppt/slides/slide", 0U) == 0U && name.size() > 20U &&
        name.substr(name.size() - 4U) == ".xml") {
      const std::string num_str = name.substr(16U, name.size() - 20U);
      try {
        const int num = std::stoi(num_str);
        if (num >= 1) {
          slide_xml_by_num[num] = content;
        }
      } catch (...) {
      }
    }
  }

  if (slide_xml_by_num.empty()) {
    return {.ok = false, .error = "No slides found inside PPTX archive"};
  }

  std::error_code ec;
  std::filesystem::create_directories(imports_abs_dir, ec);

  std::ostringstream slides_arr;
  slides_arr << "[";
  std::size_t slide_out_count = 0U;
  std::size_t chart_out_count = 0U;

  for (const auto& [slide_num, slide_xml] : slide_xml_by_num) {
    // 1. Parse text shapes (<p:sp>) for title + code/notes content.
    std::string slide_title;
    std::string code_candidate;
    std::vector<std::string> bullet_lines;

    const auto shapes = extract_xml_blocks(slide_xml, "p:sp");
    for (std::string_view sp : shapes) {
      const auto paragraphs = extract_xml_blocks(sp, "a:p");
      std::string shape_text;
      for (std::string_view p : paragraphs) {
        const auto runs = extract_xml_tag_texts(p, "a:t");
        std::string p_line;
        for (const std::string& r : runs) {
          p_line += r;
        }
        p_line = trim_ws(p_line);
        if (!p_line.empty()) {
          if (!shape_text.empty()) {
            shape_text.push_back('\n');
          }
          shape_text += p_line;
        }
      }
      if (shape_text.empty()) {
        continue;
      }

      const bool is_title_ph = (sp.find("type=\"title\"") != std::string_view::npos ||
                                sp.find("type=\"ctrTitle\"") != std::string_view::npos);
      const bool is_mono = (sp.find("Courier") != std::string_view::npos ||
                            sp.find("Consolas") != std::string_view::npos ||
                            sp.find("Menlo") != std::string_view::npos ||
                            sp.find("JetBrains") != std::string_view::npos ||
                            sp.find("Fira") != std::string_view::npos);

      if (slide_title.empty() && (is_title_ph || shape_text.size() <= 90U)) {
        const std::size_t nl = shape_text.find('\n');
        slide_title = (nl == std::string::npos) ? shape_text : shape_text.substr(0U, nl);
      } else if (code_candidate.empty() && (is_mono || looks_like_code_block(shape_text))) {
        code_candidate = shape_text;
      } else {
        bullet_lines.push_back(shape_text);
      }
    }

    if (slide_title.empty()) {
      slide_title = "Imported Slide " + std::to_string(slide_num);
    }

    // 2. Find linked PowerPoint embedded charts via slideN.xml.rels -> ppt/charts/chartK.xml.
    std::vector<std::string> element_jsons;
    if (!code_candidate.empty()) {
      const auto code_res =
          build_code_element_json(code_candidate, ".cpp",
                                  std::string(stem) + "-s" + std::to_string(slide_num));
      if (code_res.ok) {
        element_jsons.push_back(code_res.element_json);
      }
    }

    const std::string rels_path = "ppt/slides/_rels/slide" + std::to_string(slide_num) + ".xml.rels";
    if (const auto it_rels = zip_files.find(rels_path); it_rels != zip_files.end()) {
      const std::string_view rels_xml = it_rels->second;
      std::size_t rp = 0U;
      int local_chart_idx = 0;
      while (rp < rels_xml.size()) {
        const std::size_t hit = rels_xml.find("../charts/", rp);
        if (hit == std::string_view::npos) {
          break;
        }
        const std::size_t endq = rels_xml.find('"', hit);
        if (endq == std::string_view::npos) {
          break;
        }
        const std::string chart_zip_path = "ppt/charts/" + std::string(rels_xml.substr(hit + 10U, endq - (hit + 10U)));
        rp = endq + 1U;

        const auto it_ch = zip_files.find(chart_zip_path);
        if (it_ch == zip_files.end()) {
          continue;
        }
        ParsedOoxmlChart parsed_chart;
        if (!parse_ooxml_chart(it_ch->second, parsed_chart)) {
          continue;
        }
        ++local_chart_idx;
        ++chart_out_count;

        const std::string csv_name = slugify_id(stem, "pptx") + "_s" + std::to_string(slide_num) +
                                     "_chart" + std::to_string(local_chart_idx) + ".csv";
        const std::filesystem::path csv_abs = imports_abs_dir / csv_name;
        const std::string csv_content = build_csv_from_ooxml_chart(parsed_chart);
        {
          std::ofstream out_csv(csv_abs, std::ios::out | std::ios::binary);
          out_csv << csv_content;
        }
        const std::string rel_csv = std::string(imports_rel_prefix) + "/" + csv_name;
        const auto chart_res = build_csv_chart_element_json(
            csv_content, rel_csv,
            slugify_id(stem, "pptx") + "-s" + std::to_string(slide_num) + "-c" +
                std::to_string(local_chart_idx));
        if (chart_res.ok) {
          element_jsons.push_back(chart_res.element_json);
        }
      }
    }

    // Fallback: if slide had only bullets/notes (no chart and no code), render structured text block.
    if (element_jsons.empty()) {
      std::string notes_src;
      if (bullet_lines.empty()) {
        notes_src = "// " + slide_title + "\n// Imported from PPTX — add targets or attach CSV.";
      } else {
        for (std::size_t b = 0U; b < bullet_lines.size(); ++b) {
          if (b > 0U) {
            notes_src += "\n\n";
          }
          notes_src += bullet_lines[b];
        }
      }
      const auto fallback_res =
          build_code_element_json(notes_src, ".txt",
                                  std::string(stem) + "-notes-" + std::to_string(slide_num));
      if (fallback_res.ok) {
        element_jsons.push_back(fallback_res.element_json);
      }
    }

    if (slide_out_count > 0U) {
      slides_arr << ",";
    }
    const std::string sid =
        "pptx-" + slugify_id(stem, "deck") + "-s" + std::to_string(slide_num);
    const std::string layout = (element_jsons.size() >= 2U) ? "split-2" : "single";

    slides_arr << "{\"id\":\"" << ipc::json_escape(sid) << "\",\"title\":\""
               << ipc::json_escape(slide_title) << "\",\"layout\":\"" << layout
               << "\",\"hotwords\":[],\"elements\":[";
    for (std::size_t ei = 0U; ei < element_jsons.size(); ++ei) {
      if (ei > 0U) {
        slides_arr << ",";
      }
      slides_arr << element_jsons[ei];
    }
    slides_arr << "]}";
    ++slide_out_count;
  }

  slides_arr << "]";
  return {
      .ok = true,
      .error = {},
      .kind = "pptx",
      .slides_json = slides_arr.str(),
      .element_json = {},
      .extracted_charts = chart_out_count,
      .extracted_slides = slide_out_count,
  };
}

} // namespace cueframe::import
