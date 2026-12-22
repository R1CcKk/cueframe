#include "cueframe/asr/apple_speech_asr.hpp"
#include "cueframe/asr/transcript_buffer.hpp"
#include "cueframe/asr/whisper_asr.hpp"
#include "cueframe/audio/audio_capture.hpp"
#include "cueframe/audio/vad_gate.hpp"
#include "cueframe/audio/wav_reader.hpp"
#include "cueframe/deck/cfm_archive.hpp"
#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/import/pdf_vision_analyzer.hpp"
#include "cueframe/import/pptx_converter.hpp"
#include "cueframe/import/slide_importer.hpp"
#include "cueframe/ipc/local_bridge_server.hpp"
#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "cueframe/security/security.hpp"
#include "cueframe/state/slide_navigator.hpp"
#include "cueframe/state/state_machine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

#ifndef CUEFRAME_DEFAULT_UI_DIR
#define CUEFRAME_DEFAULT_UI_DIR "ui"
#endif

#ifndef CUEFRAME_DEFAULT_WHISPER_MODEL
#define CUEFRAME_DEFAULT_WHISPER_MODEL "models/ggml-base.bin"
#endif

namespace {

std::atomic<bool> g_keep_running{true};

void handle_sigint(int /*sig*/) noexcept { g_keep_running.store(false, std::memory_order_relaxed); }

std::string render_vu_bar(float rms) {
  const float norm = std::min(1.0F, rms * 16.0F);
  const int filled = static_cast<int>(norm * 8.0F + 0.5F);
  std::string bar = "[";
  for (int i = 0; i < 8; ++i) {
    bar.push_back((i < filled) ? '#' : '.');
  }
  bar.push_back(']');
  return bar;
}

std::string read_raw_file_text(const std::filesystem::path& p) {
  const auto res = cueframe::deck::read_cfm_deck_json_only(p);
  return res.ok ? res.raw_deck_json : std::string("{}");
}

std::vector<std::string> collect_deck_asset_paths(const cueframe::deck::Deck& deck) {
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
  if (name.size() >= 4U && name.substr(name.size() - 4U) == ".cfm") {
    return true;
  }
  if (name.size() >= 10U && name.substr(name.size() - 10U) == ".deck.json") {
    return true;
  }
  return false;
}

std::string build_projects_list_json(const std::filesystem::path& root_dir,
                                     const std::filesystem::path& active_deck_path) {
  struct ProjEntry {
    std::string filename;
    std::string title;
    std::string first_slide_title;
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
      const auto meta = cueframe::deck::read_cfm_deck_json_only(p);
      if (!meta.ok) {
        continue;
      }
      const auto parsed = cueframe::deck::load_deck_from_string(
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
            if (el.type == cueframe::deck::ElementType::kChart) {
              has_chart = true;
            }
            if (found_pdf_asset.empty() &&
                (el.type == cueframe::deck::ElementType::kPdfHotspot ||
                 el.type == cueframe::deck::ElementType::kDiagramHotspot) &&
                !el.asset_path.empty()) {
              found_pdf_asset = el.asset_path;
              found_pdf_page = el.page;
            }
          }
        }
        if (!found_pdf_asset.empty()) {
          auto confined = cueframe::security::resolve_confined_path(root_dir, found_pdf_asset);
          if (confined.has_value() && !std::filesystem::exists(*confined, ec) &&
              meta.is_portable_archive) {
            // Lazily materialize assets of a newly dropped portable .cfm so its real cover renders!
            (void)cueframe::deck::open_cfm_or_json_deck(p, root_dir);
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
  oss << "{\"ok\":true,\"workspace_dir\":\"" << cueframe::ipc::json_escape(root_dir.string())
      << "\",\"active_file\":\"" << cueframe::ipc::json_escape(active_name)
      << "\",\"projects\":[";
  for (std::size_t i = 0U; i < items.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    const auto& it = items[i];
    oss << "{\"filename\":\"" << cueframe::ipc::json_escape(it.filename) << "\",\"title\":\""
        << cueframe::ipc::json_escape(it.title) << "\",\"first_slide_title\":\""
        << cueframe::ipc::json_escape(it.first_slide_title) << "\",\"preview_kind\":\""
        << cueframe::ipc::json_escape(it.preview_kind) << "\",\"slide_count\":" << it.slide_count
        << ",\"target_count\":" << it.target_count << ",\"preview_asset\":\""
        << cueframe::ipc::json_escape(it.preview_asset)
        << "\",\"preview_page\":" << it.preview_page
        << ",\"is_portable\":" << (it.is_portable ? "true" : "false")
        << ",\"is_active\":" << (it.is_active ? "true" : "false")
        << ",\"size_bytes\":" << it.size_bytes << ",\"modified_ms\":" << it.modified_ms << "}";
  }
  oss << "]}";
  return oss.str();
}

std::filesystem::path resolve_ui_directory() {
  if (const char* env_ui = std::getenv("CUEFRAME_UI_DIR");
      env_ui != nullptr && env_ui[0] != '\0' &&
      std::filesystem::exists(std::filesystem::path(env_ui) / "preview.html")) {
    return std::filesystem::path(env_ui);
  }
  if (std::filesystem::exists("ui/preview.html")) {
    return std::filesystem::current_path() / "ui";
  }
  return std::filesystem::path(CUEFRAME_DEFAULT_UI_DIR);
}

std::string format_transition_summary(const cueframe::deck::Slide& slide,
                                      std::string_view target_id) {
  if (target_id.empty()) {
    return "overview (no focus)";
  }
  const cueframe::deck::DeckTarget* dt = slide.find_target(target_id);
  if (dt == nullptr) {
    return std::string(target_id);
  }
  std::ostringstream oss;
  oss << cueframe::deck::to_string(dt->transition.action) << " " << std::fixed
      << std::setprecision(2) << dt->transition.zoom << "x";
  if (dt->transition.lines.has_value()) {
    oss << " L" << dt->transition.lines->start_line << "-" << dt->transition.lines->end_line;
  } else if (dt->transition.x_range.has_value()) {
    oss << " x=[" << dt->transition.x_range->start_x << ".." << dt->transition.x_range->end_x
        << "]";
    if (!dt->transition.series.empty()) {
      oss << " series=" << dt->transition.series;
    }
    if (!dt->transition.callout_x.empty()) {
      oss << " @x=" << dt->transition.callout_x;
    }
  } else if (!dt->transition.series.empty()) {
    oss << " series=" << dt->transition.series;
    if (!dt->transition.callout_x.empty()) {
      oss << " @x=" << dt->transition.callout_x;
    }
  } else if (!dt->transition.waypoints.empty()) {
    oss << " flow(" << dt->transition.waypoints.size() << " pts)";
  } else if (dt->transition.region.has_value()) {
    const auto& r = *dt->transition.region;
    oss << " pdf_rect(" << r.x << "," << r.y << "," << r.w << "," << r.h << ")";
  }
  if (!dt->transition.linked_targets.empty()) {
    oss << " +link[";
    for (std::size_t i = 0U; i < dt->transition.linked_targets.size(); ++i) {
      if (i > 0U) {
        oss << ",";
      }
      oss << dt->transition.linked_targets[i];
    }
    oss << "]";
  }
  return oss.str();
}

std::vector<std::string> build_slide_contextual_hotwords(const cueframe::deck::Slide& slide) {
  std::vector<std::string> hw = slide.hotwords;
  for (const auto& spec : slide.collect_target_specs()) {
    for (const std::string& trig : spec.triggers) {
      hw.push_back(trig);
    }
  }
  return hw;
}

std::string default_locale_for_deck(const cueframe::deck::Deck& deck) {
  if (deck.language == cueframe::deck::DeckLanguage::kItalian) {
    return "it-IT";
  }
  return "en-US";
}

std::filesystem::path resolve_whisper_model_path(const std::filesystem::path& override_path) {
  if (!override_path.empty()) {
    return override_path;
  }
  if (const char* env_m = std::getenv("CUEFRAME_WHISPER_MODEL");
      env_m != nullptr && env_m[0] != '\0' && std::filesystem::exists(env_m)) {
    return std::filesystem::path(env_m);
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    const std::filesystem::path app_sup =
        std::filesystem::path(home) / "Library/Application Support/Cueframe/models/ggml-base.bin";
    if (std::filesystem::exists(app_sup)) {
      return app_sup;
    }
  }
  if (std::filesystem::exists("models/ggml-base.bin")) {
    return std::filesystem::current_path() / "models/ggml-base.bin";
  }
  if (std::filesystem::exists("models/ggml-base.en.bin")) {
    return std::filesystem::current_path() / "models/ggml-base.en.bin";
  }
  return std::filesystem::path(CUEFRAME_DEFAULT_WHISPER_MODEL);
}

// Builds JSON messages adhering strictly to Cueframe IPC v1.
std::string build_deck_sync_json(std::string_view raw_deck_json, std::string_view active_slide_id,
                                 std::string_view active_target_id, bool frozen,
                                 int readiness_score, std::size_t diag_count,
                                 std::string_view asr_engine_label, std::int64_t ts_ms,
                                 bool live_sync = false) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"deck_sync\",\"ts_ms\":" << ts_ms
      << ",\"live_sync\":" << (live_sync ? "true" : "false") << ",\"slide_id\":\""
      << cueframe::ipc::json_escape(active_slide_id) << "\",\"target_id\":\""
      << cueframe::ipc::json_escape(active_target_id)
      << "\",\"frozen\":" << (frozen ? "true" : "false")
      << ",\"readiness_score\":" << readiness_score << ",\"diagnostics_count\":" << diag_count
      << ",\"asr_engine\":\"" << cueframe::ipc::json_escape(asr_engine_label)
      << "\",\"deck\":" << raw_deck_json << "}";
  return oss.str();
}

std::string build_slide_changed_json(std::string_view slide_id, std::size_t slide_index,
                                     std::string_view reason, int readiness_score,
                                     std::size_t diag_count, std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"slide_changed\",\"ts_ms\":" << ts_ms << ",\"slide_id\":\""
      << cueframe::ipc::json_escape(slide_id) << "\",\"slide_index\":" << slide_index
      << ",\"reason\":\"" << cueframe::ipc::json_escape(reason)
      << "\",\"readiness_score\":" << readiness_score << ",\"diagnostics_count\":" << diag_count
      << "}";
  return oss.str();
}

std::string build_status_json(bool frozen, std::string_view slide_id, std::string_view target_id,
                              float rms, std::int64_t ts_ms, bool auto_advance = true,
                              bool ready_for_next = false) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"engine_status\",\"ts_ms\":" << ts_ms
      << ",\"frozen\":" << (frozen ? "true" : "false")
      << ",\"auto_advance\":" << (auto_advance ? "true" : "false")
      << ",\"ready_for_next\":" << (ready_for_next ? "true" : "false") << ",\"slide_id\":\""
      << cueframe::ipc::json_escape(slide_id) << "\",\"target_id\":\""
      << cueframe::ipc::json_escape(target_id) << "\",\"rms\":" << std::fixed
      << std::setprecision(4) << rms << "}";
  return oss.str();
}

std::vector<cueframe::state::SlideNavSummary> build_slide_nav_summaries(
    const cueframe::deck::Deck& deck) {
  std::vector<cueframe::state::SlideNavSummary> out;
  out.reserve(deck.slides.size());
  for (const auto& s : deck.slides) {
    cueframe::state::SlideNavSummary sum;
    sum.id = s.id;
    sum.title = s.title;
    sum.keywords = s.hotwords;
    const auto specs = s.collect_target_specs();
    sum.target_count = specs.size();
    if (!specs.empty()) {
      sum.final_target_id = specs.back().id;
      for (const auto& sp : specs) {
        if (!sp.label.empty()) {
          sum.keywords.push_back(sp.label);
        }
        for (const auto& tr : sp.triggers) {
          sum.keywords.push_back(tr);
        }
      }
    }
    out.push_back(std::move(sum));
  }
  return out;
}

std::string build_transcript_json(std::string_view text, std::string_view match_id, float conf,
                                  std::int64_t match_us, bool is_final, std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"transcript_partial\",\"ts_ms\":" << ts_ms << ",\"text\":\""
      << cueframe::ipc::json_escape(text) << "\",\"target_id\":\""
      << cueframe::ipc::json_escape(match_id) << "\",\"confidence\":" << std::fixed
      << std::setprecision(3) << conf << ",\"latency_us\":" << match_us
      << ",\"is_final\":" << (is_final ? "true" : "false") << "}";
  return oss.str();
}

std::string build_focus_json(std::string_view target_id, float conf, std::int64_t latency_us,
                             std::string_view source, std::int64_t ts_ms) {
  if (target_id.empty()) {
    std::ostringstream oss;
    oss << "{\"v\":1,\"type\":\"reset_focus\",\"ts_ms\":" << ts_ms << "}";
    return oss.str();
  }
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"focus_target\",\"ts_ms\":" << ts_ms << ",\"target_id\":\""
      << cueframe::ipc::json_escape(target_id) << "\",\"confidence\":" << std::fixed
      << std::setprecision(3) << conf << ",\"latency_us\":" << latency_us << ",\"source\":\""
      << cueframe::ipc::json_escape(source) << "\"}";
  return oss.str();
}

std::string build_calibration_json(std::string_view type, std::string_view target_id,
                                   std::string_view phrase, std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"" << cueframe::ipc::json_escape(type) << "\",\"ts_ms\":" << ts_ms
      << ",\"target_id\":\"" << cueframe::ipc::json_escape(target_id) << "\",\"phrase\":\""
      << cueframe::ipc::json_escape(phrase) << "\"}";
  return oss.str();
}

// Keeps only the last max_words whitespace-separated words of an N-best ASR hypothesis.
std::string tail_words(std::string_view text, std::size_t max_words) {
  std::vector<std::string_view> words;
  std::size_t i = 0U;
  while (i < text.size()) {
    while (i < text.size() && text[i] == ' ') {
      ++i;
    }
    const std::size_t start = i;
    while (i < text.size() && text[i] != ' ') {
      ++i;
    }
    if (i > start) {
      words.push_back(text.substr(start, i - start));
    }
  }
  const std::size_t first = (words.size() > max_words) ? (words.size() - max_words) : 0U;
  std::string out;
  for (std::size_t w = first; w < words.size(); ++w) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(words[w]);
  }
  return out;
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

std::string serialize_vision_regions_json(const std::vector<cueframe::import::VisionDetectedRegion>& regions) {
  std::ostringstream oss;
  oss << "[";
  for (std::size_t i = 0U; i < regions.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    const auto& r = regions[i];
    oss << "{\"x\":" << std::fixed << std::setprecision(4) << r.x << ",\"y\":" << r.y
        << ",\"w\":" << r.w << ",\"h\":" << r.h << ",\"label\":\""
        << cueframe::ipc::json_escape(r.label) << "\",\"kind\":\""
        << cueframe::ipc::json_escape(r.kind) << "\",\"triggers\":[";
    for (std::size_t ti = 0U; ti < r.triggers.size(); ++ti) {
      if (ti > 0U) {
        oss << ",";
      }
      oss << "\"" << cueframe::ipc::json_escape(r.triggers[ti]) << "\"";
    }
    oss << "]}";
  }
  oss << "]";
  return oss.str();
}

std::string build_pdf_slides_json(const std::filesystem::path& pdf_abs_path,
                                  std::string_view rel_asset_path, std::string_view stem) {
  const int total_pages = std::max(1, cueframe::import::get_pdf_page_count(pdf_abs_path));
  const int pages_to_import = std::min(total_pages, 60);

  std::string clean_stem;
  for (const char c : cueframe::import::sanitize_import_filename(stem).substr(0U, 24U)) {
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
    // Instant (<1 ms/page) title extraction so even a 40-slide deck opens immediately with
    // 100% original graphics intact. Users can click Auto-Detect on any slide on demand.
    std::string title = cueframe::import::extract_pdf_page_title(pdf_abs_path, p);
    if (title.empty()) {
      title = "Slide " + std::to_string(p);
    }

    const std::string sid = "slide-" + clean_stem + "-p" + std::to_string(p);
    oss << "{\"id\":\"" << cueframe::ipc::json_escape(sid) << "\",\"title\":\""
        << cueframe::ipc::json_escape(title) << "\",\"layout\":\"single\",\"hotwords\":[],\"elements\":[{"
        << "\"id\":\"pdf-el-p" << p << "\",\"type\":\"pdf_hotspot\",\"asset_path\":\""
        << cueframe::ipc::json_escape(rel_asset_path) << "\",\"page\":" << p << ",\"targets\":[]}]}";
  }
  oss << "]";
  return oss.str();
}

// Shared authenticated POST /api/* dispatcher for Studio EDIT mode (import, PDF Vision, save-deck).
cueframe::ipc::HttpPostResponse handle_studio_api_post(
    const cueframe::ipc::HttpPostRequest& req, cueframe::deck::Deck& deck,
    std::string& raw_deck_json, std::filesystem::path& deck_file_path,
    std::size_t& slide_idx, const std::function<void(std::size_t)>& activate_slide,
    const std::function<void(int, bool)>& send_full_sync) {
  if (req.path == "/api/projects") {
    return {.status = "200 OK", .body = build_projects_list_json(deck.root_dir, deck_file_path)};
  }

  if (req.path == "/api/projects/open") {
    const std::string fname =
        cueframe::import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto confined = cueframe::security::resolve_confined_path(deck.root_dir, fname);
    if (!confined.has_value() || !std::filesystem::exists(*confined) ||
        !has_project_extension(*confined)) {
      return {.status = "404 Not Found",
              .body = "{\"ok\":false,\"error\":\"Project file not found\"}"};
    }
    const auto opened = cueframe::deck::open_cfm_or_json_deck(*confined, deck.root_dir);
    if (!opened.ok) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + cueframe::ipc::json_escape(opened.error) +
                      "\"}"};
    }
    const auto validated = cueframe::deck::load_deck_from_string(
        opened.raw_deck_json, opened.asset_root_dir, /*require_assets_exist=*/true);
    if (!validated.ok()) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" +
                      cueframe::ipc::json_escape(validated.error_message) + "\"}"};
    }
    deck = *validated.deck;
    raw_deck_json = opened.raw_deck_json;
    deck_file_path = *confined;
    slide_idx = 0U;
    activate_slide(0U);
    send_full_sync(0, false);
    return {.status = "200 OK",
            .body = "{\"ok\":true,\"opened_file\":\"" +
                    cueframe::ipc::json_escape(confined->filename().string()) + "\"}"};
  }

  if (req.path == "/api/projects/rename") {
    const std::string old_name =
        cueframe::import::sanitize_import_filename(get_query_param(req.query, "file"));
    std::string new_name =
        cueframe::import::sanitize_import_filename(get_query_param(req.query, "to"));
    const bool has_cfm =
        (new_name.size() >= 4U && new_name.substr(new_name.size() - 4U) == ".cfm");
    const bool has_dj =
        (new_name.size() >= 10U && new_name.substr(new_name.size() - 10U) == ".deck.json");
    if (!has_cfm && !has_dj) {
      new_name += ".cfm";
    }
    const auto src = cueframe::security::resolve_confined_path(deck.root_dir, old_name);
    const auto dst = cueframe::security::resolve_confined_path(deck.root_dir, new_name);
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
        cueframe::import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto src = cueframe::security::resolve_confined_path(deck.root_dir, src_name);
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
          (n == 1) ? (stem + "_copy.cfm") : (stem + "_copy_" + std::to_string(n) + ".cfm");
      const auto conf = cueframe::security::resolve_confined_path(deck.root_dir, cand);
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
        cueframe::import::sanitize_import_filename(get_query_param(req.query, "file"));
    const auto target = cueframe::security::resolve_confined_path(deck.root_dir, del_name);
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
    const auto confined = cueframe::security::resolve_confined_path(deck.root_dir, rel);
    if (!confined.has_value() || !std::filesystem::exists(*confined)) {
      return {.status = "404 Not Found", .body = "{\"ok\":false,\"error\":\"PDF asset not found\"}"};
    }
    const auto vis = cueframe::import::analyze_pdf_page_vision(*confined, page_num);
    if (!vis.ok) {
      return {.status = "500 Internal Server Error",
              .body = "{\"ok\":false,\"error\":\"" + cueframe::ipc::json_escape(vis.error) + "\"}"};
    }
    std::ostringstream oss;
    oss << "{\"ok\":true,\"page_count\":" << vis.page_count << ",\"page\":" << vis.page_number
        << ",\"page_title\":\"" << cueframe::ipc::json_escape(vis.page_title)
        << "\",\"regions\":" << serialize_vision_regions_json(vis.regions) << "}";
    return {.status = "200 OK", .body = oss.str()};
  }

  if (req.path == "/api/import") {
    const std::string raw_name =
        !req.filename.empty() ? req.filename : get_query_param(req.query, "filename");
    const std::string safe_name = cueframe::import::sanitize_import_filename(raw_name);
    const std::filesystem::path imports_abs = deck.root_dir / "imports";
    std::error_code ec;
    std::filesystem::create_directories(imports_abs, ec);

    const std::filesystem::path rel_path = std::filesystem::path("imports") / safe_name;
    const auto confined = cueframe::security::resolve_confined_path(deck.root_dir, rel_path);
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
      const int pages = cueframe::import::get_pdf_page_count(*confined);
      const std::string slides_json = build_pdf_slides_json(*confined, rel_str, stem);
      std::ostringstream oss;
      oss << "{\"ok\":true,\"kind\":\"pdf\",\"replace_deck\":true,\"deck_title\":\""
          << cueframe::ipc::json_escape(stem) << "\",\"asset_path\":\""
          << cueframe::ipc::json_escape(rel_str) << "\",\"page_count\":" << pages
          << ",\"slides\":" << slides_json << "}";
      return {.status = "200 OK", .body = oss.str()};
    }

    if (ext == ".pptx") {
      // Preserve 100% original PowerPoint visual fidelity by converting to a crisp vector PDF
      // locally (LibreOffice -> Keynote -> PowerPoint) instead of rewriting slides into text cards.
      const std::string pdf_name = stem + "_rendered.pdf";
      const std::filesystem::path pdf_abs = imports_abs / pdf_name;
      const std::string rel_pdf = "imports/" + pdf_name;
      const auto conv = cueframe::import::convert_pptx_to_pdf_native(*confined, pdf_abs);
      if (!conv.ok) {
        // Software-independent fallback: no LibreOffice / Keynote / PowerPoint installed.
        // Parse the OOXML .pptx purely in C++20 + zlib so slides, code, and live charts still open!
        const auto fallback =
            cueframe::import::import_pptx_bytes(req.body, imports_abs, "imports", stem);
        if (!fallback.ok) {
          return {.status = "422 Unprocessable Entity",
                  .body = "{\"ok\":false,\"error\":\"" +
                          cueframe::ipc::json_escape(conv.error + " (" + fallback.error + ")") +
                          "\"}"};
        }
        std::ostringstream fb;
        fb << "{\"ok\":true,\"kind\":\"pptx\",\"replace_deck\":true,\"deck_title\":\""
           << cueframe::ipc::json_escape(stem)
           << "\",\"renderer\":\"native-cpp (export PDF for exact layout)\",\"page_count\":"
           << fallback.extracted_slides << ",\"detected_charts\":[],\"slides\":"
           << fallback.slides_json << "}";
        return {.status = "200 OK", .body = fb.str()};
      }
      const int pages = cueframe::import::get_pdf_page_count(pdf_abs);
      const std::string slides_json = build_pdf_slides_json(pdf_abs, rel_pdf, stem);
      // Also extract any native OOXML embedded charts non-destructively so the user can
      // activate auto-analyzed interactive curves on slides that contain real PowerPoint charts!
      const auto charts =
          cueframe::import::extract_pptx_slide_charts(req.body, imports_abs, "imports", stem);
      std::ostringstream oss;
      oss << "{\"ok\":true,\"kind\":\"pptx\",\"replace_deck\":true,\"deck_title\":\""
          << cueframe::ipc::json_escape(stem) << "\",\"renderer\":\""
          << cueframe::ipc::json_escape(conv.renderer) << "\",\"asset_path\":\""
          << cueframe::ipc::json_escape(rel_pdf) << "\",\"page_count\":" << pages
          << ",\"detected_charts\":[";
      for (std::size_t ci = 0U; ci < charts.size(); ++ci) {
        if (ci > 0U) {
          oss << ",";
        }
        // Measure the exact pixel-accurate inner plot area directly from the rendered PDF page
        // (zero hardcoded margins! Keeps original PowerPoint titles, Y-ticks, and X-labels 100% untouched!)
        std::string ic_json = charts[ci].inline_chart_json;
#ifdef __APPLE__
        const auto pa = cueframe::import::detect_pdf_chart_plot_area(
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
            << cueframe::ipc::json_escape(charts[ci].title)
            << "\",\"series_count\":" << charts[ci].series_count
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
      const auto res = cueframe::import::build_csv_chart_element_json(csv_txt, rel_str, stem);
      if (!res.ok) {
        return {.status = "400 Bad Request",
                .body = "{\"ok\":false,\"error\":\"" + cueframe::ipc::json_escape(res.error) + "\"}"};
      }
      return {.status = "200 OK",
              .body = "{\"ok\":true,\"kind\":\"csv\",\"asset_path\":\"" +
                      cueframe::ipc::json_escape(rel_str) + "\",\"element\":" + res.element_json +
                      "}"};
    }

    // Source code import (.cpp, .cu, .hpp, .py, .rs, .js, .ts, .txt)
    const std::string src_txt(reinterpret_cast<const char*>(req.body.data()), req.body.size());
    const auto res = cueframe::import::build_code_element_json(src_txt, ext, stem);
    if (!res.ok) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" + cueframe::ipc::json_escape(res.error) + "\"}"};
    }
    return {.status = "200 OK",
            .body = "{\"ok\":true,\"kind\":\"code\",\"element\":" + res.element_json + "}"};
  }

  if (req.path == "/api/sync-deck" || req.path == "/api/save-deck") {
    const bool persist_to_disk = (req.path == "/api/save-deck");
    const std::string requested_slide = get_query_param(req.query, "slide");
    const std::string save_as_raw = get_query_param(req.query, "save_as");
    const std::string candidate_json(reinterpret_cast<const char*>(req.body.data()),
                                     req.body.size());
    const auto validated =
        cueframe::deck::load_deck_from_string(candidate_json, deck.root_dir,
                                              /*require_assets_exist=*/true);
    if (!validated.ok()) {
      return {.status = "400 Bad Request",
              .body = "{\"ok\":false,\"error\":\"" +
                      cueframe::ipc::json_escape(validated.error_message) + "\"}"};
    }

    std::filesystem::path write_target = deck_file_path;
    if (persist_to_disk && !save_as_raw.empty()) {
      std::string safe_slug = cueframe::import::sanitize_import_filename(save_as_raw);
      const bool has_cfm = (safe_slug.size() >= 4U &&
                            safe_slug.substr(safe_slug.size() - 4U) == ".cfm");
      const bool has_deck_json = (safe_slug.size() >= 10U &&
                                  safe_slug.substr(safe_slug.size() - 10U) == ".deck.json");
      if (!has_cfm && !has_deck_json) {
        safe_slug += ".cfm";
      }
      const auto confined_save =
          cueframe::security::resolve_confined_path(deck.root_dir, safe_slug);
      if (!confined_save.has_value()) {
        return {.status = "403 Forbidden",
                .body = "{\"ok\":false,\"error\":\"Unsafe save_as filename\"}"};
      }
      write_target = *confined_save;
    }

    if (persist_to_disk) {
      const bool write_as_portable_cfm = (write_target.extension() == ".cfm");
      if (write_as_portable_cfm) {
        const auto asset_paths = collect_deck_asset_paths(*validated.deck);
        const std::string arch_err = cueframe::deck::write_portable_cfm_archive(
            write_target, candidate_json, deck.root_dir, asset_paths);
        if (!arch_err.empty()) {
          return {.status = "500 Internal Server Error",
                  .body = "{\"ok\":false,\"error\":\"" + cueframe::ipc::json_escape(arch_err) +
                          "\"}"};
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

    // Keep the voice matcher & FSM locked onto the exact slide the user is viewing/editing!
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
    activate_slide(slide_idx);
    // Always broadcast to connected Stage/Presenter windows; mark live_sync so Edit ignores echo.
    send_full_sync(0, !persist_to_disk);

    const cueframe::nlp::HashedNgramEmbedder emb(256U);
    const cueframe::nlp::SlidePreAnalyzer pre(emb);
    const auto rep = pre.analyze(deck.slides[slide_idx].collect_target_specs());
    std::ostringstream oss;
    oss << "{\"ok\":true,\"saved\":" << (persist_to_disk ? "true" : "false")
        << ",\"saved_file\":\"" << cueframe::ipc::json_escape(write_target.filename().string())
        << "\",\"saved_path\":\"" << cueframe::ipc::json_escape(write_target.string())
        << "\",\"slide_id\":\"" << cueframe::ipc::json_escape(deck.slides[slide_idx].id)
        << "\",\"targets_count\":" << deck.slides[slide_idx].collect_target_specs().size()
        << ",\"readiness_score\":" << rep.readiness_score
        << ",\"diagnostics_count\":" << rep.diagnostics.size() << "}";
    return {.status = "200 OK", .body = oss.str()};
  }

  return {.status = "404 Not Found", .body = "{\"ok\":false,\"error\":\"Unknown API endpoint\"}"};
}

int run_preflight_on_deck(const cueframe::deck::Deck& deck) {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);

  std::cout << "DECK        " << deck.title << " (" << deck.id << ")\n";
  std::cout << "SLIDES      " << deck.slides.size() << "\n";
  std::cout << "----------------------------------------------------------------------------\n";

  for (const cueframe::deck::Slide& slide : deck.slides) {
    const auto specs = slide.collect_target_specs();
    const auto report = analyzer.analyze(specs);

    std::cout << "SLIDE       " << slide.id << " — " << slide.title << "\n";
    std::cout << "READINESS   " << report.readiness_score << "%   (targets: " << specs.size()
              << ", hotwords: " << slide.hotwords.size() << ")\n";

    for (const cueframe::deck::SlideElement& el : slide.elements) {
      if (el.resolved_asset_path.has_value()) {
        std::cout << "ASSET OK    [" << cueframe::deck::to_string(el.type) << "] "
                  << el.asset_path << "\n";
      }
    }

    for (const auto& d : report.diagnostics) {
      std::cout << "  [WARN]    " << d.message << "\n";
    }
    std::cout << "----------------------------------------------------------------------------\n";
  }
  return 0;
}

int run_simulation_on_deck(const cueframe::deck::Deck& deck) {
  const cueframe::deck::Slide& slide = deck.slides.front();
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);

  const auto specs = slide.collect_target_specs();
  matcher.index_slide(specs);

  cueframe::state::PresentationStateMachine fsm;
  fsm.load_slide_targets(slide.collect_ordered_target_ids());

  struct Step {
    std::int64_t ts_ms;
    std::string short_win;
    std::string med_win;
  };

  std::vector<Step> timeline;
  timeline.push_back({400, "good morning everyone", "good morning everyone welcome to this talk"});

  std::int64_t ts = 1200;
  for (const cueframe::nlp::SlideTargetSpec& t : specs) {
    if (!t.triggers.empty()) {
      timeline.push_back(
          {ts, "focus on " + t.triggers.front(), "now let us focus on " + t.triggers.front()});
      ts += 900;
    }
    if (!t.paraphrases.empty()) {
      timeline.push_back({ts, t.paraphrases.front(), t.paraphrases.front()});
      timeline.push_back({ts + 140, t.paraphrases.front(), t.paraphrases.front()});
      ts += 1000;
    }
  }
  timeline.push_back(
      {ts, "quick sip of water", "let me take a quick sip of water before questions"});

  const std::string token = cueframe::security::generate_session_token_hex();
  std::cout << "DECK        " << deck.title << "  |  SLIDE " << slide.id << "\n";
  std::cout << "IPC GUARD   127.0.0.1  |  TOKEN " << token.substr(0U, 12U) << "... (256-bit)\n";
  std::cout
      << "--------------------------------------------------------------------------------------\n";
  std::cout << "  TS(ms)   MATCH_US   CONF   ACTIVE_TARGET           STAGE_TRANSITION\n";
  std::cout
      << "--------------------------------------------------------------------------------------\n";

  for (const Step& step : timeline) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto decision = matcher.evaluate(step.short_win, step.med_win);
    const auto update = fsm.on_voice_match(decision, step.ts_ms);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_us =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    const std::string active =
        update.active_target_id.empty() ? "— (background)" : update.active_target_id;
    std::cout << std::setw(7) << step.ts_ms << "   " << std::setw(7) << elapsed_us << "   "
              << std::fixed << std::setprecision(2) << std::setw(4) << decision.confidence << "   "
              << std::left << std::setw(22) << active << "  "
              << format_transition_summary(slide, update.active_target_id) << std::right << "\n";
  }
  return 0;
}

