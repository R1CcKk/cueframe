#include "deckavox/ipc/studio_api.hpp"

#include "deckavox/deck/dvox_archive.hpp"
#include "deckavox/import/pdf_vision_analyzer.hpp"
#include "deckavox/import/pptx_converter.hpp"
#include "deckavox/import/slide_importer.hpp"
#include "deckavox/nlp/matcher.hpp"
#include "deckavox/nlp/pre_analyzer.hpp"
#include "deckavox/security/security.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace deckavox::ipc {

namespace {

std::vector<std::string> collect_deck_asset_paths(const deck::Deck& deck) {
  std::vector<std::string> paths;
  for (const auto& s : deck.slides) {
    for (const auto& el : s.elements) {
      if (!el.asset_path.empty()) {
        paths.push_back(el.asset_path);
      }
    }
  }
  return paths;
}

bool has_project_extension(const std::filesystem::path& p) {
  const std::string name = p.filename().string();
  return (name.size() >= 5U && name.substr(name.size() - 5U) == ".dvox") ||
         (name.size() >= 10U && name.substr(name.size() - 10U) == ".deck.json");
}

// Removes files inside `<root_dir>/imports/` that are no longer referenced by the active deck
// OR by any remaining project (.dvox / .deck.json) in the workspace.
void prune_orphaned_import_assets(const std::filesystem::path& root_dir,
                                  const deck::Deck& active_deck) {
  std::error_code ec;
  const std::filesystem::path imports_dir = root_dir / "imports";
  if (!std::filesystem::exists(imports_dir, ec) ||
      !std::filesystem::is_directory(imports_dir, ec)) {
    return;
  }

  std::unordered_set<std::string> live_import_names;
  auto record_deck_assets = [&](const deck::Deck& d) {
    for (const std::string& rel : collect_deck_asset_paths(d)) {
      if (rel.rfind("imports/", 0U) == 0U) {
        live_import_names.insert(std::filesystem::path(rel).filename().string());
      }
    }
  };
  record_deck_assets(active_deck);

  for (const auto& entry : std::filesystem::directory_iterator(root_dir, ec)) {
    if (ec || !entry.is_regular_file(ec) || !has_project_extension(entry.path())) {
      continue;
    }
    const auto meta = deck::read_dvox_deck_json_only(entry.path());
    if (!meta.ok) {
      // Conservative: if any project failed to inspect, abort pruning so we never delete live data.
      return;
    }
    const auto parsed = deck::load_deck_from_string(meta.raw_deck_json, root_dir,
                                                    /*require_assets_exist=*/false);
    if (!parsed.ok()) {
      return;
    }
    record_deck_assets(*parsed.deck);
  }

  for (const auto& entry : std::filesystem::directory_iterator(imports_dir, ec)) {
    if (ec || !entry.is_regular_file(ec)) {
      continue;
    }
    const std::string fname = entry.path().filename().string();
    if (!live_import_names.contains(fname)) {
      std::error_code rm_ec;
      std::filesystem::remove(entry.path(), rm_ec);
    }
  }
}

std::string url_decode_param(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (std::size_t i = 0U; i < raw.size(); ++i) {
    if (raw[i] == '%' && i + 2U < raw.size()) {
      const auto hex = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') {
          return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
          return 10 + (ch - 'a');
        }
        if (ch >= 'A' && ch <= 'F') {
          return 10 + (ch - 'A');
        }
        return -1;
      };
      const int hi = hex(raw[i + 1U]);
      const int lo = hex(raw[i + 2U]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2U;
        continue;
      }
    } else if (raw[i] == '+') {
      out.push_back(' ');
      continue;
    }
    out.push_back(raw[i]);
  }
  return out;
}

