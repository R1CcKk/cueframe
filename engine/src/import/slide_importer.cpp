#include "deckavox/import/slide_importer.hpp"

#include "deckavox/common/zip_reader.hpp"
#include "deckavox/ipc/local_bridge_server.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace deckavox::import {

namespace {

constexpr std::size_t kMaxZipEntries = 512U;
constexpr std::size_t kMaxEntryUncompressedBytes = 8U * 1024U * 1024U; // 8 MB per XML/entry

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

// Extracts only slide/chart/presentation XML entries from an OOXML .pptx ZIP via shared zip_reader.
bool extract_zip_entries(std::span<const std::uint8_t> zip,
                         std::unordered_map<std::string, std::string>& files_out,
                         std::string& err_out) {
  common::ZipReadOptions opts;
  opts.max_entries = kMaxZipEntries;
  opts.max_entry_bytes = kMaxEntryUncompressedBytes;
  opts.max_total_bytes = 64U * 1024U * 1024U;
  opts.verify_crc32 = false;
  opts.fail_on_unsafe_name = false;
  opts.fail_on_bad_entry = false;
  opts.filter = [](std::string_view name) {
    return name.rfind("ppt/slides/", 0U) == 0U || name.rfind("ppt/charts/", 0U) == 0U ||
           name.rfind("ppt/notesSlides/", 0U) == 0U ||
           name.find("/charts/") != std::string_view::npos || name == "ppt/presentation.xml";
  };

  std::vector<common::ZipEntry> entries;
  if (!common::read_zip_entries(zip, opts, entries, err_out)) {
    return false;
  }
  files_out.clear();
  for (auto& e : entries) {
    files_out[std::move(e.name)] =
        std::string(reinterpret_cast<const char*>(e.data.data()), e.data.size());
  }
  return true;
}

struct ParsedOoxmlChart {
  std::string title;
  std::string chart_kind{"line"}; // "bar_col" or "line"
  std::string bg_color{"#FFFDF8"};
  std::string grid_color{"#DBD3C2"};
  std::string axis_color{"#55524B"};
  std::string default_color{"#EAB308"};
  double y_min{0.0};
  double y_max{0.0};
  double major_unit{0.0};
  int gap_width{55};
  std::vector<std::string> x_categories;
  struct Series {
    std::string name;
    std::string color;
    std::map<std::size_t, std::string> point_colors;
    std::vector<double> values;
  };
  std::vector<Series> series;
};

std::string extract_xml_attr(std::string_view xml, std::string_view tag_prefix,
                             std::string_view attr_name) {
  const std::size_t pos = xml.find(tag_prefix);
  if (pos == std::string_view::npos) {
    return {};
  }
  const std::size_t gt = xml.find('>', pos);
  if (gt == std::string_view::npos) {
    return {};
  }
  const std::string_view tag_sv = xml.substr(pos, gt - pos);
  const std::string key = std::string(attr_name) + "=\"";
  std::size_t search_from = 0U;
  std::size_t kpos = std::string_view::npos;
  while ((kpos = tag_sv.find(key, search_from)) != std::string_view::npos) {
    if (kpos == 0U || tag_sv[kpos - 1U] == ' ' || tag_sv[kpos - 1U] == '\t' ||
        tag_sv[kpos - 1U] == '\n' || tag_sv[kpos - 1U] == '\r') {
      break;
    }
    search_from = kpos + 1U;
  }
  if (kpos == std::string_view::npos) {
    return {};
  }
  const std::size_t vstart = kpos + key.size();
  const std::size_t vend = tag_sv.find('"', vstart);
  if (vend == std::string_view::npos) {
    return {};
  }
  return std::string(tag_sv.substr(vstart, vend - vstart));
}

// Resolves an OPC relationship Target from ppt/slides/_rels/slideN.xml.rels into a normalized
// ZIP entry path, handling Desktop PowerPoint ("../charts/chart1.xml"), Office 365 / Keynote /
// Google Slides ("/ppt/slides/charts/chart1.xml", "/ppt/charts/chart1.xml"), and relative paths.
std::string resolve_slide_rel_target(std::string_view target) {
  if (target.empty()) {
    return {};
  }
  std::string norm;
  norm.reserve(target.size());
  for (const char c : target) {
    norm.push_back(c == '\\' ? '/' : c);
  }
  std::vector<std::string> parts;
  if (norm.front() != '/') {
    parts.emplace_back("ppt");
    parts.emplace_back("slides");
  }
  std::size_t pos = 0U;
  while (pos < norm.size()) {
    const std::size_t slash = norm.find('/', pos);
    const std::string seg =
        (slash == std::string::npos) ? norm.substr(pos) : norm.substr(pos, slash - pos);
    pos = (slash == std::string::npos) ? norm.size() : (slash + 1U);
    if (seg.empty() || seg == ".") {
      continue;
    }
    if (seg == "..") {
      if (parts.empty()) {
        return {};
      }
      parts.pop_back();
    } else {
      parts.push_back(seg);
    }
  }
  std::string out;
  for (std::size_t i = 0U; i < parts.size(); ++i) {
    if (i > 0U) {
      out.push_back('/');
    }
    out += parts[i];
  }
  return out;
}

std::string parse_slide_notes_rel(std::string_view rels_xml) {
  std::size_t rp = 0U;
  while (rp < rels_xml.size()) {
    const std::size_t rtag = rels_xml.find("<Relationship ", rp);
    if (rtag == std::string_view::npos) {
      break;
    }
    const std::size_t rend = rels_xml.find('>', rtag);
    if (rend == std::string_view::npos) {
      break;
    }
    const std::string_view rel_tag = rels_xml.substr(rtag, rend - rtag + 1U);
    const std::string rtype = extract_xml_attr(rel_tag, "<Relationship", "Type");
    const std::string target = extract_xml_attr(rel_tag, "<Relationship", "Target");
    if (rtype.find("/relationships/notesSlide") != std::string::npos ||
        (rtype.empty() && target.find("notesSlides/") != std::string::npos)) {
      return resolve_slide_rel_target(target);
    }
    rp = rend + 1U;
  }
  return {};
}

std::string extract_notes_text_from_xml(std::string_view notes_xml) {
  std::vector<std::string> paragraphs;
  const auto shapes = extract_xml_blocks(notes_xml, "p:sp");
  for (const std::string_view sp : shapes) {
    const std::string ph_type = extract_xml_attr(sp, "<p:ph", "type");
    if (ph_type == "sldNum" || ph_type == "sldImg" || ph_type == "hdr" || ph_type == "ftr" ||
        ph_type == "dt") {
      continue;
    }
    const auto p_blocks = extract_xml_blocks(sp, "a:p");
    for (const std::string_view p : p_blocks) {
      const auto runs = extract_xml_tag_texts(p, "a:t");
      std::string line;
      for (const std::string& r : runs) {
        line += r;
      }
      const std::string trimmed = trim_ws(line);
      if (!trimmed.empty()) {
        paragraphs.push_back(trimmed);
      }
    }
  }
  std::string joined;
  for (std::size_t i = 0U; i < paragraphs.size(); ++i) {
    if (i > 0U) {
      joined.push_back('\n');
    }
    joined += paragraphs[i];
  }
  if (joined.size() > 8000U) {
    joined.resize(8000U);
  }
  return joined;
}

std::map<int, std::string> extract_pptx_notes_from_zip_map(
    const std::unordered_map<std::string, std::string>& zip_files) {
  std::map<int, std::string> out;
  for (const auto& [name, content] : zip_files) {
    (void)content;
    if (name.rfind("ppt/slides/slide", 0U) != 0U || name.size() <= 20U ||
        name.substr(name.size() - 4U) != ".xml") {
      continue;
    }
    int slide_num = 0;
    try {
      slide_num = std::stoi(name.substr(16U, name.size() - 20U));
    } catch (...) {
      continue;
    }
    if (slide_num < 1) {
      continue;
    }
    std::string notes_path;
    const std::string rels_key = "ppt/slides/_rels/slide" + std::to_string(slide_num) + ".xml.rels";
    if (const auto rel_it = zip_files.find(rels_key); rel_it != zip_files.end()) {
      notes_path = parse_slide_notes_rel(rel_it->second);
    }
    if (notes_path.empty()) {
      notes_path = "ppt/notesSlides/notesSlide" + std::to_string(slide_num) + ".xml";
    }
    const auto notes_it = zip_files.find(notes_path);
    if (notes_it == zip_files.end()) {
      continue;
    }
    const std::string txt = extract_notes_text_from_xml(notes_it->second);
    if (!txt.empty()) {
      out[slide_num] = txt;
    }
  }
  return out;
}

std::unordered_map<std::string, std::string> parse_slide_chart_rels(std::string_view rels_xml) {
  std::unordered_map<std::string, std::string> rid_to_chart;
  std::size_t rp = 0U;
  while (rp < rels_xml.size()) {
    const std::size_t rtag = rels_xml.find("<Relationship ", rp);
    if (rtag == std::string_view::npos) {
      break;
    }
    const std::size_t rend = rels_xml.find('>', rtag);
    if (rend == std::string_view::npos) {
      break;
    }
    const std::string_view rel_tag = rels_xml.substr(rtag, rend - rtag + 1U);
    const std::string rid = extract_xml_attr(rel_tag, "<Relationship", "Id");
    const std::string rtype = extract_xml_attr(rel_tag, "<Relationship", "Type");
    const std::string target = extract_xml_attr(rel_tag, "<Relationship", "Target");
    const bool is_chart_rel =
        (rtype.find("/relationships/chart") != std::string::npos &&
         rtype.find("chartUserShapes") == std::string::npos &&
         rtype.find("chartStyle") == std::string::npos &&
         rtype.find("chartColor") == std::string::npos) ||
        (rtype.empty() && target.find("charts/") != std::string::npos);
    if (!rid.empty() && is_chart_rel) {
      const std::string resolved = resolve_slide_rel_target(target);
      if (!resolved.empty()) {
        rid_to_chart[rid] = resolved;
      }
    }
    rp = rend + 1U;
  }
  return rid_to_chart;
}

std::string extract_first_srgb_hex(std::string_view xml) {
  const std::string val = extract_xml_attr(xml, "<a:srgbClr", "val");
  if (val.size() == 6U) {
    return "#" + val;
  }
  return {};
}

bool parse_ooxml_chart(std::string_view chart_xml, ParsedOoxmlChart& out) {
  // Explicitly declare supported OOXML chart types: 2D vertical Column (<c:barChart> with
  // barDir != "bar") and 2D Line (<c:lineChart>). Unsupported types (pie, doughnut, scatter,
  // radar, bubble, 3D, area, combo, horizontal bar) return false so they remain static.
  const bool is_bar_2d = (chart_xml.find("<c:barChart") != std::string_view::npos);
  const bool is_line_2d = (chart_xml.find("<c:lineChart") != std::string_view::npos);
  if (is_bar_2d && !is_line_2d) {
    const std::string bar_dir = extract_xml_attr(chart_xml, "<c:barDir", "val");
    if (bar_dir == "bar") {
      return false;
    }
    out.chart_kind = "bar_col";
  } else if (is_line_2d && !is_bar_2d) {
    out.chart_kind = "line";
  } else {
    return false;
  }

  // Extract chart-level background color from </c:chart><c:spPr>...
  const std::size_t after_chart = chart_xml.find("</c:chart>");
  if (after_chart != std::string_view::npos) {
    const std::string bg = extract_first_srgb_hex(chart_xml.substr(after_chart));
    if (!bg.empty()) {
      out.bg_color = bg;
    }
  }

  // Extract gridline & axis label colors if present in <c:valAx> / <c:catAx>
  const auto grid_blocks = extract_xml_blocks(chart_xml, "c:majorGridlines");
  if (!grid_blocks.empty()) {
    const std::string gc = extract_first_srgb_hex(grid_blocks.front());
    if (!gc.empty()) {
      out.grid_color = gc;
    }
  }
  const auto val_ax_blocks = extract_xml_blocks(chart_xml, "c:valAx");
  if (!val_ax_blocks.empty()) {
    const std::string_view vax = val_ax_blocks.front();
    const std::string ac = extract_first_srgb_hex(vax);
    const auto tx_blocks = extract_xml_blocks(vax, "c:txPr");
    if (!tx_blocks.empty()) {
      const std::string tc = extract_first_srgb_hex(tx_blocks.front());
      if (!tc.empty()) {
        out.axis_color = tc;
      }
    } else if (!ac.empty() && ac != out.grid_color) {
      out.axis_color = ac;
    }
    const std::string max_s = extract_xml_attr(vax, "<c:max", "val");
    const std::string min_s = extract_xml_attr(vax, "<c:min", "val");
    const std::string maj_s = extract_xml_attr(vax, "<c:majorUnit", "val");
    try {
      if (!max_s.empty()) out.y_max = std::stod(max_s);
      if (!min_s.empty()) out.y_min = std::stod(min_s);
      if (!maj_s.empty()) out.major_unit = std::stod(maj_s);
    } catch (...) {
    }
  }
  const std::string gap_s = extract_xml_attr(chart_xml, "<c:gapWidth", "val");
  if (!gap_s.empty()) {
    try {
      out.gap_width = std::clamp(std::stoi(gap_s), 10, 200);
    } catch (...) {
    }
  }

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

    // Series default fill color (appears before <c:dPt>)
    const std::size_t dpt_start = ser_xml.find("<c:dPt");
    const std::string_view ser_head =
        (dpt_start == std::string_view::npos) ? ser_xml : ser_xml.substr(0U, dpt_start);
    const auto ser_sp = extract_xml_blocks(ser_head, "c:spPr");
    if (!ser_sp.empty()) {
      s.color = extract_first_srgb_hex(ser_sp.front());
      if (ser_idx == 1 && !s.color.empty()) {
        out.default_color = s.color;
      }
    }
    if (s.color.empty()) {
      s.color = out.default_color;
    }

    // Per-bar / per-point custom colors (<c:dPt><c:idx val="k"/>...<a:srgbClr val="..."/>)
    const auto dpts = extract_xml_blocks(ser_xml, "c:dPt");
    for (std::string_view dpt : dpts) {
      const std::string idx_s = extract_xml_attr(dpt, "<c:idx", "val");
      const std::string col = extract_first_srgb_hex(dpt);
      if (!idx_s.empty() && !col.empty()) {
        try {
          s.point_colors[static_cast<std::size_t>(std::stoul(idx_s))] = col;
        } catch (...) {
        }
      }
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
  if (out.y_max <= out.y_min) {
    double mx = 1.0;
    for (const auto& s : out.series) {
      for (double v : s.values) {
        mx = std::max(mx, v);
      }
    }
    out.y_max = mx * 1.12;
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
  std::vector<double> x_nums;
  std::vector<double> y_nums;
  bool all_x_numeric = true;
  bool all_y_numeric = true;
  const std::size_t first_s_col_idx = static_cast<std::size_t>(
      std::find(headers.begin(), headers.end(), first_s) - headers.begin());
  for (std::size_t r = 1U; r < lines.size(); ++r) {
    const auto cols = split_csv(lines[r]);
    if (cols.empty()) {
      continue;
    }
    try {
      x_nums.push_back(std::stod(cols[0]));
    } catch (...) {
      all_x_numeric = false;
      x_nums.push_back(static_cast<double>(r));
    }
    if (first_s_col_idx < cols.size()) {
      try {
        y_nums.push_back(std::stod(cols[first_s_col_idx]));
      } catch (...) {
        all_y_numeric = false;
        y_nums.push_back(0.0);
      }
    }
  }

  // Mathematical curve analyzer: automatically detect whether this chart is a peaked
  // distribution or a scaling/growth curve with an inflection/saturation knee!
  std::size_t split_idx = std::max<std::size_t>(1U, x_vals.size() / 2U);
  std::size_t callout_idx = x_vals.size() - 1U;
  bool is_peaked_dist = false;

  if (all_y_numeric && y_nums.size() == x_vals.size() && y_nums.size() >= 3U) {
    const auto max_it = std::max_element(y_nums.begin(), y_nums.end());
    const std::size_t peak_i = static_cast<std::size_t>(max_it - y_nums.begin());
    if (peak_i > 0U && peak_i + 1U < y_nums.size() && y_nums.back() < (*max_it) * 0.65) {
      // Interior peak distribution (e.g. histogram / latency distribution)
      is_peaked_dist = true;
      split_idx = peak_i;
      callout_idx = peak_i;
    } else if (all_x_numeric && y_nums.size() >= 4U) {
      // Scaling / throughput curve: find knee where marginal slope drops sharpest vs initial slope
      const double dx0 = std::max(1e-6, std::abs(x_nums[1] - x_nums[0]));
      const double init_slope = (y_nums[1] - y_nums[0]) / dx0;
      double best_drop = -1.0;
      std::size_t knee_i = split_idx;
      if (init_slope > 1e-6) {
        for (std::size_t i = 2U; i + 1U < y_nums.size(); ++i) {
          const double dxi = std::max(1e-6, std::abs(x_nums[i] - x_nums[i - 1U]));
          const double local_slope = (y_nums[i] - y_nums[i - 1U]) / dxi;
          const double drop = (init_slope - local_slope) / init_slope;
          if (drop > best_drop) {
            best_drop = drop;
            knee_i = i;
          }
        }
      }
      split_idx = std::clamp<std::size_t>(knee_i, 1U, x_vals.size() - 2U);
      callout_idx = std::min<std::size_t>(x_vals.size() - 1U, split_idx + 1U);
    }
  }

  const std::string x_start = x_vals.front();
  const std::string x_mid = x_vals[std::min(split_idx, x_vals.size() - 1U)];
  const std::string x_call = x_vals[std::min(callout_idx, x_vals.size() - 1U)];
  const std::string x_end = x_vals.back();

  // Target 1: First curve regime (linear climb or ramp to peak)
  const std::string lbl1 = is_peaked_dist ? (x_start + "->" + x_mid + " Peak Climb")
                                          : (x_start + "->" + x_mid + " Linear Scaling");
  oss << "{\"id\":\"" << ipc::json_escape(el_id) << "-flow\",\"label\":\""
      << ipc::json_escape(lbl1) << "\",\"triggers\":"
      << json_string_array(is_peaked_dist
                               ? std::vector<std::string>{"peak climb", x_start + " to " + x_mid,
                                                          "rising curve"}
                               : std::vector<std::string>{"linear scaling", x_start + " to " + x_mid,
                                                          "initial climb"})
      << ",\"transition\":{\"action\":\"trace_segment\",\"series\":\"" << ipc::json_escape(first_s)
      << "\",\"x_range\":[\"" << ipc::json_escape(x_start) << "\",\"" << ipc::json_escape(x_mid)
      << "\"],\"zoom\":1.65,\"duration_ms\":540}}";

  // Target 2: Second curve regime (peak & tail drop OR saturation knee)
  if (x_vals.size() >= 3U) {
    const std::string lbl2 = is_peaked_dist ? ("Peak @" + x_call + " & Tail Drop")
                                            : (x_mid + "->" + x_end + " Saturation Knee");
    oss << ",{\"id\":\"" << ipc::json_escape(el_id) << "-knee\",\"label\":\""
        << ipc::json_escape(lbl2) << "\",\"triggers\":"
        << json_string_array(is_peaked_dist
                                 ? std::vector<std::string>{"peak distribution", "tail drop", x_call}
                                 : std::vector<std::string>{"saturation", "bottleneck",
                                                            "efficiency drop", x_end})
        << ",\"transition\":{\"action\":\"callout_delta\",\"series\":\""
        << ipc::json_escape(first_s) << "\",\"x_range\":[\"" << ipc::json_escape(x_mid) << "\",\""
        << ipc::json_escape(x_end) << "\"],\"callout_x\":\"" << ipc::json_escape(x_call)
        << "\",\"zoom\":1.45,\"duration_ms\":560}}";
  }

  // Target 3: Isolate second competing series (or full overview sweep for single-series charts)
  if (series_cols.size() >= 2U) {
    const std::string second_s = series_cols[1];
    oss << ",{\"id\":\"" << ipc::json_escape(el_id) << "-compare\",\"label\":\""
        << ipc::json_escape(second_s + " Gain") << "\",\"triggers\":"
        << json_string_array({second_s, "optimized curve", "speedup gain"})
        << ",\"transition\":{\"action\":\"isolate_series\",\"series\":\""
        << ipc::json_escape(second_s) << "\",\"callout_x\":\"" << ipc::json_escape(x_end)
        << "\",\"zoom\":1.0,\"duration_ms\":480}}";
  } else if (x_vals.size() >= 3U) {
    oss << ",{\"id\":\"" << ipc::json_escape(el_id) << "-full\",\"label\":\"Full Curve Sweep"
        << "\",\"triggers\":" << json_string_array({"full curve", "overall trend", "complete chart"})
        << ",\"transition\":{\"action\":\"trace_segment\",\"series\":\"" << ipc::json_escape(first_s)
        << "\",\"x_range\":[\"" << ipc::json_escape(x_start) << "\",\"" << ipc::json_escape(x_end)
        << "\"],\"zoom\":1.0,\"duration_ms\":620}}";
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

std::vector<ExtractedPptxSlideChart> extract_pptx_slide_charts(
    std::span<const std::uint8_t> pptx_bytes, const std::filesystem::path& imports_abs_dir,
    std::string_view imports_rel_prefix, std::string_view stem) {
  std::vector<ExtractedPptxSlideChart> out;
  std::unordered_map<std::string, std::string> zip_files;
  std::string zip_err;
  if (!extract_zip_entries(pptx_bytes, zip_files, zip_err)) {
    return out;
  }

  // Read exact slide canvas size in EMUs from ppt/presentation.xml (default 16:9 widescreen).
  double slide_cx = 12192000.0;
  double slide_cy = 6858000.0;
  if (const auto it_pres = zip_files.find("ppt/presentation.xml"); it_pres != zip_files.end()) {
    const std::string cx_s = extract_xml_attr(it_pres->second, "<p:sldSz", "cx");
    const std::string cy_s = extract_xml_attr(it_pres->second, "<p:sldSz", "cy");
    try {
      if (!cx_s.empty()) slide_cx = std::max(1.0, std::stod(cx_s));
      if (!cy_s.empty()) slide_cy = std::max(1.0, std::stod(cy_s));
    } catch (...) {
    }
  }

  std::map<int, std::string> rels_by_slide;
  for (const auto& [name, content] : zip_files) {
    if (name.rfind("ppt/slides/_rels/slide", 0U) == 0U && name.size() > 31U &&
        name.substr(name.size() - 9U) == ".xml.rels") {
      const std::string num_str = name.substr(22U, name.size() - 31U);
      try {
        const int num = std::stoi(num_str);
        if (num >= 1) {
          rels_by_slide[num] = content;
        }
      } catch (...) {
      }
    }
  }

  const auto notes_by_slide = extract_pptx_notes_from_zip_map(zip_files);

  std::error_code ec;
  std::filesystem::create_directories(imports_abs_dir, ec);

  for (const auto& [slide_num, rels_xml] : rels_by_slide) {
    // Parse relationship map rId -> normalized chart XML path (handles both ../charts/ and /ppt/slides/charts/)
    const auto rid_to_chart = parse_slide_chart_rels(rels_xml);
    if (rid_to_chart.empty()) {
      continue;
    }

    // Parse exact <p:graphicFrame> bounding boxes from ppt/slides/slideN.xml
    struct NormRect {
      double x{0.06};
      double y{0.30};
      double w{0.56};
      double h{0.44};
    };
    std::unordered_map<std::string, NormRect> chart_path_to_rect;
    const std::string slide_xml_path = "ppt/slides/slide" + std::to_string(slide_num) + ".xml";
    if (const auto it_sxml = zip_files.find(slide_xml_path); it_sxml != zip_files.end()) {
      const auto gframes = extract_xml_blocks(it_sxml->second, "p:graphicFrame");
      for (std::string_view gf : gframes) {
        const std::string rid = extract_xml_attr(gf, "<c:chart", "r:id");
        if (rid.empty()) {
          continue;
        }
        const auto it_c = rid_to_chart.find(rid);
        if (it_c == rid_to_chart.end()) {
          continue;
        }
        const std::string ox = extract_xml_attr(gf, "<a:off", "x");
        const std::string oy = extract_xml_attr(gf, "<a:off", "y");
        const std::string ecx = extract_xml_attr(gf, "<a:ext", "cx");
        const std::string ecy = extract_xml_attr(gf, "<a:ext", "cy");
        try {
          if (!ox.empty() && !oy.empty() && !ecx.empty() && !ecy.empty()) {
            chart_path_to_rect[it_c->second] = NormRect{
                .x = std::clamp(std::stod(ox) / slide_cx, 0.0, 0.95),
                .y = std::clamp(std::stod(oy) / slide_cy, 0.0, 0.95),
                .w = std::clamp(std::stod(ecx) / slide_cx, 0.08, 1.0),
                .h = std::clamp(std::stod(ecy) / slide_cy, 0.08, 1.0),
            };
          }
        } catch (...) {
        }
      }
    }

    int local_chart_idx = 0;
    for (const auto& [rid, chart_zip_path] : rid_to_chart) {
      (void)rid;
      const auto it_ch = zip_files.find(chart_zip_path);
      if (it_ch == zip_files.end()) {
        continue;
      }
      ParsedOoxmlChart parsed_chart;
      if (!parse_ooxml_chart(it_ch->second, parsed_chart)) {
        continue;
      }
      ++local_chart_idx;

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
      if (!chart_res.ok) {
        continue;
      }

      const NormRect box = chart_path_to_rect.contains(chart_zip_path)
                               ? chart_path_to_rect[chart_zip_path]
                               : NormRect{};
      const auto& s0 = parsed_chart.series.front();
      const std::size_t n_pts = s0.values.size();
      const std::string ch_title =
          !parsed_chart.title.empty() ? parsed_chart.title : s0.name;

      // Build exact pixel-matched inline_chart JSON overlay spec!
      std::ostringstream ic;
      ic << "{\"kind\":\"" << ipc::json_escape(parsed_chart.chart_kind) << "\",\"title\":\""
         << ipc::json_escape(ch_title) << "\",\"region\":{\"x\":" << box.x << ",\"y\":" << box.y
         << ",\"w\":" << box.w << ",\"h\":" << box.h << "},\"bg_color\":\""
         << ipc::json_escape(parsed_chart.bg_color) << "\",\"grid_color\":\""
         << ipc::json_escape(parsed_chart.grid_color) << "\",\"axis_color\":\""
         << ipc::json_escape(parsed_chart.axis_color) << "\",\"default_color\":\""
         << ipc::json_escape(s0.color) << "\",\"y_min\":" << parsed_chart.y_min
         << ",\"y_max\":" << parsed_chart.y_max << ",\"major_unit\":" << parsed_chart.major_unit
         << ",\"gap_width\":" << parsed_chart.gap_width << ",\"categories\":[";
      for (std::size_t i = 0U; i < n_pts; ++i) {
        if (i > 0U) ic << ",";
        const std::string& cat =
            (i < parsed_chart.x_categories.size()) ? parsed_chart.x_categories[i]
                                                   : std::to_string(i + 1U);
        ic << "\"" << ipc::json_escape(cat) << "\"";
      }
      ic << "],\"values\":[";
      for (std::size_t i = 0U; i < n_pts; ++i) {
        if (i > 0U) ic << ",";
        ic << s0.values[i];
      }
      ic << "],\"colors\":[";
      for (std::size_t i = 0U; i < n_pts; ++i) {
        if (i > 0U) ic << ",";
        const auto it_pc = s0.point_colors.find(i);
        const std::string& col = (it_pc != s0.point_colors.end()) ? it_pc->second : s0.color;
        ic << "\"" << ipc::json_escape(col) << "\"";
      }
      ic << "]}";

      // Build smart voice targets for animating the bars / curve directly on the original slide!
      std::size_t peak_i = static_cast<std::size_t>(
          std::max_element(s0.values.begin(), s0.values.end()) - s0.values.begin());
      const bool is_peaked =
          (n_pts >= 3U && peak_i > 0U && peak_i + 1U < n_pts &&
           s0.values.back() < s0.values[peak_i] * 0.65);

      const std::string id_pref =
          "inchart-s" + std::to_string(slide_num) + "-c" + std::to_string(local_chart_idx);
      std::ostringstream tgs;
      tgs << "[";
      if (is_peaked) {
        // Distribution / histogram (e.g. Gini): Cue 1 rises ALL bars cleanly so the full
        // distribution is shown, Cue 2 highlights the central peak bins while keeping tail bins
        // visible (never erasing 0.3-0.4 / 0.4-0.5!).
        const std::size_t lo = (peak_i > 0U && s0.values[peak_i - 1U] > s0.values[peak_i] * 0.5)
                                   ? (peak_i - 1U)
                                   : peak_i;
        const std::size_t hi = (peak_i + 1U < n_pts && s0.values[peak_i + 1U] > s0.values[peak_i] * 0.5)
                                   ? (peak_i + 1U)
                                   : peak_i;
        const std::string& x_lo = parsed_chart.x_categories[lo];
        const std::string& x_hi = parsed_chart.x_categories[hi];
        tgs << "{\"id\":\"" << id_pref << "-all\",\"label\":\"Rise Full Distribution\",\"triggers\":"
            << json_string_array({"full distribution", "all bars", "gini distribution", "show chart"})
            << ",\"transition\":{\"action\":\"isolate_series\",\"x_range\":[\""
            << ipc::json_escape(parsed_chart.x_categories.front()) << "\",\""
            << ipc::json_escape(parsed_chart.x_categories.back())
            << "\"],\"zoom\":1.0,\"duration_ms\":700}},";
        tgs << "{\"id\":\"" << id_pref << "-peak\",\"label\":\"Highlight Peak ("
            << ipc::json_escape(x_lo + " .. " + x_hi) << ")\",\"triggers\":"
            << json_string_array({"peak bars", "peak distribution", "highest bars", x_hi})
            << ",\"transition\":{\"action\":\"callout_delta\",\"x_range\":[\""
            << ipc::json_escape(x_lo) << "\",\"" << ipc::json_escape(x_hi)
            << "\"],\"callout_x\":\"" << ipc::json_escape(parsed_chart.x_categories[peak_i])
            << "\",\"zoom\":1.0,\"duration_ms\":620}}";
      } else {
        // Monotonic scaling / growth bars (e.g. 1..8 threads climb, then 16..28 peak speedup, then all)
        const std::size_t mid = std::clamp<std::size_t>(n_pts / 2U, 1U, n_pts - 2U);
        const std::string& x0 = parsed_chart.x_categories.front();
        const std::string& xm = parsed_chart.x_categories[mid];
        const std::string& xnext = parsed_chart.x_categories[std::min(mid + 1U, n_pts - 1U)];
        const std::string& xn = parsed_chart.x_categories.back();
        tgs << "{\"id\":\"" << id_pref << "-climb\",\"label\":\"Build "
            << ipc::json_escape(x0 + " -> " + xm) << "\",\"triggers\":"
            << json_string_array({"initial scaling", x0 + " to " + xm, xm + " threads",
                                  "up to " + xm, "first bars"})
            << ",\"transition\":{\"action\":\"trace_segment\",\"x_range\":[\""
            << ipc::json_escape(x0) << "\",\"" << ipc::json_escape(xm)
            << "\"],\"zoom\":1.0,\"duration_ms\":680}},";
        tgs << "{\"id\":\"" << id_pref << "-peak\",\"label\":\"Highlight Peak ("
            << ipc::json_escape(xnext + " -> " + xn) << ")\",\"triggers\":"
            << json_string_array({"peak throughput", "speedup", xn + " threads", "up to " + xn,
                                  "maximum"})
            << ",\"transition\":{\"action\":\"callout_delta\",\"x_range\":[\""
            << ipc::json_escape(xnext) << "\",\"" << ipc::json_escape(xn)
            << "\"],\"callout_x\":\"" << ipc::json_escape(xn)
            << "\",\"zoom\":1.0,\"duration_ms\":680}},";
        tgs << "{\"id\":\"" << id_pref << "-all\",\"label\":\"Rise All Bars\",\"triggers\":"
            << json_string_array({"full chart", "all bars", "overall scaling"})
            << ",\"transition\":{\"action\":\"isolate_series\",\"x_range\":[\""
            << ipc::json_escape(x0) << "\",\"" << ipc::json_escape(xn)
            << "\"],\"zoom\":1.0,\"duration_ms\":780}}";
      }
      tgs << "]";

      const std::size_t regimes = is_peaked ? 2U : 3U;
      out.push_back(ExtractedPptxSlideChart{
          .slide_number = slide_num,
          .title = ch_title,
          .csv_rel_path = rel_csv,
          .element_json = chart_res.element_json,
          .inline_chart_json = ic.str(),
          .inline_targets_json = tgs.str(),
          .frame_x = static_cast<float>(box.x),
          .frame_y = static_cast<float>(box.y),
          .frame_w = static_cast<float>(box.w),
          .frame_h = static_cast<float>(box.h),
          .grid_color = parsed_chart.grid_color,
          .bg_color = parsed_chart.bg_color,
          .series_count = parsed_chart.series.size(),
          .points_count = n_pts,
          .regimes_count = regimes,
      });
    }
  }
  return out;
}

std::map<int, std::string> extract_pptx_slide_notes(std::span<const std::uint8_t> pptx_bytes) {
  std::unordered_map<std::string, std::string> zip_files;
  std::string zip_err;
  if (!extract_zip_entries(pptx_bytes, zip_files, zip_err)) {
    return {};
  }
  return extract_pptx_notes_from_zip_map(zip_files);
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

  const auto notes_by_slide = extract_pptx_notes_from_zip_map(zip_files);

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
      const auto rid_to_chart = parse_slide_chart_rels(it_rels->second);
      int local_chart_idx = 0;
      for (const auto& [rid, chart_zip_path] : rid_to_chart) {
        (void)rid;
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
               << "\",\"hotwords\":[]";
    if (const auto nit = notes_by_slide.find(slide_num);
        nit != notes_by_slide.end() && !nit->second.empty()) {
      slides_arr << ",\"notes\":\"" << ipc::json_escape(nit->second) << "\"";
    }
    slides_arr << ",\"elements\":[";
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

} // namespace deckavox::import