int run_interactive_on_deck(cueframe::deck::Deck deck,
                            std::filesystem::path deck_file_path, std::uint16_t port) {
  std::size_t slide_idx = 0U;
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  cueframe::state::PresentationStateMachine fsm;
  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(8U, 20U);

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    transcript_buf.clear();
  };
  activate_slide(0U);

  std::string raw_deck_json = read_raw_file_text(deck_file_path);
  cueframe::ipc::LocalBridgeServer bridge({
      .bind_host = "127.0.0.1",
      .port = port,
      .ui_root_dir = resolve_ui_directory(),
      .deck_root_dir = deck.root_dir,
  });
  const std::string bridge_err = bridge.start();

  std::int64_t virtual_clock_ms = 1000;

  auto send_full_sync = [&](int client_id, bool live_sync = false) {
    const auto& s = deck.slides[slide_idx];
    const auto report = analyzer.analyze(s.collect_target_specs());
    const std::string msg =
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(),
                             report.readiness_score, report.diagnostics.size(), "INTERACTIVE CLI",
                             virtual_clock_ms, live_sync);
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  bridge.set_on_client_authenticated([&](int client_id) { send_full_sync(client_id, false); });
  bridge.set_on_http_post([&](const cueframe::ipc::HttpPostRequest& req) {
    return handle_studio_api_post(req, deck, raw_deck_json, deck_file_path, slide_idx,
                                  activate_slide, send_full_sync);
  });
  bridge.set_on_command([&](const cueframe::ipc::ClientCommandMessage& cmd) {
    if (cmd.type == "set_freeze") {
      fsm.set_frozen(cmd.frozen);
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, virtual_clock_ms));
    } else if (cmd.type == "manual_focus") {
      const auto u = fsm.manual_focus(cmd.target_id, virtual_clock_ms);
      bridge.broadcast_json(
          build_focus_json(u.active_target_id, 1.0F, 0, "manual", virtual_clock_ms));
    } else if (cmd.type == "manual_reset") {
      (void)fsm.manual_reset(virtual_clock_ms);
      bridge.broadcast_json(build_focus_json("", 1.0F, 0, "manual", virtual_clock_ms));
    } else if (cmd.type == "load_slide") {
      for (std::size_t i = 0U; i < deck.slides.size(); ++i) {
        if (deck.slides[i].id == cmd.slide_id) {
          activate_slide(i);
          const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
          bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                         "manual_load_slide", rep.readiness_score,
                                                         rep.diagnostics.size(), virtual_clock_ms));
          break;
        }
      }
    }
  });

  const auto& first_slide = deck.slides[slide_idx];
  const auto ordered_ids = first_slide.collect_ordered_target_ids();
  std::cout << "INTERACTIVE REPL — SLIDE: " << first_slide.title << "\n";
  if (bridge_err.empty()) {
    std::cout << "BROWSER UI  " << bridge.launch_url() << "\n";
  }
  std::cout << "Targets: ";
  for (std::size_t i = 0U; i < ordered_ids.size(); ++i) {
    if (i > 0U) {
      std::cout << ", ";
    }
    std::cout << ordered_ids[i];
  }
  std::cout
      << "\nCommands: type spoken words, or !freeze | !unfreeze | !reset | !focus <id> | !quit\n";
  std::cout << "----------------------------------------------------------------------------\n"
            << std::flush;

  std::string line;
  while (true) {
    bridge.poll_once(15);
    std::cout << "cueframe> " << std::flush;
    if (!std::getline(std::cin, line)) {
      break;
    }
    bridge.poll_once(0);
    if (line.empty()) {
      continue;
    }
    virtual_clock_ms += 600;

    if (line == "!quit" || line == "!exit") {
      break;
    }
    if (line == "!freeze") {
      fsm.set_frozen(true);
      bridge.broadcast_json(build_status_json(true, deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, virtual_clock_ms));
      std::cout << "  [STATE] FROZEN (voice ignored, manual !focus still active)\n";
      continue;
    }
    if (line == "!unfreeze") {
      fsm.set_frozen(false);
      bridge.broadcast_json(build_status_json(false, deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, virtual_clock_ms));
      std::cout << "  [STATE] LIVE\n";
      continue;
    }
    if (line == "!reset") {
      const auto u = fsm.manual_reset(virtual_clock_ms);
      transcript_buf.clear();
      bridge.broadcast_json(build_focus_json("", 1.0F, 0, "manual", virtual_clock_ms));
      std::cout << "  [MANUAL RESET] active="
                << (u.active_target_id.empty() ? "none" : u.active_target_id) << "\n";
      continue;
    }
    if (line.rfind("!focus ", 0U) == 0U) {
      const std::string tid = line.substr(7U);
      const auto u = fsm.manual_focus(tid, virtual_clock_ms);
      bridge.broadcast_json(
          build_focus_json(u.active_target_id, 1.0F, 0, "manual", virtual_clock_ms));
      std::cout << "  [MANUAL FOCUS] active=" << u.active_target_id << " -> "
                << format_transition_summary(deck.slides[slide_idx], u.active_target_id) << "\n";
      continue;
    }

    transcript_buf.ingest(cueframe::asr::StreamingToken{
        .text = line,
        .timestamp_ms = virtual_clock_ms,
        .acoustic_confidence = 1.0F,
        .is_stable = true,
        .is_full_utterance_snapshot = false,
    });

    const std::string short_win = transcript_buf.short_window();
    const std::string med_win = transcript_buf.medium_window();

    const auto t0 = std::chrono::steady_clock::now();
    const auto decision = matcher.evaluate(short_win, med_win);
    const auto update = fsm.on_voice_match(decision, virtual_clock_ms);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_us =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    bridge.broadcast_json(build_transcript_json(short_win, decision.target_id, decision.confidence,
                                                elapsed_us, true, virtual_clock_ms));
    if (update.changed) {
      const std::string_view src =
          (decision.source == cueframe::nlp::MatchSource::kLexical) ? "lexical" : "semantic";
      bridge.broadcast_json(build_focus_json(update.active_target_id, update.effective_confidence,
                                             elapsed_us, src, virtual_clock_ms));
    }
    bridge.poll_once(0);

    std::string fsm_status = "UNCHANGED";
    if (fsm.is_frozen()) {
      fsm_status = "FROZEN";
    } else if (update.changed) {
      fsm_status = "SWITCHED!";
    } else if (!decision.target_id.empty() && decision.target_id != update.active_target_id) {
      fsm_status = "PENDING 1/2 (waiting 2nd confirm)";
    }

    std::cout << "  [" << elapsed_us << " us] match="
              << (decision.target_id.empty() ? "background" : decision.target_id)
              << " (conf=" << std::fixed << std::setprecision(2) << decision.confidence
              << ", margin=" << decision.margin_over_runner_up << ")  |  fsm=" << fsm_status
              << "  |  screen="
              << (update.active_target_id.empty() ? "overview" : update.active_target_id) << " -> "
              << format_transition_summary(deck.slides[slide_idx], update.active_target_id) << "\n";
  }

  bridge.stop();
  return 0;
}