std::string get_query_param(std::string_view query, std::string_view key) {
  std::size_t pos = 0U;
  while (pos < query.size()) {
    const std::size_t amp = query.find('&', pos);
    const std::string_view pair =
        (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
    const std::size_t eq = pair.find('=');
    if (eq != std::string_view::npos && pair.substr(0U, eq) == key) {
      return url_decode_param(pair.substr(eq + 1U));
    }
    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1U;
  }
  return {};
}

std::string build_projects_list_json(const std::filesystem::path& root_dir,
                                     const std::filesystem::path& active_deck_path) {
  struct ProjEntry {
    std::string filename;
    std::string title;
    std::string first_slide_title;
    std::string language{"en"};
    std::string preview_kind{"code"}; // "pdf", "chart", "code"
    std::size_t slide_count{0U};
    std::size_t target_count{0U};
    std::string preview_asset;
    int preview_page{1};
    bool is_portable{false};
    bool is_active{false};
    std::uintmax_t size_bytes{0U};
    std::int64_t modified_ms{0};
  };

  std::vector<ProjEntry> items;
  std::error_code ec;
  const std::string active_name = active_deck_path.filename().string();
  if (std::filesystem::exists(root_dir, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(root_dir, ec)) {
      if (!entry.is_regular_file(ec)) {
        continue;
      }
      const auto p = entry.path();
      if (!has_project_extension(p)) {
        continue;
      }
      const auto meta = deck::read_dvox_deck_json_only(p);
      if (!meta.ok) {
        continue;
      }
      const auto parsed = deck::load_deck_from_string(
          meta.raw_deck_json, root_dir, /*require_assets_exist=*/false);
      ProjEntry item;
      item.filename = p.filename().string();
      item.is_portable = meta.is_portable_archive;
      item.is_active = (item.filename == active_name);
      item.size_bytes = entry.file_size(ec);
      const auto ftime = entry.last_write_time(ec);
      if (!ec) {
        item.modified_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               ftime.time_since_epoch())
                               .count();
      }
      if (parsed.ok()) {
        item.title = parsed.deck->title;
        if (parsed.deck->language == deck::DeckLanguage::kItalian) {
          item.language = "it";
        } else if (parsed.deck->language == deck::DeckLanguage::kMixed) {
          item.language = "mixed";
        } else {
          item.language = "en";
        }
        item.slide_count = parsed.deck->slides.size();
        if (!parsed.deck->slides.empty()) {
          item.first_slide_title = parsed.deck->slides.front().title;
        }
        bool has_chart = false;
        std::string found_pdf_asset;
        int found_pdf_page = 1;
        for (const auto& s : parsed.deck->slides) {
          for (const auto& el : s.elements) {
            item.target_count += el.targets.size();
            if (el.type == deck::ElementType::kChart) {
              has_chart = true;
            }
            if (found_pdf_asset.empty() &&
                (el.type == deck::ElementType::kPdfHotspot ||
                 el.type == deck::ElementType::kDiagramHotspot) &&
                !el.asset_path.empty()) {
              found_pdf_asset = el.asset_path;
              found_pdf_page = el.page;
            }
          }
        }
        if (!found_pdf_asset.empty()) {
          auto confined = security::resolve_confined_path(root_dir, found_pdf_asset);
          if (confined.has_value() && !std::filesystem::exists(*confined, ec) &&
              meta.is_portable_archive) {
            // Lazily materialize assets of a newly dropped portable .dvox so its real cover renders.
            (void)deck::open_dvox_or_json_deck(p, root_dir);
          }
          if (confined.has_value() && std::filesystem::exists(*confined, ec)) {
            item.preview_asset = found_pdf_asset;
            item.preview_page = found_pdf_page;
            item.preview_kind = "pdf";
          } else {
            item.preview_kind = has_chart ? "chart" : "code";
          }
        } else {
          item.preview_kind = has_chart ? "chart" : "code";
        }
      } else {
        item.title = p.stem().string();
      }
      items.push_back(std::move(item));
    }
  }

  std::sort(items.begin(), items.end(), [](const ProjEntry& a, const ProjEntry& b) {
    return a.modified_ms > b.modified_ms;
  });

  std::ostringstream oss;
  oss << "{\"ok\":true,\"workspace_dir\":\"" << json_escape(root_dir.string())
      << "\",\"active_file\":\"" << json_escape(active_name) << "\",\"projects\":[";
  for (std::size_t i = 0U; i < items.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    const auto& it = items[i];
    oss << "{\"filename\":\"" << json_escape(it.filename) << "\",\"title\":\""
        << json_escape(it.title) << "\",\"first_slide_title\":\""
        << json_escape(it.first_slide_title) << "\",\"language\":\"" << json_escape(it.language)
        << "\",\"preview_kind\":\"" << json_escape(it.preview_kind)
        << "\",\"slide_count\":" << it.slide_count
        << ",\"target_count\":" << it.target_count << ",\"preview_asset\":\""
        << json_escape(it.preview_asset) << "\",\"preview_page\":" << it.preview_page
        << ",\"is_portable\":" << (it.is_portable ? "true" : "false")
        << ",\"is_active\":" << (it.is_active ? "true" : "false")
        << ",\"size_bytes\":" << it.size_bytes << ",\"modified_ms\":" << it.modified_ms << "}";
  }
  oss << "]}";
  return oss.str();
}

std::string serialize_vision_regions_json(
    const std::vector<import::VisionDetectedRegion>& regions) {
  std::ostringstream oss;
  oss << "[";
  for (std::size_t i = 0U; i < regions.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    const auto& r = regions[i];
    oss << "{\"x\":" << std::fixed << std::setprecision(4) << r.x << ",\"y\":" << r.y
        << ",\"w\":" << r.w << ",\"h\":" << r.h << ",\"label\":\"" << json_escape(r.label)
        << "\",\"kind\":\"" << json_escape(r.kind) << "\",\"triggers\":[";
    for (std::size_t ti = 0U; ti < r.triggers.size(); ++ti) {
      if (ti > 0U) {
        oss << ",";
      }
      oss << "\"" << json_escape(r.triggers[ti]) << "\"";
    }
    oss << "]}";
  }
  oss << "]";
  return oss.str();
}

std::string build_pdf_slides_json(const std::filesystem::path& pdf_abs_path,
                                  std::string_view rel_asset_path, std::string_view stem,
                                  const std::map<int, std::string>* slide_notes = nullptr) {
  const int total_pages = std::max(1, import::get_pdf_page_count(pdf_abs_path));
  const int pages_to_import = std::min(total_pages, 60);

  std::string clean_stem;
  for (const char c : import::sanitize_import_filename(stem).substr(0U, 24U)) {
    const auto uc = static_cast<unsigned char>(c);
    clean_stem.push_back(
        (std::isalnum(uc) != 0 || c == '-' || c == '_') ? static_cast<char>(std::tolower(uc)) : '-');
  }
  if (clean_stem.empty()) {
    clean_stem = "deck";
  }

  std::ostringstream oss;
  oss << "[";
  for (int p = 1; p <= pages_to_import; ++p) {
    if (p > 1) {
      oss << ",";
    }
    std::string title = import::extract_pdf_page_title(pdf_abs_path, p);
    if (title.empty()) {
      title = "Slide " + std::to_string(p);
    }

    const std::string sid = "slide-" + clean_stem + "-p" + std::to_string(p);
    oss << "{\"id\":\"" << json_escape(sid) << "\",\"title\":\"" << json_escape(title)
        << "\",\"layout\":\"single\",\"hotwords\":[]";
    if (slide_notes != nullptr) {
      if (const auto nit = slide_notes->find(p); nit != slide_notes->end() && !nit->second.empty()) {
        oss << ",\"notes\":\"" << json_escape(nit->second) << "\"";
      }
    }
    oss << ",\"elements\":[{"
        << "\"id\":\"pdf-el-p" << p << "\",\"type\":\"pdf_hotspot\",\"asset_path\":\""
        << json_escape(rel_asset_path) << "\",\"page\":" << p << ",\"targets\":[]}]}";
  }
  oss << "]";
  return oss.str();
}

} // namespace