#ifdef __APPLE__
int run_live_microphone_on_deck(cueframe::deck::Deck deck,
                                std::filesystem::path deck_file_path,
                                const std::string& locale_id, std::uint16_t port,
                                const std::string& asr_choice,
                                const std::filesystem::path& whisper_model_override) {
  std::size_t slide_idx = 0U;
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  cueframe::state::PresentationStateMachine fsm;
  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(8U, 20U);

  const std::filesystem::path whisper_model = resolve_whisper_model_path(whisper_model_override);
  const bool want_whisper =
      (asr_choice == "whisper") ||
      (asr_choice == "auto" && cueframe::asr::WhisperStreamingAsr::is_backend_compiled() &&
       std::filesystem::exists(whisper_model));

  std::unique_ptr<cueframe::asr::AppleSpeechAsr> apple_asr;
  std::unique_ptr<cueframe::asr::WhisperStreamingAsr> whisper_asr;
  cueframe::asr::IStreamingAsr* asr = nullptr;
  std::string asr_banner;
  std::string asr_short_label;

  if (want_whisper) {
    std::cout << "Loading Whisper GGML model onto Apple M2 Metal GPU ("
              << whisper_model.filename().string() << ")..." << std::flush;
    whisper_asr = std::make_unique<cueframe::asr::WhisperStreamingAsr>(whisper_model, locale_id,
                                                                       /*use_gpu=*/true);
    const std::string w_err = whisper_asr->start();
    if (!w_err.empty()) {
      std::cout << "\n";
      std::cerr << "WHISPER START ERROR: " << w_err << "\n";
      return 3;
    }
    std::cout << " ready.\n";
    asr = whisper_asr.get();
    asr_banner = "WHISPER M2 METAL GPU | " + locale_id + " | " + whisper_model.filename().string();
    asr_short_label = "WHISPER METAL";
  } else {
    apple_asr = std::make_unique<cueframe::asr::AppleSpeechAsr>(locale_id, /*require_on_device=*/true);
    const std::string a_err = apple_asr->start();
    if (!a_err.empty()) {
      std::cerr << "ASR START ERROR: " << a_err << "\n";
      return 3;
    }
    asr = apple_asr.get();
    asr_banner = "APPLE M2 NEURAL ENGINE | " + locale_id;
    asr_short_label = "APPLE NEURAL";
  }

  auto stop_asr = [&]() {
    if (whisper_asr) {
      whisper_asr->stop();
    }
    if (apple_asr) {
      apple_asr->stop();
    }
  };

  // Voice calibration state: phrases learned from the speaker's real accent survive slide changes.
  std::unordered_map<std::string, std::vector<std::string>> learned_phrases;
  std::string calib_target_id;
  std::string calib_latest_partial;
  std::int64_t calib_armed_ms = 0;

  const auto t_origin = std::chrono::steady_clock::now();
  auto current_ms = [&]() -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t_origin)
        .count();
  };

  cueframe::state::SlideNavigator navigator;
  navigator.index_deck(build_slide_nav_summaries(deck));

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    for (const auto& [tid, phrases] : learned_phrases) {
      for (const std::string& p : phrases) {
        matcher.record_rehearsal_positive(tid, p);
      }
    }
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    navigator.index_deck(build_slide_nav_summaries(deck));
    navigator.on_slide_entered(slide_idx, current_ms());
    asr->set_slide_hotwords(build_slide_contextual_hotwords(s));
    transcript_buf.clear();
    calib_target_id.clear();
    calib_latest_partial.clear();
  };
  activate_slide(0U);

  std::string raw_deck_json = read_raw_file_text(deck_file_path);
  cueframe::ipc::LocalBridgeServer bridge({
      .bind_host = "127.0.0.1",
      .port = port,
      .ui_root_dir = resolve_ui_directory(),
      .deck_root_dir = deck.root_dir,
  });
  const std::string bridge_err = bridge.start();
  if (!bridge_err.empty()) {
    std::cerr << "BRIDGE WARNING: " << bridge_err << " (continuing CLI-only)\n";
  }

  auto finish_calibration = [&](const std::string& phrase, std::int64_t now_ms) {
    matcher.record_rehearsal_positive(calib_target_id, phrase);
    learned_phrases[calib_target_id].push_back(phrase);
    (void)fsm.manual_focus(calib_target_id, now_ms);
    bridge.broadcast_json(
        build_calibration_json("calibration_learned", calib_target_id, phrase, now_ms));
    bridge.broadcast_json(build_focus_json(calib_target_id, 1.0F, 0, "manual", now_ms));
    std::cout << "\r                                                                              \r"
              << ">>> [VOICE CALIBRATED] " << calib_target_id << "  <==  \"" << phrase << "\"\n"
              << std::flush;
    calib_target_id.clear();
    calib_latest_partial.clear();
  };

  cueframe::audio::CoreAudioCapture mic(16000U * 5U, 640U);
  const std::string mic_err = mic.start();
  if (!mic_err.empty()) {
    bridge.stop();
    stop_asr();
    std::cerr << "MICROPHONE START ERROR: " << mic_err << "\n";
    return 4;
  }

  std::signal(SIGINT, handle_sigint);
  g_keep_running.store(true, std::memory_order_release);

  auto send_full_sync = [&](int client_id, bool live_sync = false) {
    const auto& s = deck.slides[slide_idx];
    const auto report = analyzer.analyze(s.collect_target_specs());
    const std::string msg =
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(),
                             report.readiness_score, report.diagnostics.size(), asr_short_label,
                             current_ms(), live_sync);
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  cueframe::audio::EnergyVadGate vad(
      cueframe::audio::VadConfig{.rms_threshold = 0.003F, .hangover_chunks = 6});
  bool noise_calib_active = false;
  std::int64_t noise_calib_end_ms = 0;
  double noise_rms_sum = 0.0;
  std::size_t noise_rms_samples = 0U;
  float noise_rms_peak = 0.0F;

  auto build_audio_devices_payload = [&](bool as_ws_event) -> std::string {
    const auto devs = cueframe::audio::CoreAudioCapture::list_input_devices();
    const float gate_rms =
        whisper_asr ? whisper_asr->voice_rms_threshold() : vad.rms_threshold();
    std::ostringstream oss;
    oss << "{\"v\":1,\"ok\":true";
    if (as_ws_event) {
      oss << ",\"type\":\"audio_devices\"";
    }
    oss << ",\"active_uid\":\"" << cueframe::ipc::json_escape(mic.active_device_uid())
        << "\",\"active_name\":\"" << cueframe::ipc::json_escape(mic.device_name())
        << "\",\"noise_threshold\":" << std::fixed << std::setprecision(4) << gate_rms
        << ",\"devices\":[";
    for (std::size_t i = 0U; i < devs.size(); ++i) {
      if (i > 0U) {
        oss << ",";
      }
      oss << "{\"uid\":\"" << cueframe::ipc::json_escape(devs[i].uid) << "\",\"name\":\""
          << cueframe::ipc::json_escape(devs[i].name)
          << "\",\"is_default\":" << (devs[i].is_default ? "true" : "false") << "}";
    }
    oss << "]}";
    return oss.str();
  };

  bridge.set_on_client_authenticated([&](int client_id) {
    send_full_sync(client_id, false);
    bridge.send_to_client(client_id, build_audio_devices_payload(true));
    std::cout << "\r                                                                              \r"
              << "[UI CONNECTED] Browser surface authenticated (active tabs: "
              << bridge.authenticated_client_count() << ")\n"
              << std::flush;
  });

  bridge.set_on_http_post([&](const cueframe::ipc::HttpPostRequest& req) {
    if (req.path == "/api/audio-devices") {
      return cueframe::ipc::HttpPostResponse{.status = "200 OK",
                                             .body = build_audio_devices_payload(false)};
    }
    const auto resp = handle_studio_api_post(req, deck, raw_deck_json, deck_file_path, slide_idx,
                                             activate_slide, send_full_sync);
    std::cout << "\r                                                                              \r"
              << "[STUDIO API] POST " << req.path << " -> " << resp.status << "\n"
              << std::flush;
    return resp;
  });

  bridge.set_on_command([&](const cueframe::ipc::ClientCommandMessage& cmd) {
    const std::int64_t now_ms = current_ms();
    if (cmd.type == "set_freeze") {
      fsm.set_frozen(cmd.frozen);
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, now_ms,
                                              navigator.auto_advance_enabled(),
                                              navigator.is_armed_for_next(now_ms)));
    } else if (cmd.type == "set_auto_advance") {
      navigator.set_auto_advance_enabled(cmd.enabled);
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, now_ms,
                                              navigator.auto_advance_enabled(),
                                              navigator.is_armed_for_next(now_ms)));
    } else if (cmd.type == "select_audio_device") {
      const std::string dev_err = mic.set_input_device_uid(cmd.device_uid);
      asr->reset();
      transcript_buf.clear();
      bridge.broadcast_json(build_audio_devices_payload(true));
      std::cout << "\r                                                                              \r"
                << "[AUDIO DEVICE] Switched to: " << mic.device_name()
                << (dev_err.empty() ? "" : (" (warn: " + dev_err + ")")) << "\n"
                << std::flush;
    } else if (cmd.type == "calibrate_noise_floor") {
      noise_calib_active = true;
      noise_calib_end_ms = now_ms + 1800;
      noise_rms_sum = 0.0;
      noise_rms_samples = 0U;
      noise_rms_peak = 0.0F;
      bridge.broadcast_json("{\"v\":1,\"type\":\"noise_calibration_started\"}");
    } else if (cmd.type == "manual_focus") {
      const auto u = fsm.manual_focus(cmd.target_id, now_ms);
      navigator.on_target_visited(u.active_target_id);
      bridge.broadcast_json(build_focus_json(u.active_target_id, 1.0F, 0, "manual", now_ms));
    } else if (cmd.type == "manual_reset") {
      (void)fsm.manual_reset(now_ms);
      bridge.broadcast_json(build_focus_json("", 1.0F, 0, "manual", now_ms));
    } else if (cmd.type == "load_slide") {
      for (std::size_t i = 0U; i < deck.slides.size(); ++i) {
        if (deck.slides[i].id == cmd.slide_id) {
          activate_slide(i);
          const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
          bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                         "manual_load_slide", rep.readiness_score,
                                                         rep.diagnostics.size(), now_ms));
          break;
        }
      }
    } else if (cmd.type == "calibrate_target") {
      if (deck.slides[slide_idx].find_target(cmd.target_id) != nullptr) {
        calib_target_id = cmd.target_id;
        calib_latest_partial.clear();
        calib_armed_ms = now_ms;
        transcript_buf.clear();
        bridge.broadcast_json(
            build_calibration_json("calibration_armed", calib_target_id, "", now_ms));
        std::cout << "\r                                                                              \r"
                  << "[CALIBRATING] Say your natural phrase for '" << calib_target_id << "' now...\n"
                  << std::flush;
      }
    } else if (cmd.type == "cancel_calibration") {
      if (!calib_target_id.empty()) {
        const std::string cancelled_id = calib_target_id;
        calib_target_id.clear();
        calib_latest_partial.clear();
        transcript_buf.clear();
        bridge.broadcast_json(
            build_calibration_json("calibration_cancelled", cancelled_id, "", now_ms));
        std::cout << "\r                                                                              \r"
                  << "[CALIBRATING] Cancelled.\n"
                  << std::flush;
      }
    }
  });

  const auto& slide0 = deck.slides[slide_idx];
  const auto ordered_ids = slide0.collect_ordered_target_ids();
  std::cout << "============================================================================\n";
  std::cout << "CUEFRAME LIVE ENGINE   [● " << asr_banner << "]\n";
  std::cout << "INPUT MIC   " << mic.device_name() << "\n";
  if (bridge_err.empty()) {
    std::cout << "OPEN UI     " << bridge.launch_url() << "\n";
  }
  std::cout << "SLIDE       " << slide0.title << "\n";
  std::cout << "TARGETS     ";
  for (std::size_t i = 0U; i < ordered_ids.size(); ++i) {
    if (i > 0U) {
      std::cout << "  ·  ";
    }
    std::cout << ordered_ids[i];
  }
  std::cout << "\nCmd+Click OPEN UI above to watch slides react live! Press Ctrl+C to stop.\n";
  std::cout << "============================================================================\n"
            << std::flush;

  std::array<float, 640> pcm_chunk{};
  std::int64_t last_meter_print_ms = 0;
  std::string latest_short_win;
  std::string latest_match_label = "background";
  float latest_match_conf = 0.0F;

  while (g_keep_running.load(std::memory_order_relaxed)) {
    const std::int64_t now_ms = current_ms();
    bridge.poll_once(0);

    bool did_work = false;
    while (true) {
      const std::size_t n = mic.read_samples(pcm_chunk);
      if (n == 0U) {
        break;
      }
      did_work = true;
      const std::span<const float> slice(pcm_chunk.data(), n);
      (void)vad.process_chunk(slice);
      if (noise_calib_active) {
        const float r = vad.last_rms();
        noise_rms_sum += static_cast<double>(r);
        ++noise_rms_samples;
        if (r > noise_rms_peak) {
          noise_rms_peak = r;
        }
        if (now_ms >= noise_calib_end_ms) {
          noise_calib_active = false;
          const float avg_rms = (noise_rms_samples > 0U)
                                    ? static_cast<float>(noise_rms_sum /
                                                         static_cast<double>(noise_rms_samples))
                                    : 0.004F;
          const float calibrated =
              std::clamp(std::max(avg_rms * 2.8F, noise_rms_peak * 1.65F), 0.006F, 0.045F);
          vad.set_rms_threshold(std::max(0.003F, calibrated * 0.65F));
          if (whisper_asr) {
            whisper_asr->set_voice_rms_threshold(calibrated);
          }
          asr->reset();
          std::ostringstream cal_oss;
          cal_oss << "{\"v\":1,\"type\":\"noise_calibrated\",\"threshold\":" << std::fixed
                  << std::setprecision(4) << calibrated << ",\"ambient_rms\":" << avg_rms << "}";
          bridge.broadcast_json(cal_oss.str());
          bridge.broadcast_json(build_audio_devices_payload(true));
        }
      } else {
        asr->push_audio(slice, now_ms);
      }
    }

    const auto tokens = asr->poll_tokens();
    for (const auto& tok : tokens) {
      did_work = true;
      transcript_buf.ingest(tok);

      const std::string short_win = transcript_buf.short_window();
      const std::string med_win = transcript_buf.medium_window();
      latest_short_win = short_win;

      // Calibration mode: capture what the ASR actually hears for this speaker, no matching.
      if (!calib_target_id.empty()) {
        calib_latest_partial = short_win;
        bridge.broadcast_json(build_transcript_json(short_win, "", 0.0F, 0, tok.is_stable, now_ms));
        if (tok.is_stable && !short_win.empty()) {
          finish_calibration(short_win, now_ms);
        }
        continue;
      }

      const auto m0 = std::chrono::steady_clock::now();
      auto decision = matcher.evaluate(short_win, med_win);
      // N-best rescue: if the top-1 transcript is rejected, try Apple's alternative hypotheses.
      if (decision.target_id.empty()) {
        for (const std::string& alt : tok.alternatives) {
          auto alt_dec = matcher.evaluate(tail_words(alt, 8U), "");
          if (!alt_dec.target_id.empty() && alt_dec.confidence * 0.95F > decision.confidence) {
            alt_dec.confidence *= 0.95F;
            decision = alt_dec;
          }
        }
      }
      const auto update = fsm.on_voice_match(decision, now_ms);
      const auto m1 = std::chrono::steady_clock::now();
      const auto match_us =
          std::chrono::duration_cast<std::chrono::microseconds>(m1 - m0).count();

      latest_match_label = decision.target_id.empty() ? "background" : decision.target_id;
      latest_match_conf = decision.confidence;

      bridge.broadcast_json(build_transcript_json(short_win, decision.target_id,
                                                  decision.confidence, match_us, tok.is_stable,
                                                  now_ms));

      if (update.changed) {
        navigator.on_target_visited(update.active_target_id);
        const std::string_view src =
            (decision.source == cueframe::nlp::MatchSource::kLexical) ? "lexical" : "semantic";
        bridge.broadcast_json(build_focus_json(
            update.active_target_id, update.effective_confidence, match_us, src, now_ms));

        std::cout << "\r                                                                           "
                     "                         \r";
        std::cout << ">>> [FOCUS SWITCH | " << match_us << " us | conf=" << std::fixed
                  << std::setprecision(2) << update.effective_confidence << "]  "
                  << update.active_target_id << "  -->  "
                  << format_transition_summary(deck.slides[slide_idx], update.active_target_id)
                  << "\n"
                  << std::flush;
      } else if (!fsm.is_frozen()) {
        // Evaluate ONLY the current utterance (`tok.text`), never stale history from `short_win`,
        // so previous navigation phrases never ghost-retrigger on subsequent speech!
        const auto nav_dec = navigator.evaluate_utterance(tok.text, tok.is_stable, now_ms);
        if (nav_dec.kind != cueframe::state::NavigationKind::kNone &&
            nav_dec.target_slide_index < deck.slides.size() &&
            nav_dec.target_slide_index != slide_idx) {
          activate_slide(nav_dec.target_slide_index);
          asr->reset();
          const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
          bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                         nav_dec.reason, rep.readiness_score,
                                                         rep.diagnostics.size(), now_ms));
          std::cout << "\r                                                                         "
                       "                           \r";
          std::cout << ">>> [VOICE SLIDE NAV | " << nav_dec.reason << "]  -->  Slide "
                    << (slide_idx + 1U) << ": " << deck.slides[slide_idx].title << "\n"
                    << std::flush;
          break;
        }
      }
      if (tok.is_stable) {
        const std::string scr =
            fsm.active_target_id().empty() ? "overview" : fsm.active_target_id();
        std::cout << "\r  [uttered] \"" << latest_short_win << "\"  |  match=" << latest_match_label
                  << " (" << std::fixed << std::setprecision(2) << latest_match_conf
                  << ")  |  screen=" << scr << "                    \n"
                  << std::flush;
      }
    }

    if (!fsm.is_frozen() && calib_target_id.empty()) {
      const auto pending_nav = navigator.poll_pending(now_ms);
      if (pending_nav.kind != cueframe::state::NavigationKind::kNone &&
          pending_nav.target_slide_index < deck.slides.size() &&
          pending_nav.target_slide_index != slide_idx) {
        activate_slide(pending_nav.target_slide_index);
        asr->reset();
        const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
        bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                       pending_nav.reason, rep.readiness_score,
                                                       rep.diagnostics.size(), now_ms));
        std::cout << "\r                                                                           "
                     "                         \r";
        std::cout << ">>> [VOICE SLIDE NAV | " << pending_nav.reason << "]  -->  Slide "
                  << (slide_idx + 1U) << ": " << deck.slides[slide_idx].title << "\n"
                  << std::flush;
      }
    }

    if (!calib_target_id.empty() && (now_ms - calib_armed_ms) >= 6000) {
      if (!calib_latest_partial.empty()) {
        finish_calibration(calib_latest_partial, now_ms);
      } else {
        bridge.broadcast_json(
            build_calibration_json("calibration_cancelled", calib_target_id, "", now_ms));
        calib_target_id.clear();
      }
    }

    if ((now_ms - last_meter_print_ms) >= 120) {
      last_meter_print_ms = now_ms;
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), vad.last_rms(), now_ms,
                                              navigator.auto_advance_enabled(),
                                              navigator.is_armed_for_next(now_ms)));
      const std::string scr = fsm.active_target_id().empty() ? "overview" : fsm.active_target_id();
      std::cout << "\r  mic " << render_vu_bar(vad.last_rms()) << " | tabs="
                << bridge.authenticated_client_count() << " | screen=" << scr
                << " | match=" << latest_match_label << "(" << std::fixed << std::setprecision(2)
                << latest_match_conf << ") | voice: \"" << latest_short_win << "\"     "
                << std::flush;
    }

    bridge.poll_once(0);

    if (!did_work) {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    }
  }

  mic.stop();
  stop_asr();
  bridge.stop();
  std::cout << "\nStopped cleanly. Dropped audio samples: " << mic.dropped_samples() << "\n";
  return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
  std::string_view mode = "--simulate";
  std::filesystem::path deck_path = "examples/gpu_bottleneck.deck.json";
  std::string locale_override;
  std::string asr_choice = "auto"; // "auto" (prefers Whisper Metal if model present), "whisper", "apple"
  std::filesystem::path whisper_model_override;
  std::uint16_t port = 9070U;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--preflight" || arg == "--simulate" || arg == "--interactive" || arg == "--live") {
      mode = arg;
    } else if (arg == "--lang" && (i + 1) < argc) {
      locale_override = argv[++i];
    } else if (arg == "--asr" && (i + 1) < argc) {
      asr_choice = argv[++i];
    } else if (arg == "--model" && (i + 1) < argc) {
      whisper_model_override = argv[++i];
    } else if (arg == "--port" && (i + 1) < argc) {
      const int p = std::stoi(argv[++i]);
      if (p > 0 && p <= 65535) {
        port = static_cast<std::uint16_t>(p);
      }
    } else if (!arg.empty() && arg[0] != '-') {
      deck_path = arg;
    }
  }

  const auto opened = cueframe::deck::open_cfm_or_json_deck(deck_path, deck_path.parent_path());
  if (!opened.ok) {
    std::cerr << "DECK LOAD ERROR: " << opened.error << "\n";
    return 2;
  }
  const auto loaded = cueframe::deck::load_deck_from_string(
      opened.raw_deck_json, opened.asset_root_dir, /*require_assets_exist=*/true);
  if (!loaded.ok()) {
    std::cerr << "DECK LOAD ERROR: " << loaded.error_message << "\n";
    return 2;
  }

  if (mode == "--preflight") {
    return run_preflight_on_deck(*loaded.deck);
  }
  if (mode == "--simulate") {
    return run_simulation_on_deck(*loaded.deck);
  }
  if (mode == "--interactive") {
    return run_interactive_on_deck(*loaded.deck, deck_path, port);
  }
#ifdef __APPLE__
  if (mode == "--live") {
    const std::string loc =
        locale_override.empty() ? default_locale_for_deck(*loaded.deck) : locale_override;
    return run_live_microphone_on_deck(*loaded.deck, deck_path, loc, port, asr_choice,
                                       whisper_model_override);
  }
#endif

  std::cerr << "Usage: cueframe_cli [--preflight | --simulate | --interactive | --live] "
               "[path/to/deck.json] [--asr auto|whisper|apple] [--model models/ggml-base.bin] "
               "[--lang en|it|auto|en-US|it-IT] [--port 9070]\n";
  return 1;
}