HttpPostResponse handle_studio_api_post(const HttpPostRequest& req, StudioApiContext& ctx) {
  auto& deck = ctx.deck;
  auto& raw_deck_json = ctx.raw_deck_json;
  auto& deck_file_path = ctx.deck_file_path;
  auto& slide_idx = ctx.slide_idx;

  if (req.path == "/api/projects") {
    return {.status = "200 OK", .body = build_projects_list_json(deck.root_dir, deck_file_path)};
  }

  if (req.path == "/api/projects/open") {
    const std::string fname =
        import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto confined = security::resolve_confined_path(deck.root_dir, fname);
    if (!confined.has_value() || !std::filesystem::exists(*confined) ||
        !has_project_extension(*confined)) {
      return {.status = "404 Not Found",
              .body = "{\"ok\":false,\"error\":\"Project file not found\"}"};
    }
    const auto opened = deck::open_dvox_or_json_deck(*confined, deck.root_dir);
    if (!opened.ok) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + json_escape(opened.error) + "\"}"};
    }
    const auto validated = deck::load_deck_from_string(
        opened.raw_deck_json, opened.asset_root_dir, /*require_assets_exist=*/true);
    if (!validated.ok()) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + json_escape(validated.error_message) + "\"}"};
    }
    deck = *validated.deck;
    raw_deck_json = opened.raw_deck_json;
    deck_file_path = *confined;
    slide_idx = 0U;
    if (ctx.on_deck_changed) {
      ctx.on_deck_changed();
    }
    ctx.activate_slide(0U);
    ctx.send_full_sync(0, false);
    return {.status = "200 OK",
            .body = "{\"ok\":true,\"opened_file\":\"" +
                    json_escape(confined->filename().string()) + "\"}"};
  }

  if (req.path == "/api/projects/rename") {
    const std::string old_name =
        import::sanitize_import_filename(get_query_param(req.query, "file"));
    std::string new_name = import::sanitize_import_filename(get_query_param(req.query, "to"));
    if (!has_project_extension(new_name)) {
      new_name += ".dvox";
    }
    const auto src = security::resolve_confined_path(deck.root_dir, old_name);
    const auto dst = security::resolve_confined_path(deck.root_dir, new_name);
    if (!src.has_value() || !dst.has_value() || !std::filesystem::exists(*src) ||
        !has_project_extension(*src)) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"Invalid project rename parameters\"}"};
    }
    if (std::filesystem::exists(*dst) && *src != *dst) {
      return {.status = "409 Conflict",
              .body = "{\"ok\":false,\"error\":\"A project with that name already exists\"}"};
    }
    std::error_code ec;
    std::filesystem::rename(*src, *dst, ec);
    if (ec) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"Failed to rename project file\"}"};
    }
    if (deck_file_path.filename() == src->filename()) {
      deck_file_path = *dst;
    }
    return {.status = "200 OK", .body = build_projects_list_json(deck.root_dir, deck_file_path)};
  }

  if (req.path == "/api/projects/duplicate") {
    const std::string src_name =
        import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto src = security::resolve_confined_path(deck.root_dir, src_name);
    if (!src.has_value() || !std::filesystem::exists(*src) || !has_project_extension(*src)) {
      return {.status = "404 Not Found",
              .body = "{\"ok\":false,\"error\":\"Source project not found\"}"};
    }
    std::string stem = src->stem().string();
    if (stem.size() > 5U && stem.substr(stem.size() - 5U) == ".deck") {
      stem.resize(stem.size() - 5U);
    }
    std::filesystem::path dst;
    for (int n = 1; n <= 99; ++n) {
      const std::string cand =
          (n == 1) ? (stem + "_copy.dvox") : (stem + "_copy_" + std::to_string(n) + ".dvox");
      const auto conf = security::resolve_confined_path(deck.root_dir, cand);
      if (conf.has_value() && !std::filesystem::exists(*conf)) {
        dst = *conf;
        break;
      }
    }
    if (dst.empty()) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"Could not allocate duplicate filename\"}"};
    }
    std::error_code ec;
    std::filesystem::copy_file(*src, dst, ec);
    if (ec) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"Failed to duplicate project\"}"};
    }
    return {.status = "200 OK", .body = build_projects_list_json(deck.root_dir, deck_file_path)};
  }

  if (req.path == "/api/projects/delete") {
    const std::string del_name =
        import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto target = security::resolve_confined_path(deck.root_dir, del_name);
    if (!target.has_value() || !std::filesystem::exists(*target) ||
        !has_project_extension(*target)) {
      return {.status = "404 Not Found",
              .body = "{\"ok\":false,\"error\":\"Project file not found\"}"};
    }
    std::error_code ec;
    std::filesystem::remove(*target, ec);
    if (ec) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"Failed to delete project\"}"};
    }
    prune_orphaned_import_assets(deck.root_dir, deck);
    return {.status = "200 OK", .body = build_projects_list_json(deck.root_dir, deck_file_path)};
  }

  if (req.path == "/api/detect-pdf") {
    const std::string rel = get_query_param(req.query, "asset");
    int page_num = 1;
    const std::string p_str = get_query_param(req.query, "page");
    if (!p_str.empty()) {
      try {
        page_num = std::max(1, std::stoi(p_str));
      } catch (...) {
      }
    }
    const auto confined = security::resolve_confined_path(deck.root_dir, rel);
    if (!confined.has_value() || !std::filesystem::exists(*confined)) {
      return {.status = "404 Not Found", .body = "{\"ok\":false,\"error\":\"PDF asset not found\"}"};
    }
    const auto vis = import::analyze_pdf_page_vision(*confined, page_num);
    if (!vis.ok) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"" + json_escape(vis.error) + "\"}"};
    }
    std::ostringstream oss;
    oss << "{\"ok\":true,\"page_count\":" << vis.page_count << ",\"page\":" << vis.page_number
        << ",\"page_title\":\"" << json_escape(vis.page_title)
        << "\",\"regions\":" << serialize_vision_regions_json(vis.regions) << "}";
    return {.status = "200 OK", .body = oss.str()};
  }

  if (req.path == "/api/import") {
    const std::string raw_name =
        !req.filename.empty() ? req.filename : get_query_param(req.query, "filename");
    const std::string safe_name = import::sanitize_import_filename(raw_name);
    const std::filesystem::path imports_abs = deck.root_dir / "imports";
    std::error_code ec;
    std::filesystem::create_directories(imports_abs, ec);

    const std::filesystem::path rel_path = std::filesystem::path("imports") / safe_name;
    const auto confined = security::resolve_confined_path(deck.root_dir, rel_path);
    if (!confined.has_value()) {
      return {.status = "403 Forbidden", .body = "{\"ok\":false,\"error\":\"Unsafe import path\"}"};
    }

    {
      std::ofstream out(*confined, std::ios::out | std::ios::binary);
      if (!out.is_open()) {
        return {.status = "500 Internal Server Error",
                .body = "{\"ok\":false,\"error\":\"Cannot write imported file\"}"};
      }
      out.write(reinterpret_cast<const char*>(req.body.data()),
                static_cast<std::streamsize>(req.body.size()));
    }

    std::string ext = confined->extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const std::string stem = confined->stem().string();
    const std::string rel_str = "imports/" + safe_name;

    if (ext == ".pdf") {
      const int pages = import::get_pdf_page_count(*confined);
      const std::string slides_json = build_pdf_slides_json(*confined, rel_str, stem);
      std::ostringstream oss;
      oss << "{\"ok\":true,\"kind\":\"pdf\",\"replace_deck\":true,\"deck_title\":\""
          << json_escape(stem) << "\",\"asset_path\":\"" << json_escape(rel_str)
          << "\",\"page_count\":" << pages << ",\"slides\":" << slides_json << "}";
      return {.status = "200 OK", .body = oss.str()};
    }

    if (ext == ".pptx") {
      const std::string pdf_name = stem + "_rendered.pdf";
      const std::filesystem::path pdf_abs = imports_abs / pdf_name;
      const std::string rel_pdf = "imports/" + pdf_name;
      const auto conv = import::convert_pptx_to_pdf_native(*confined, pdf_abs);
      if (!conv.ok) {
        const auto fallback =
            import::import_pptx_bytes(req.body, imports_abs, "imports", stem);
        if (!fallback.ok) {
          return {.status = "422 Unprocessable Entity",
                  .body = "{\"ok\":false,\"error\":\"" +
                          json_escape(conv.error + " (" + fallback.error + ")") + "\"}"};
        }
        std::ostringstream fb;
        fb << "{\"ok\":true,\"kind\":\"pptx\",\"replace_deck\":true,\"deck_title\":\""
           << json_escape(stem)
           << "\",\"renderer\":\"native-cpp (structured reconstruction)\",\"is_fallback\":true,\"page_count\":"
           << fallback.extracted_slides << ",\"detected_charts\":[],\"slides\":"
           << fallback.slides_json << "}";
        return {.status = "200 OK", .body = fb.str()};
      }
      const int pages = import::get_pdf_page_count(pdf_abs);
      const auto slide_notes = import::extract_pptx_slide_notes(req.body);
      const std::string slides_json =
          build_pdf_slides_json(pdf_abs, rel_pdf, stem, &slide_notes);
      const auto charts =
          import::extract_pptx_slide_charts(req.body, imports_abs, "imports", stem);
      std::ostringstream oss;
      oss << "{\"ok\":true,\"kind\":\"pptx\",\"replace_deck\":true,\"deck_title\":\""
          << json_escape(stem) << "\",\"renderer\":\"" << json_escape(conv.renderer)
          << "\",\"is_fallback\":false,\"asset_path\":\"" << json_escape(rel_pdf)
          << "\",\"page_count\":" << pages << ",\"detected_charts\":[";
      for (std::size_t ci = 0U; ci < charts.size(); ++ci) {
        if (ci > 0U) {
          oss << ",";
        }
        std::string ic_json = charts[ci].inline_chart_json;
#ifdef __APPLE__
        const auto pa = import::detect_pdf_chart_plot_area(
            pdf_abs, charts[ci].slide_number, charts[ci].frame_x, charts[ci].frame_y,
            charts[ci].frame_w, charts[ci].frame_h, charts[ci].grid_color, charts[ci].bg_color);
        if (pa.detected && !ic_json.empty() && ic_json.back() == '}') {
          std::ostringstream pa_oss;
          pa_oss << std::fixed << std::setprecision(5) << ",\"plot_region\":{\"x\":" << pa.x
                 << ",\"y\":" << pa.y << ",\"w\":" << pa.w << ",\"h\":" << pa.h << "}}";
          ic_json.pop_back();
          ic_json += pa_oss.str();
        }
#endif
        oss << "{\"slide_number\":" << charts[ci].slide_number << ",\"title\":\""
            << json_escape(charts[ci].title) << "\",\"series_count\":" << charts[ci].series_count
            << ",\"points_count\":" << charts[ci].points_count
            << ",\"regimes_count\":" << charts[ci].regimes_count
            << ",\"inline_chart\":" << ic_json
            << ",\"inline_targets\":" << charts[ci].inline_targets_json
            << ",\"element\":" << charts[ci].element_json << "}";
      }
      oss << "],\"slides\":" << slides_json << "}";
      return {.status = "200 OK", .body = oss.str()};
    }

    if (ext == ".csv") {
      const std::string csv_txt(reinterpret_cast<const char*>(req.body.data()), req.body.size());
      const auto res = import::build_csv_chart_element_json(csv_txt, rel_str, stem);
      if (!res.ok) {
        return {.status = "400 Bad Request",
                .body = "{\"ok\":false,\"error\":\"" + json_escape(res.error) + "\"}"};
      }
      return {.status = "200 OK",
              .body = "{\"ok\":true,\"kind\":\"csv\",\"asset_path\":\"" + json_escape(rel_str) +
                      "\",\"element\":" + res.element_json + "}"};
    }

    const std::string src_txt(reinterpret_cast<const char*>(req.body.data()), req.body.size());
    const auto res = import::build_code_element_json(src_txt, ext, stem);
    if (!res.ok) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + json_escape(res.error) + "\"}"};
    }
    return {.status = "200 OK",
            .body = "{\"ok\":true,\"kind\":\"code\",\"element\":" + res.element_json + "}"};
  }

  if (req.path == "/api/sync-deck" || req.path == "/api/save-deck") {
    const bool persist_to_disk = (req.path == "/api/save-deck");
    const bool quiet_autosave = (get_query_param(req.query, "quiet") == "1");
    const bool unique_save = (get_query_param(req.query, "unique") == "1");
    const bool deny_overwrite = (get_query_param(req.query, "overwrite") == "0");
    const std::string requested_slide = get_query_param(req.query, "slide");
    const std::string save_as_raw = get_query_param(req.query, "save_as");
    const std::string candidate_json(reinterpret_cast<const char*>(req.body.data()),
                                     req.body.size());
    const auto validated =
        deck::load_deck_from_string(candidate_json, deck.root_dir, /*require_assets_exist=*/true);
    if (!validated.ok()) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + json_escape(validated.error_message) + "\"}"};
    }

    std::filesystem::path write_target = deck_file_path;
    if (persist_to_disk && !save_as_raw.empty()) {
      std::string safe_slug = import::sanitize_import_filename(save_as_raw);
      if (!has_project_extension(safe_slug)) {
        safe_slug += ".dvox";
      }
      const auto confined_save = security::resolve_confined_path(deck.root_dir, safe_slug);
      if (!confined_save.has_value()) {
        return {.status = "403 Forbidden",
                .body = "{\"ok\":false,\"error\":\"Unsafe save_as filename\"}"};
      }
      write_target = *confined_save;
      std::error_code ex_ec;
      if (unique_save && std::filesystem::exists(write_target, ex_ec)) {
        const std::string ext = write_target.extension().string();
        const std::string stem = write_target.stem().string();
        for (int n = 2; n <= 999; ++n) {
          const std::string cand_name = stem + "-" + std::to_string(n) + ext;
          const auto cand_path = security::resolve_confined_path(deck.root_dir, cand_name);
          if (cand_path.has_value() && !std::filesystem::exists(*cand_path, ex_ec)) {
            write_target = *cand_path;
            break;
          }
        }
      } else if (deny_overwrite && std::filesystem::exists(write_target, ex_ec)) {
        return {.status = "409 Conflict",
                .body = "{\"ok\":false,\"code\":\"exists\",\"existing_file\":\"" +
                        json_escape(write_target.filename().string()) +
                        "\",\"error\":\"Project already exists\"}"};
      }
    }

    if (persist_to_disk) {
      if (write_target.extension() == ".dvox") {
        const auto asset_paths = collect_deck_asset_paths(*validated.deck);
        const std::string arch_err = deck::write_portable_dvox_archive(
            write_target, candidate_json, deck.root_dir, asset_paths);
        if (!arch_err.empty()) {
          return {.status = "500 Internal Server Error",
                  .body = "{\"ok\":false,\"error\":\"" + json_escape(arch_err) + "\"}"};
        }
      } else {
        const std::filesystem::path tmp_path = write_target.string() + ".tmp";
        {
          std::ofstream out(tmp_path, std::ios::out | std::ios::binary);
          if (!out.is_open()) {
            return {.status = "500 Internal Server Error",
                    .body = "{\"ok\":false,\"error\":\"Cannot write deck file on disk\"}"};
          }
          out << candidate_json;
        }
        std::error_code ec;
        std::filesystem::rename(tmp_path, write_target, ec);
        if (ec) {
          return {.status = "500 Internal Server Error",
                  .body = "{\"ok\":false,\"error\":\"Atomic deck rename failed\"}"};
        }
      }
      deck_file_path = write_target;
    }

    deck = *validated.deck;
    raw_deck_json = candidate_json;

    std::size_t next_idx = std::min(slide_idx, deck.slides.size() - 1U);
    if (!requested_slide.empty()) {
      for (std::size_t i = 0U; i < deck.slides.size(); ++i) {
        if (deck.slides[i].id == requested_slide) {
          next_idx = i;
          break;
        }
      }
    }
    slide_idx = next_idx;
    if (ctx.on_deck_changed) {
      ctx.on_deck_changed();
    }
    ctx.activate_slide(slide_idx);
    ctx.send_full_sync(0, !persist_to_disk || quiet_autosave);
    if (persist_to_disk && !quiet_autosave) {
      prune_orphaned_import_assets(deck.root_dir, deck);
    }

    const nlp::HashedNgramEmbedder emb(256U);
    const nlp::SlidePreAnalyzer pre(emb);
    const auto rep = pre.analyze(deck.slides[slide_idx].collect_target_specs());
    std::ostringstream oss;
    oss << "{\"ok\":true,\"saved\":" << (persist_to_disk ? "true" : "false")
        << ",\"saved_file\":\"" << json_escape(write_target.filename().string())
        << "\",\"saved_path\":\"" << json_escape(write_target.string()) << "\",\"slide_id\":\""
        << json_escape(deck.slides[slide_idx].id)
        << "\",\"targets_count\":" << deck.slides[slide_idx].collect_target_specs().size()
        << ",\"readiness_score\":" << rep.readiness_score
        << ",\"diagnostics_count\":" << rep.diagnostics.size() << ",\"diagnostics\":[";
    const std::size_t max_d = std::min<std::size_t>(rep.diagnostics.size(), 6U);
    for (std::size_t di = 0U; di < max_d; ++di) {
      if (di > 0U) {
        oss << ",";
      }
      oss << "\"" << json_escape(rep.diagnostics[di].message) << "\"";
    }
    oss << "]}";
    return {.status = "200 OK", .body = oss.str()};
  }

  return {.status = "404 Not Found", .body = "{\"ok\":false,\"error\":\"Unknown API endpoint\"}"};
}

} // namespace deckavox::ipc
