#include "deckavox/asr/apple_speech_asr.hpp"
#include "deckavox/asr/transcript_buffer.hpp"
#include "deckavox/asr/whisper_asr.hpp"
#include "deckavox/audio/audio_capture.hpp"
#include "deckavox/audio/speaker_verifier.hpp"
#include "deckavox/audio/vad_gate.hpp"
#include "deckavox/audio/wav_reader.hpp"
#include "deckavox/deck/dvox_archive.hpp"
#include "deckavox/deck/deck_loader.hpp"
#include "deckavox/ipc/local_bridge_server.hpp"
#include "deckavox/ipc/studio_api.hpp"
#include "deckavox/nlp/matcher.hpp"
#include "deckavox/nlp/pre_analyzer.hpp"
#include "deckavox/nlp/voice_profile.hpp"
#include "deckavox/security/security.hpp"
#include "deckavox/state/slide_navigator.hpp"
#include "deckavox/state/state_machine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>
#endif

#ifndef DECKAVOX_DEFAULT_UI_DIR
#define DECKAVOX_DEFAULT_UI_DIR "ui"
#endif

#ifndef DECKAVOX_DEFAULT_WHISPER_MODEL
#define DECKAVOX_DEFAULT_WHISPER_MODEL "models/ggml-base.bin"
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
  const auto res = deckavox::deck::read_dvox_deck_json_only(p);
  return res.ok ? res.raw_deck_json : std::string("{}");
}

std::filesystem::path resolve_ui_directory() {
  if (const char* env_ui = std::getenv("DECKAVOX_UI_DIR");
      env_ui != nullptr && env_ui[0] != '\0' &&
      std::filesystem::exists(std::filesystem::path(env_ui) / "preview.html")) {
    return std::filesystem::path(env_ui);
  }
  if (std::filesystem::exists("ui/preview.html")) {
    return std::filesystem::current_path() / "ui";
  }
  return std::filesystem::path(DECKAVOX_DEFAULT_UI_DIR);
}

std::string format_transition_summary(const deckavox::deck::Slide& slide,
                                      std::string_view target_id) {
  if (target_id.empty()) {
    return "overview (no focus)";
  }
  const deckavox::deck::DeckTarget* dt = slide.find_target(target_id);
  if (dt == nullptr) {
    return std::string(target_id);
  }
  std::ostringstream oss;
  oss << deckavox::deck::to_string(dt->transition.action) << " " << std::fixed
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

std::vector<std::string> build_slide_contextual_hotwords(const deckavox::deck::Slide& slide) {
  std::vector<std::string> hw = slide.hotwords;
  for (const auto& spec : slide.collect_target_specs()) {
    for (const std::string& trig : spec.triggers) {
      hw.push_back(trig);
    }
  }
  return hw;
}

std::string normalize_ui_language(std::string_view lang_or_locale) {
  if (lang_or_locale.size() >= 2U && (lang_or_locale[0] == 'i' || lang_or_locale[0] == 'I') &&
      (lang_or_locale[1] == 't' || lang_or_locale[1] == 'T')) {
    return "it";
  }
  return "en";
}

std::filesystem::path resolve_whisper_base_model_path(const std::filesystem::path& override_path) {
  if (!override_path.empty()) {
    return override_path;
  }
  if (const char* env_m = std::getenv("DECKAVOX_WHISPER_MODEL");
      env_m != nullptr && env_m[0] != '\0' && std::filesystem::exists(env_m)) {
    return std::filesystem::path(env_m);
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    const std::filesystem::path app_sup =
        std::filesystem::path(home) / "Library/Application Support/Deckavox/models/ggml-base.bin";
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
  return std::filesystem::path(DECKAVOX_DEFAULT_WHISPER_MODEL);
}

std::filesystem::path resolve_whisper_italian_model_path() {
  if (const char* env_m = std::getenv("DECKAVOX_WHISPER_MODEL_IT");
      env_m != nullptr && env_m[0] != '\0' && std::filesystem::exists(env_m)) {
    return std::filesystem::path(env_m);
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    const std::filesystem::path app_sup =
        std::filesystem::path(home) /
        "Library/Application Support/Deckavox/models/ggml-small-q5_1.bin";
    if (std::filesystem::exists(app_sup)) {
      return app_sup;
    }
  }
  if (std::filesystem::exists("models/ggml-small-q5_1.bin")) {
    return std::filesystem::current_path() / "models/ggml-small-q5_1.bin";
  }
  return {};
}

bool is_italian_model_installed() {
  const std::filesystem::path p = resolve_whisper_italian_model_path();
  if (p.empty()) {
    return false;
  }
  std::error_code ec;
  const auto sz = std::filesystem::file_size(p, ec);
  return !ec && sz >= 50U * 1024U * 1024U;
}

std::filesystem::path resolve_whisper_model_path(const std::filesystem::path& override_path,
                                                 std::string_view lang = "en") {
  if (!override_path.empty()) {
    return override_path;
  }
  if (normalize_ui_language(lang) == "it" && is_italian_model_installed()) {
    return resolve_whisper_italian_model_path();
  }
  return resolve_whisper_base_model_path({});
}

std::string serialize_diagnostics_json(
    const std::vector<deckavox::nlp::PreFlightDiagnostic>& diagnostics) {
  std::ostringstream oss;
  oss << "[";
  const std::size_t limit = std::min<std::size_t>(diagnostics.size(), 6U);
  for (std::size_t i = 0U; i < limit; ++i) {
    if (i > 0U) {
      oss << ",";
    }
    oss << "\"" << deckavox::ipc::json_escape(diagnostics[i].message) << "\"";
  }
  oss << "]";
  return oss.str();
}

// Builds JSON messages adhering strictly to Deckavox IPC v1.
std::string build_deck_sync_json(std::string_view raw_deck_json, std::string_view active_slide_id,
                                 std::string_view active_target_id, bool frozen,
                                 const deckavox::nlp::PreFlightReport& report,
                                 std::string_view asr_engine_label, std::int64_t ts_ms,
                                 bool live_sync = false) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"deck_sync\",\"ts_ms\":" << ts_ms
      << ",\"live_sync\":" << (live_sync ? "true" : "false") << ",\"slide_id\":\""
      << deckavox::ipc::json_escape(active_slide_id) << "\",\"target_id\":\""
      << deckavox::ipc::json_escape(active_target_id)
      << "\",\"frozen\":" << (frozen ? "true" : "false")
      << ",\"readiness_score\":" << report.readiness_score
      << ",\"diagnostics_count\":" << report.diagnostics.size()
      << ",\"diagnostics\":" << serialize_diagnostics_json(report.diagnostics)
      << ",\"asr_engine\":\"" << deckavox::ipc::json_escape(asr_engine_label)
      << "\",\"deck\":" << raw_deck_json << "}";
  return oss.str();
}

std::string build_slide_changed_json(std::string_view slide_id, std::size_t slide_index,
                                     std::string_view reason,
                                     const deckavox::nlp::PreFlightReport& report,
                                     std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"slide_changed\",\"ts_ms\":" << ts_ms << ",\"slide_id\":\""
      << deckavox::ipc::json_escape(slide_id) << "\",\"slide_index\":" << slide_index
      << ",\"reason\":\"" << deckavox::ipc::json_escape(reason)
      << "\",\"readiness_score\":" << report.readiness_score
      << ",\"diagnostics_count\":" << report.diagnostics.size()
      << ",\"diagnostics\":" << serialize_diagnostics_json(report.diagnostics) << "}";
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
      << deckavox::ipc::json_escape(slide_id) << "\",\"target_id\":\""
      << deckavox::ipc::json_escape(target_id) << "\",\"rms\":" << std::fixed
      << std::setprecision(4) << rms << "}";
  return oss.str();
}

std::vector<deckavox::state::SlideNavSummary> build_slide_nav_summaries(
    const deckavox::deck::Deck& deck) {
  std::vector<deckavox::state::SlideNavSummary> out;
  out.reserve(deck.slides.size());
  for (const auto& s : deck.slides) {
    deckavox::state::SlideNavSummary sum;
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
                                  std::int64_t match_us, bool is_final, std::int64_t ts_ms,
                                  float margin = 1.0F, std::int64_t e2e_ms = -1,
                                  bool negated = false) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"transcript_partial\",\"ts_ms\":" << ts_ms << ",\"text\":\""
      << deckavox::ipc::json_escape(text) << "\",\"target_id\":\""
      << deckavox::ipc::json_escape(match_id) << "\",\"confidence\":" << std::fixed
      << std::setprecision(3) << conf << ",\"margin\":" << margin << ",\"latency_us\":" << match_us
      << ",\"e2e_ms\":" << e2e_ms << ",\"is_final\":" << (is_final ? "true" : "false")
      << ",\"negated\":" << (negated ? "true" : "false") << "}";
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
      << deckavox::ipc::json_escape(target_id) << "\",\"confidence\":" << std::fixed
      << std::setprecision(3) << conf << ",\"latency_us\":" << latency_us << ",\"source\":\""
      << deckavox::ipc::json_escape(source) << "\"}";
  return oss.str();
}

std::string build_calibration_json(std::string_view type, std::string_view target_id,
                                   std::string_view phrase, std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"" << deckavox::ipc::json_escape(type) << "\",\"ts_ms\":" << ts_ms
      << ",\"target_id\":\"" << deckavox::ipc::json_escape(target_id) << "\",\"phrase\":\""
      << deckavox::ipc::json_escape(phrase) << "\"}";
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

// Shared handler for common Presenter/Stage WebSocket commands across CLI modes.
// Returns true if the command was handled.
bool handle_common_bridge_command(
    const deckavox::ipc::ClientCommandMessage& cmd, const deckavox::deck::Deck& deck,
    std::size_t& slide_idx, deckavox::state::PresentationStateMachine& fsm,
    const deckavox::nlp::SlidePreAnalyzer& analyzer, deckavox::ipc::LocalBridgeServer& bridge,
    const std::function<void(std::size_t)>& activate_slide,
    const std::function<void(std::string_view)>& on_focus_visited, bool auto_advance_enabled,
    bool armed_for_next, std::int64_t now_ms) {
  if (cmd.type == "set_freeze") {
    fsm.set_frozen(cmd.frozen);
    bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                            fsm.active_target_id(), 0.0F, now_ms,
                                            auto_advance_enabled, armed_for_next));
    return true;
  }
  if (cmd.type == "manual_focus") {
    const auto u = fsm.manual_focus(cmd.target_id, now_ms);
    if (on_focus_visited) {
      on_focus_visited(u.active_target_id);
    }
    bridge.broadcast_json(build_focus_json(u.active_target_id, 1.0F, 0, "manual", now_ms));
    return true;
  }
  if (cmd.type == "manual_reset") {
    (void)fsm.manual_reset(now_ms);
    bridge.broadcast_json(build_focus_json("", 1.0F, 0, "manual", now_ms));
    return true;
  }
  if (cmd.type == "load_slide") {
    for (std::size_t i = 0U; i < deck.slides.size(); ++i) {
      if (deck.slides[i].id == cmd.slide_id) {
        activate_slide(i);
        const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
        bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                       "manual_load_slide", rep, now_ms));
        break;
      }
    }
    return true;
  }
  if (cmd.type == "set_blackout") {
    bridge.broadcast_json(std::string("{\"v\":1,\"type\":\"stage_blackout\",\"enabled\":") +
                          (cmd.enabled ? "true" : "false") + "}");
    return true;
  }
  return false;
}

int run_preflight_on_deck(const deckavox::deck::Deck& deck) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);

  std::cout << "DECK        " << deck.title << " (" << deck.id << ")\n";
  std::cout << "SLIDES      " << deck.slides.size() << "\n";
  std::cout << "----------------------------------------------------------------------------\n";

  for (const deckavox::deck::Slide& slide : deck.slides) {
    const auto specs = slide.collect_target_specs();
    const auto report = analyzer.analyze(specs);

    std::cout << "SLIDE       " << slide.id << " — " << slide.title << "\n";
    std::cout << "READINESS   " << report.readiness_score << "%   (targets: " << specs.size()
              << ", hotwords: " << slide.hotwords.size() << ")\n";

    for (const deckavox::deck::SlideElement& el : slide.elements) {
      if (el.resolved_asset_path.has_value()) {
        std::cout << "ASSET OK    [" << deckavox::deck::to_string(el.type) << "] "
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

int run_simulation_on_deck(const deckavox::deck::Deck& deck) {
  const deckavox::deck::Slide& slide = deck.slides.front();
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);

  const auto specs = slide.collect_target_specs();
  matcher.index_slide(specs);

  deckavox::state::PresentationStateMachine fsm;
  fsm.load_slide_targets(slide.collect_ordered_target_ids());

  struct Step {
    std::int64_t ts_ms;
    std::string short_win;
    std::string med_win;
  };

  std::vector<Step> timeline;
  timeline.push_back({400, "good morning everyone", "good morning everyone welcome to this talk"});

  std::int64_t ts = 1200;
  for (const deckavox::nlp::SlideTargetSpec& t : specs) {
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

  const std::string token = deckavox::security::generate_session_token_hex();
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

int run_interactive_on_deck(deckavox::deck::Deck deck,
                            std::filesystem::path deck_file_path, std::uint16_t port) {
  std::size_t slide_idx = 0U;
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  deckavox::state::PresentationStateMachine fsm;
  deckavox::asr::IncrementalTranscriptBuffer transcript_buf(8U, 20U);

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    transcript_buf.clear();
  };
  activate_slide(0U);

  std::string raw_deck_json = read_raw_file_text(deck_file_path);
  deckavox::ipc::LocalBridgeServer bridge({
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
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(), report,
                             "INTERACTIVE CLI", virtual_clock_ms, live_sync);
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  bridge.set_on_client_authenticated([&](int client_id) { send_full_sync(client_id, false); });
  bridge.set_on_http_post([&](const deckavox::ipc::HttpPostRequest& req) {
    deckavox::ipc::StudioApiContext api_ctx{
        .deck = deck,
        .raw_deck_json = raw_deck_json,
        .deck_file_path = deck_file_path,
        .slide_idx = slide_idx,
        .activate_slide = activate_slide,
        .send_full_sync = send_full_sync,
    };
    return deckavox::ipc::handle_studio_api_post(req, api_ctx);
  });
  bridge.set_on_command([&](const deckavox::ipc::ClientCommandMessage& cmd) {
    (void)handle_common_bridge_command(cmd, deck, slide_idx, fsm, analyzer, bridge, activate_slide,
                                       {}, /*auto_advance_enabled=*/true, /*armed_for_next=*/false,
                                       virtual_clock_ms);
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
    std::cout << "deckavox> " << std::flush;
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

    transcript_buf.ingest(deckavox::asr::StreamingToken{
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
          (decision.source == deckavox::nlp::MatchSource::kLexical) ? "lexical" : "semantic";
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
int run_live_microphone_on_deck(deckavox::deck::Deck deck,
                                std::filesystem::path deck_file_path,
                                const std::string& locale_id, std::uint16_t port,
                                const std::string& asr_choice,
                                const std::filesystem::path& whisper_model_override,
                                const std::string& initial_slide_id = "") {
  std::size_t slide_idx = 0U;
  if (!initial_slide_id.empty()) {
    for (std::size_t si = 0U; si < deck.slides.size(); ++si) {
      if (deck.slides[si].id == initial_slide_id) {
        slide_idx = si;
        break;
      }
    }
  }
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  deckavox::state::PresentationStateMachine fsm;
  deckavox::asr::IncrementalTranscriptBuffer transcript_buf(8U, 20U);

  // Load persistent VoiceProfile BEFORE initializing Whisper so we boot directly into the
  // user's preferred language model without ever loading two Whisper models into RAM.
  const std::filesystem::path voice_profile_path =
      deckavox::nlp::VoiceProfile::default_profile_path();
  deckavox::nlp::VoiceProfile voice_profile;
  (void)voice_profile.load(voice_profile_path);

  std::string requested_lang =
      locale_id.empty() ? voice_profile.preferred_language() : normalize_ui_language(locale_id);
  if (requested_lang == "it" && whisper_model_override.empty() && !is_italian_model_installed()) {
    if (!locale_id.empty()) {
      std::cerr << "WHISPER WARNING: ggml-small-q5_1.bin not found; falling back to English "
                   "(ggml-base.bin). Run scripts/setup_whisper_m2.sh --with-it or download in-app.\n";
    }
    requested_lang = "en";
  }

  const std::filesystem::path whisper_model =
      resolve_whisper_model_path(whisper_model_override, requested_lang);
  const bool want_whisper =
      (asr_choice == "whisper") ||
      (asr_choice == "auto" && deckavox::asr::WhisperStreamingAsr::is_backend_compiled() &&
       std::filesystem::exists(whisper_model));

  std::unique_ptr<deckavox::asr::AppleSpeechAsr> apple_asr;
  std::unique_ptr<deckavox::asr::WhisperStreamingAsr> whisper_asr;
  deckavox::asr::IStreamingAsr* asr = nullptr;
  std::string asr_banner;
  std::string asr_short_label;
  std::string asr_backend = "none";
  std::string asr_error;
  std::string active_model_name;

  if (want_whisper) {
    std::cout << "Loading Whisper GGML model onto Apple Silicon Metal GPU ("
              << whisper_model.filename().string() << ", lang=" << requested_lang << ")..."
              << std::flush;
    whisper_asr = std::make_unique<deckavox::asr::WhisperStreamingAsr>(whisper_model, requested_lang,
                                                                       /*use_gpu=*/true);
    const std::string w_err = whisper_asr->start();
    if (!w_err.empty()) {
      std::cout << "\n";
      std::cerr << "WHISPER WARNING: " << w_err
                << " (continuing without crashing; keyboard & clicker stay active)\n";
      asr_error = w_err;
      whisper_asr.reset();
    } else {
      std::cout << " ready.\n";
      asr = whisper_asr.get();
      asr_backend = "whisper";
      active_model_name = whisper_model.filename().string();
      asr_banner = "WHISPER METAL GPU | " + whisper_asr->language() + " | " + active_model_name;
      asr_short_label = "WHISPER METAL";
    }
  }

  if (asr == nullptr && (asr_choice == "apple" || asr_choice == "auto")) {
    const std::string apple_loc = (requested_lang == "it") ? "it-IT" : "en-US";
    apple_asr =
        std::make_unique<deckavox::asr::AppleSpeechAsr>(apple_loc, /*require_on_device=*/true);
    const std::string a_err = apple_asr->start();
    if (!a_err.empty()) {
      std::cerr << "ASR WARNING: " << a_err
                << " (opening Studio & Presenter in manual keyboard/clicker mode)\n";
      if (asr_error.empty()) {
        asr_error = a_err;
      }
      apple_asr.reset();
    } else {
      asr = apple_asr.get();
      asr_backend = "apple";
      asr_error.clear();
      asr_banner = "APPLE NEURAL ENGINE | " + apple_asr->locale_id();
      asr_short_label = "APPLE NEURAL";
    }
  }

  if (asr == nullptr) {
    asr_banner = "MANUAL MODE (VOICE OFF — KEYBOARD & CLICKER ACTIVE)";
    asr_short_label = "VOICE OFF";
  }

  auto stop_asr = [&]() {
    if (whisper_asr) {
      whisper_asr->stop();
    }
    if (apple_asr) {
      apple_asr->stop();
    }
  };

  deckavox::audio::SpeakerVerifier speaker_verifier;
  if (voice_profile.has_voiceprint()) {
    speaker_verifier.set_enrolled_voiceprint(voice_profile.voiceprint());
    speaker_verifier.set_lock_enabled(voice_profile.speaker_lock_enabled());
  }
  speaker_verifier.set_similarity_threshold(voice_profile.speaker_threshold());
  float enroll_progress = 0.0F;
  float last_speaker_sim = 1.0F;
  std::int64_t last_enroll_bcast_ms = 0;

  // Voice calibration state: phrases learned from the speaker's real accent survive slide changes
  // AND persist across all decks via VoiceProfile!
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

  deckavox::state::SlideNavigator navigator;
  navigator.index_deck(build_slide_nav_summaries(deck));

  auto apply_profile_pronunciations_to_slide = [&]() {
    const auto& s = deck.slides[slide_idx];
    for (const auto& spec : s.collect_target_specs()) {
      for (const std::string& trig : spec.triggers) {
        for (const std::string& alias : voice_profile.aliases_for(trig)) {
          matcher.record_rehearsal_positive(spec.id, alias);
        }
      }
      if (!spec.label.empty()) {
        for (const std::string& alias : voice_profile.aliases_for(spec.label)) {
          matcher.record_rehearsal_positive(spec.id, alias);
        }
      }
    }
  };

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    apply_profile_pronunciations_to_slide();
    for (const auto& [tid, phrases] : learned_phrases) {
      for (const std::string& p : phrases) {
        matcher.record_rehearsal_positive(tid, p);
      }
    }
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    navigator.on_slide_entered(slide_idx, current_ms());
    if (asr != nullptr) {
      asr->set_slide_hotwords(build_slide_contextual_hotwords(s));
    }
    speaker_verifier.reset_live_window();
    transcript_buf.clear();
    calib_target_id.clear();
    calib_latest_partial.clear();
  };
  activate_slide(slide_idx);

  std::string raw_deck_json = read_raw_file_text(deck_file_path);
  deckavox::ipc::LocalBridgeServer bridge({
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
    // Persist canonical trigger -> spoken pronunciation in the user's cross-deck VoiceProfile!
    if (const auto* dt = deck.slides[slide_idx].find_target(calib_target_id); dt != nullptr) {
      if (!dt->spec.triggers.empty()) {
        voice_profile.add_pronunciation(dt->spec.triggers.front(), phrase);
      } else if (!dt->spec.label.empty()) {
        voice_profile.add_pronunciation(dt->spec.label, phrase);
      }
      (void)voice_profile.save(voice_profile_path);
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    }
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

  deckavox::audio::CoreAudioCapture mic(16000U * 5U, 640U);
  std::string mic_error = mic.start();
  bool mic_available = mic_error.empty();
  if (!mic_available) {
    // Graceful fallback: keep Deckavox Studio & Presenter fully usable even if Microphone
    // permission was denied or no audio input hardware is connected!
    std::cerr << "MICROPHONE WARNING: " << mic_error
              << " (continuing in keyboard/manual mode)\n"
              << std::flush;
  }

  std::signal(SIGINT, handle_sigint);
  g_keep_running.store(true, std::memory_order_release);

  auto send_full_sync = [&](int client_id, bool live_sync = false) {
    const auto& s = deck.slides[slide_idx];
    const auto report = analyzer.analyze(s.collect_target_specs());
    const std::string msg =
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(), report,
                             asr_short_label, current_ms(), live_sync);
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  deckavox::audio::EnergyVadGate vad(
      deckavox::audio::VadConfig{.rms_threshold = 0.003F, .hangover_chunks = 6});
  bool noise_calib_active = false;
  std::int64_t noise_calib_end_ms = 0;
  double noise_rms_sum = 0.0;
  std::size_t noise_rms_samples = 0U;
  float noise_rms_peak = 0.0F;

  std::string active_language =
      whisper_asr ? normalize_ui_language(whisper_asr->language())
                  : (apple_asr ? normalize_ui_language(apple_asr->locale_id()) : std::string("off"));
  std::string language_error;
  bool is_switching_model = false;

  auto build_audio_devices_payload = [&](bool as_ws_event) -> std::string {
    const auto devs = deckavox::audio::CoreAudioCapture::list_input_devices();
    const float gate_rms =
        whisper_asr ? whisper_asr->voice_rms_threshold() : vad.rms_threshold();
    const bool lang_switch_ok = (whisper_asr != nullptr || apple_asr != nullptr);
    const bool it_installed = is_italian_model_installed();
    std::ostringstream oss;
    oss << "{\"v\":1,\"ok\":true";
    if (as_ws_event) {
      oss << ",\"type\":\"audio_devices\"";
    }
    oss << ",\"mic_available\":" << (mic_available ? "true" : "false") << ",\"mic_error\":\""
        << deckavox::ipc::json_escape(mic_error)
        << "\",\"asr_available\":" << (asr != nullptr ? "true" : "false") << ",\"asr_backend\":\""
        << deckavox::ipc::json_escape(asr_backend) << "\",\"asr_label\":\""
        << deckavox::ipc::json_escape(asr_short_label) << "\",\"asr_error\":\""
        << deckavox::ipc::json_escape(asr_error) << "\",\"active_model\":\""
        << deckavox::ipc::json_escape(active_model_name)
        << "\",\"italian_model_installed\":" << (it_installed ? "true" : "false")
        << ",\"is_switching_model\":" << (is_switching_model ? "true" : "false")
        << ",\"language_switch_supported\":" << (lang_switch_ok ? "true" : "false")
        << ",\"language_error\":\"" << deckavox::ipc::json_escape(language_error)
        << "\",\"active_language\":\"" << deckavox::ipc::json_escape(active_language)
        << "\",\"active_uid\":\"" << deckavox::ipc::json_escape(mic.active_device_uid())
        << "\",\"active_name\":\""
        << deckavox::ipc::json_escape(mic_available ? mic.device_name() : std::string("Mic Off"))
        << "\",\"noise_threshold\":" << std::fixed << std::setprecision(4) << gate_rms
        << ",\"devices\":[";
    for (std::size_t i = 0U; i < devs.size(); ++i) {
      if (i > 0U) {
        oss << ",";
      }
      oss << "{\"uid\":\"" << deckavox::ipc::json_escape(devs[i].uid) << "\",\"name\":\""
          << deckavox::ipc::json_escape(devs[i].name)
          << "\",\"is_default\":" << (devs[i].is_default ? "true" : "false") << "}";
    }
    oss << "]}";
    return oss.str();
  };

  bridge.set_on_client_authenticated([&](int client_id) {
    send_full_sync(client_id, false);
    bridge.send_to_client(client_id, build_audio_devices_payload(true));
    bridge.send_to_client(
        client_id, voice_profile.to_json(true, speaker_verifier.is_enrolling(), enroll_progress,
                                         last_speaker_sim));
    std::cout << "\r                                                                              \r"
              << "[UI CONNECTED] Browser surface authenticated (active tabs: "
              << bridge.authenticated_client_count() << ")\n"
              << std::flush;
  });

  bridge.set_on_http_post([&](const deckavox::ipc::HttpPostRequest& req) {
    if (req.path == "/api/audio-devices") {
      return deckavox::ipc::HttpPostResponse{.status = "200 OK",
                                             .body = build_audio_devices_payload(false)};
    }
    if (req.path == "/api/voice-profile") {
      return deckavox::ipc::HttpPostResponse{
          .status = "200 OK",
          .body = voice_profile.to_json(false, speaker_verifier.is_enrolling(), enroll_progress,
                                        last_speaker_sim)};
    }
    deckavox::ipc::StudioApiContext api_ctx{
        .deck = deck,
        .raw_deck_json = raw_deck_json,
        .deck_file_path = deck_file_path,
        .slide_idx = slide_idx,
        .activate_slide = activate_slide,
        .send_full_sync = send_full_sync,
        .on_deck_changed = [&]() { navigator.index_deck(build_slide_nav_summaries(deck)); },
    };
    const auto resp = deckavox::ipc::handle_studio_api_post(req, api_ctx);
    std::cout << "\r                                                                              \r"
              << "[STUDIO API] POST " << req.path << " -> " << resp.status << "\n"
              << std::flush;
    return resp;
  });

  bridge.set_on_command([&](const deckavox::ipc::ClientCommandMessage& cmd) {
    const std::int64_t now_ms = current_ms();
    if (handle_common_bridge_command(
            cmd, deck, slide_idx, fsm, analyzer, bridge, activate_slide,
            [&](std::string_view tid) { navigator.on_target_visited(tid); },
            navigator.auto_advance_enabled(), navigator.is_armed_for_next(now_ms), now_ms)) {
      if (cmd.type == "set_freeze" && cmd.frozen) {
        if (asr != nullptr) {
          asr->reset();
        }
        transcript_buf.clear();
      }
      return;
    }
    if (cmd.type == "set_auto_advance") {
      navigator.set_auto_advance_enabled(cmd.enabled);
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, now_ms,
                                              navigator.auto_advance_enabled(),
                                              navigator.is_armed_for_next(now_ms)));
    } else if (cmd.type == "set_language") {
      language_error.clear();
      const std::string target_lang = normalize_ui_language(cmd.language);
      if (whisper_asr) {
        if (target_lang == "it" && whisper_model_override.empty() &&
            !is_italian_model_installed()) {
          language_error =
              "Italian model (ggml-small-q5_1.bin) is not installed yet. Download it first.";
        } else {
          const std::filesystem::path target_model =
              resolve_whisper_model_path(whisper_model_override, target_lang);
          is_switching_model = true;
          bridge.broadcast_json(build_audio_devices_payload(true));
          bridge.poll_once(0);

          const std::string swap_err = whisper_asr->reload_model(target_model, target_lang);
          is_switching_model = false;
          active_language = normalize_ui_language(whisper_asr->language());
          active_model_name = whisper_asr->model_path().filename().string();
          if (!swap_err.empty()) {
            language_error = swap_err;
          } else {
            whisper_asr->set_slide_hotwords(build_slide_contextual_hotwords(deck.slides[slide_idx]));
            transcript_buf.clear();
            voice_profile.set_preferred_language(active_language);
            (void)voice_profile.save(voice_profile_path);
          }
        }
      } else if (apple_asr) {
        language_error = apple_asr->set_language(target_lang == "it" ? "it-IT" : "en-US");
        active_language = normalize_ui_language(apple_asr->locale_id());
        transcript_buf.clear();
        if (language_error.empty()) {
          voice_profile.set_preferred_language(active_language);
          (void)voice_profile.save(voice_profile_path);
        }
      } else {
        language_error = "Speech engine is offline (manual keyboard mode).";
      }
      bridge.broadcast_json(build_audio_devices_payload(true));
      std::cout << "\r                                                                              \r"
                << "[ASR LANGUAGE] Active: " << active_language
                << (active_model_name.empty() ? "" : (" (" + active_model_name + ")"))
                << (language_error.empty() ? "" : (" (warn: " + language_error + ")")) << "\n"
                << std::flush;
    } else if (cmd.type == "select_audio_device") {
      const std::string dev_err = mic.set_input_device_uid(cmd.device_uid);
      if (!mic_available && dev_err.empty()) {
        mic_error = mic.start();
        mic_available = mic_error.empty();
      } else if (dev_err.empty()) {
        mic_error.clear();
        mic_available = mic.is_running();
      }
      if (asr != nullptr) {
        asr->reset();
      }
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
    } else if (cmd.type == "enroll_speaker_start") {
      speaker_verifier.begin_enrollment();
      enroll_progress = 0.0F;
      last_enroll_bcast_ms = now_ms;
      bridge.broadcast_json(voice_profile.to_json(true, true, 0.0F, last_speaker_sim));
    } else if (cmd.type == "enroll_speaker_cancel") {
      speaker_verifier.cancel_enrollment();
      enroll_progress = 0.0F;
      bridge.broadcast_json(voice_profile.to_json(true, false, 0.0F, last_speaker_sim));
    } else if (cmd.type == "set_speaker_lock") {
      const bool enable = cmd.enabled && speaker_verifier.has_enrolled_voiceprint();
      speaker_verifier.set_lock_enabled(enable);
      speaker_verifier.reset_live_window();
      voice_profile.set_speaker_lock_enabled(enable);
      (void)voice_profile.save(voice_profile_path);
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    } else if (cmd.type == "set_speaker_threshold") {
      speaker_verifier.set_similarity_threshold(cmd.threshold);
      voice_profile.set_speaker_threshold(speaker_verifier.similarity_threshold());
      (void)voice_profile.save(voice_profile_path);
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    } else if (cmd.type == "clear_speaker_voiceprint") {
      speaker_verifier.clear_enrolled_voiceprint();
      voice_profile.clear_voiceprint();
      (void)voice_profile.save(voice_profile_path);
      bridge.broadcast_json(voice_profile.to_json(true, false, 0.0F, 1.0F));
    } else if (cmd.type == "remove_pronunciation") {
      if (voice_profile.remove_pronunciation(cmd.canonical, cmd.alias)) {
        (void)voice_profile.save(voice_profile_path);
        activate_slide(slide_idx);
      }
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    } else if (cmd.type == "clear_pronunciations") {
      voice_profile.clear_pronunciations();
      (void)voice_profile.save(voice_profile_path);
      activate_slide(slide_idx);
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    } else if (cmd.type == "complete_onboarding") {
      voice_profile.set_onboarding_completed(true);
      (void)voice_profile.save(voice_profile_path);
      bridge.broadcast_json(voice_profile.to_json(true, speaker_verifier.is_enrolling(),
                                                  enroll_progress, last_speaker_sim));
    }
  });

  const auto& slide0 = deck.slides[slide_idx];
  const auto ordered_ids = slide0.collect_ordered_target_ids();
  std::cout << "============================================================================\n";
  std::cout << "DECKAVOX LIVE ENGINE   [● " << asr_banner << "]\n";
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
  std::int64_t last_mic_watchdog_ms = 0;
  std::int64_t last_voice_active_ms = 0;
  std::string latest_short_win;
  std::string latest_match_label = "background";
  float latest_match_conf = 0.0F;

  while (g_keep_running.load(std::memory_order_relaxed)) {
    const std::int64_t now_ms = current_ms();
    bridge.poll_once(0);

    if ((now_ms - last_mic_watchdog_ms) >= 500) {
      last_mic_watchdog_ms = now_ms;
      if (mic.check_and_recover_if_stalled(now_ms)) {
        mic_available = mic.is_running();
        if (mic_available) {
          mic_error.clear();
        }
        if (asr != nullptr) {
          asr->reset();
        }
        transcript_buf.clear();
        bridge.broadcast_json(build_audio_devices_payload(true));
        std::cout << "\r                                                                              \r"
                  << "[AUDIO RECOVERY] Reconnected input stream: " << mic.device_name() << "\n"
                  << std::flush;
      }
    }

    bool did_work = false;
    while (true) {
      const std::size_t n = mic.read_samples(pcm_chunk);
      if (n == 0U) {
        break;
      }
      did_work = true;
      const std::span<const float> slice(pcm_chunk.data(), n);
      if (vad.process_chunk(slice)) {
        last_voice_active_ms = now_ms;
      }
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
          if (asr != nullptr) {
            asr->reset();
          }
          std::ostringstream cal_oss;
          cal_oss << "{\"v\":1,\"type\":\"noise_calibrated\",\"threshold\":" << std::fixed
                  << std::setprecision(4) << calibrated << ",\"ambient_rms\":" << avg_rms << "}";
          bridge.broadcast_json(cal_oss.str());
          bridge.broadcast_json(build_audio_devices_payload(true));
        }
      } else if (speaker_verifier.is_enrolling()) {
        enroll_progress = speaker_verifier.feed_enrollment_audio(slice);
        if (enroll_progress >= 1.0F) {
          if (speaker_verifier.finalize_enrollment()) {
            voice_profile.set_voiceprint(speaker_verifier.enrolled_voiceprint());
            voice_profile.set_speaker_lock_enabled(true);
            speaker_verifier.set_lock_enabled(true);
            (void)voice_profile.save(voice_profile_path);
          }
          enroll_progress = 1.0F;
          bridge.broadcast_json(voice_profile.to_json(true, false, 1.0F, 1.0F));
        } else if ((now_ms - last_enroll_bcast_ms) >= 160) {
          last_enroll_bcast_ms = now_ms;
          bridge.broadcast_json(voice_profile.to_json(true, true, enroll_progress, last_speaker_sim));
        }
      } else if (!fsm.is_frozen() || !calib_target_id.empty()) {
        if (speaker_verifier.lock_enabled()) {
          speaker_verifier.push_live_audio(slice);
        }
        if (asr != nullptr) {
          asr->push_audio(slice, now_ms);
        }
      }
    }

    const auto tokens =
        (asr != nullptr) ? asr->poll_tokens() : std::vector<deckavox::asr::StreamingToken>{};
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

      // Acoustic Speaker Lock gate: when enrolled & enabled, reject external voices (audience / Q&A).
      if (speaker_verifier.lock_enabled()) {
        const auto ver = speaker_verifier.verify_recent_speech();
        if (ver.evaluated) {
          last_speaker_sim = ver.similarity;
          if (!ver.is_enrolled_speaker) {
            if (tok.is_stable) {
              speaker_verifier.reset_live_window();
            }
            bridge.broadcast_json(build_transcript_json(
                "[Speaker Lock: ignored external voice]", "", 0.0F, 0, tok.is_stable, now_ms));
            continue;
          }
        }
        if (tok.is_stable) {
          speaker_verifier.reset_live_window();
        }
      }

      const auto m0 = std::chrono::steady_clock::now();
      // Match the current utterance first so stale words from a previously triggered cue never
      // tie against the new trigger; fall back to the rolling buffer for cross-utterance paraphrases
      // unless the current utterance explicitly negated/deferred a cue.
      auto decision = matcher.evaluate(tail_words(tok.text, 8U), tok.text);
      if (decision.target_id.empty() && !decision.negated) {
        decision = matcher.evaluate(short_win, med_win);
      }
      // N-best rescue: if the top-1 transcript is rejected (and not negated), try alternative hypotheses.
      if (decision.target_id.empty() && !decision.negated) {
        for (const std::string& alt : tok.alternatives) {
          auto alt_dec = matcher.evaluate(tail_words(alt, 8U), "");
          if (!alt_dec.target_id.empty() && alt_dec.confidence * 0.95F > decision.confidence) {
            alt_dec.confidence *= 0.95F;
            decision = alt_dec;
          }
        }
      }
      const auto update = fsm.on_voice_match(decision, now_ms, tok.is_stable);
      const auto m1 = std::chrono::steady_clock::now();
      const auto match_us =
          std::chrono::duration_cast<std::chrono::microseconds>(m1 - m0).count();
      const std::int64_t e2e_ms =
          (last_voice_active_ms > 0 && now_ms >= last_voice_active_ms)
              ? (now_ms - last_voice_active_ms)
              : -1;

      latest_match_label = decision.target_id.empty()
                               ? (decision.negated ? "ignored(negated)" : "background")
                               : decision.target_id;
      latest_match_conf = decision.confidence;

      bridge.broadcast_json(build_transcript_json(short_win, decision.target_id,
                                                  decision.confidence, match_us, tok.is_stable,
                                                  now_ms, decision.margin_over_runner_up, e2e_ms,
                                                  decision.negated));

      if (update.changed) {
        transcript_buf.clear();
        navigator.on_target_visited(update.active_target_id);
        const std::string_view src =
            (decision.source == deckavox::nlp::MatchSource::kLexical) ? "lexical" : "semantic";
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
        if (nav_dec.kind != deckavox::state::NavigationKind::kNone &&
            nav_dec.target_slide_index < deck.slides.size() &&
            nav_dec.target_slide_index != slide_idx) {
          activate_slide(nav_dec.target_slide_index);
          if (asr != nullptr) {
            asr->reset();
          }
          const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
          bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                         nav_dec.reason, rep, now_ms));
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
      if (pending_nav.kind != deckavox::state::NavigationKind::kNone &&
          pending_nav.target_slide_index < deck.slides.size() &&
          pending_nav.target_slide_index != slide_idx) {
        activate_slide(pending_nav.target_slide_index);
        if (asr != nullptr) {
          asr->reset();
        }
        const auto rep = analyzer.analyze(deck.slides[slide_idx].collect_target_specs());
        bridge.broadcast_json(build_slide_changed_json(deck.slides[slide_idx].id, slide_idx,
                                                       pending_nav.reason, rep, now_ms));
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

    if ((now_ms - last_meter_print_ms) >= 200) {
      last_meter_print_ms = now_ms;
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), vad.last_rms(), now_ms,
                                              navigator.auto_advance_enabled(),
                                              navigator.is_armed_for_next(now_ms)));
      if (isatty(STDOUT_FILENO) != 0) {
        const std::string scr = fsm.active_target_id().empty() ? "overview" : fsm.active_target_id();
        std::cout << "\r  mic " << render_vu_bar(vad.last_rms()) << " | tabs="
                  << bridge.authenticated_client_count() << " | screen=" << scr
                  << " | match=" << latest_match_label << "(" << std::fixed << std::setprecision(2)
                  << latest_match_conf << ") | voice: \"" << latest_short_win << "\"     "
                  << std::flush;
      }
    }

    bridge.poll_once(0);

    if (!did_work) {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.004, false);
    }
  }

  mic.stop();
  stop_asr();
  bridge.stop();
  std::cout << "\nStopped cleanly. Dropped audio samples: " << mic.dropped_samples() << "\n";
  return 0;
}

int run_e2e_latency_benchmark(const deckavox::deck::Deck& deck,
                              const std::vector<std::filesystem::path>& wav_paths,
                              const std::string& locale_id,
                              const std::filesystem::path& whisper_model_override) {
  if (wav_paths.empty()) {
    std::cerr << "BENCH ERROR: pass one or more 16 kHz mono WAV utterance files.\n";
    return 2;
  }
  const std::filesystem::path model_path =
      resolve_whisper_model_path(whisper_model_override, locale_id);
  deckavox::asr::WhisperStreamingAsr whisper(model_path, locale_id, /*use_gpu=*/true);
  const std::string err = whisper.start();
  if (!err.empty()) {
    std::cerr << "BENCH WHISPER ERROR: " << err << "\n";
    return 3;
  }

  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  const auto& slide0 = deck.slides[0];
  matcher.index_slide(slide0.collect_target_specs());
  whisper.set_slide_hotwords(build_slide_contextual_hotwords(slide0));

  std::vector<double> e2e_emit_ms;
  std::vector<double> match_us_samples;
  constexpr std::size_t kChunk = 640U; // 40 ms @ 16 kHz
  const std::vector<float> silence_chunk(kChunk, 0.0F);

  // Warmup Metal pipeline once so cold shader compilation does not skew steady-state talk latency.
  {
    const auto warm = deckavox::audio::load_wav_mono_16khz(wav_paths.front());
    if (warm.ok()) {
      for (std::size_t off = 0U; off < warm.samples_16khz.size(); off += kChunk) {
        const std::size_t n = std::min(kChunk, warm.samples_16khz.size() - off);
        whisper.push_audio(std::span<const float>(warm.samples_16khz.data() + off, n), 0);
      }
      for (int s = 0; s < 20; ++s) {
        whisper.push_audio(silence_chunk, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        (void)whisper.poll_tokens();
      }
      whisper.reset();
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
  }

  std::cout << "=== Deckavox End-to-End Voice Latency Benchmark (Whisper Metal GPU: "
            << model_path.filename().string() << ") ===\n";

  for (const auto& wp : wav_paths) {
    const auto loaded = deckavox::audio::load_wav_mono_16khz(wp);
    if (!loaded.ok()) {
      std::cerr << "  [SKIP] " << wp.filename().string() << ": " << loaded.error_message << "\n";
      continue;
    }

    // Locate exact end-of-spoken-phrase sample (last sample exceeding speech envelope |x| > 0.015).
    std::size_t speech_end_sample = loaded.samples_16khz.size();
    for (std::size_t i = loaded.samples_16khz.size(); i > 0U; --i) {
      if (std::fabs(loaded.samples_16khz[i - 1U]) > 0.015F) {
        speech_end_sample = i;
        break;
      }
    }

    whisper.reset();
    deckavox::asr::IncrementalTranscriptBuffer tbuf(8U, 20U);
    deckavox::state::PresentationStateMachine fsm;
    fsm.load_slide_targets(slide0.collect_ordered_target_ids());

    const auto t_start = std::chrono::steady_clock::now();
    auto now_ms_fn = [&]() -> std::int64_t {
      return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - t_start)
          .count();
    };

    bool triggered = false;
    bool phrase_ended = false;
    std::chrono::steady_clock::time_point t_phrase_end{};
    std::string matched_tid;
    std::string heard_text;
    double emit_latency_ms = -1.0;

    auto poll_and_match = [&]() {
      const auto toks = whisper.poll_tokens();
      for (const auto& tok : toks) {
        tbuf.ingest(tok);
        const std::string sw = tbuf.short_window();
        const std::string mw = tbuf.medium_window();
        heard_text = sw;
        const auto m0 = std::chrono::steady_clock::now();
        const auto dec = matcher.evaluate(sw, mw);
        const auto upd = fsm.on_voice_match(dec, now_ms_fn());
        const auto m1 = std::chrono::steady_clock::now();
        const double mus =
            static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(m1 - m0)
                                    .count());
        match_us_samples.push_back(mus);
        if (upd.changed && !triggered) {
          triggered = true;
          matched_tid = upd.active_target_id;
          // Serialize IPC focus message as done on live WebSocket path
          (void)build_focus_json(upd.active_target_id, upd.effective_confidence,
                                 static_cast<std::int64_t>(mus), "benchmark", now_ms_fn());
          if (phrase_ended) {
            emit_latency_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          t_phrase_end)
                    .count();
          } else {
            // Triggered while speaker was still finishing the phrase!
            emit_latency_ms = 0.0;
          }
          break;
        }
      }
    };

    for (std::size_t off = 0U; off < speech_end_sample && !triggered; off += kChunk) {
      const std::size_t n = std::min(kChunk, speech_end_sample - off);
      whisper.push_audio(std::span<const float>(loaded.samples_16khz.data() + off, n), now_ms_fn());
      if (off + n >= speech_end_sample && !phrase_ended) {
        phrase_ended = true;
        t_phrase_end = std::chrono::steady_clock::now();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      poll_and_match();
    }

    if (!phrase_ended) {
      phrase_ended = true;
      t_phrase_end = std::chrono::steady_clock::now();
    }

    // Stream silence frames for up to 2.0 s after phrase end until trigger fires
    for (int s = 0; s < 50 && !triggered; ++s) {
      whisper.push_audio(silence_chunk, now_ms_fn());
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      poll_and_match();
    }

    if (triggered) {
      // Add 16.7 ms (60 Hz) / 8.3 ms (120 Hz) worst-case Stage compositor frame budget
      const double stage_frame_ms = emit_latency_ms + 16.7;
      e2e_emit_ms.push_back(stage_frame_ms);
      std::cout << "  [HIT ] " << std::setw(26) << std::left << wp.filename().string()
                << " -> " << std::setw(24) << matched_tid << " | e2e_to_stage_frame="
                << std::fixed << std::setprecision(1) << stage_frame_ms
                << " ms (asr+match+ipc=" << emit_latency_ms << " ms) | \"" << heard_text << "\"\n";
    } else {
      std::cout << "  [MISS] " << wp.filename().string() << " | heard=\"" << heard_text << "\"\n";
    }
  }

  whisper.stop();

  if (e2e_emit_ms.empty()) {
    std::cout << "No trials matched.\n";
    return 1;
  }
  std::sort(e2e_emit_ms.begin(), e2e_emit_ms.end());
  auto percentile = [](const std::vector<double>& sorted, double p) -> double {
    const double idx = p * static_cast<double>(sorted.size() - 1U);
    const auto lo = static_cast<std::size_t>(std::floor(idx));
    const auto hi = static_cast<std::size_t>(std::ceil(idx));
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
  };
  const double p50 = percentile(e2e_emit_ms, 0.50);
  const double p95 = percentile(e2e_emit_ms, 0.95);
  std::sort(match_us_samples.begin(), match_us_samples.end());
  const double match_p50_us =
      match_us_samples.empty() ? 0.0 : percentile(match_us_samples, 0.50);

  std::cout << "\n--- SUMMARY (" << e2e_emit_ms.size() << "/" << wav_paths.size()
            << " matched) ---\n";
  std::cout << "  Phrase-end -> Stage first frame (60Hz) p50 (median): " << std::fixed
            << std::setprecision(1) << p50 << " ms\n";
  std::cout << "  Phrase-end -> Stage first frame (60Hz) p95         : " << p95 << " ms\n";
  std::cout << "  Matcher + FSM only p50                             : " << match_p50_us
            << " us\n";
  return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
  std::string_view mode = "--simulate";
  std::filesystem::path deck_path = "examples/gpu_bottleneck.deck.json";
  std::vector<std::filesystem::path> bench_wavs;
  std::string locale_override;
  std::string asr_choice = "auto"; // "auto" (prefers Whisper Metal if model present), "whisper", "apple"
  std::string initial_slide_id;
  std::filesystem::path whisper_model_override;
  std::uint16_t port = 9070U;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--preflight" || arg == "--simulate" || arg == "--interactive" || arg == "--live" ||
        arg == "--bench-e2e") {
      mode = arg;
    } else if (arg == "--lang" && (i + 1) < argc) {
      locale_override = argv[++i];
    } else if (arg == "--asr" && (i + 1) < argc) {
      asr_choice = argv[++i];
    } else if (arg == "--initial-slide" && (i + 1) < argc) {
      initial_slide_id = argv[++i];
    } else if (arg == "--model" && (i + 1) < argc) {
      whisper_model_override = argv[++i];
    } else if (arg == "--port" && (i + 1) < argc) {
      try {
        const int p = std::stoi(argv[++i]);
        if (p >= 0 && p <= 65535) {
          port = static_cast<std::uint16_t>(p);
        }
      } catch (...) {
        std::cerr << "WARNING: invalid --port argument; using default " << port << "\n";
      }
    } else if (!arg.empty() && arg[0] != '-') {
      if (mode == "--bench-e2e" && arg.size() > 4U && arg.substr(arg.size() - 4U) == ".wav") {
        bench_wavs.emplace_back(arg);
      } else {
        deck_path = arg;
      }
    }
  }

  const auto opened = deckavox::deck::open_dvox_or_json_deck(deck_path, deck_path.parent_path());
  if (!opened.ok) {
    std::cerr << "DECK LOAD ERROR: " << opened.error << "\n";
    return 2;
  }
  const auto loaded = deckavox::deck::load_deck_from_string(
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
    return run_live_microphone_on_deck(*loaded.deck, deck_path, locale_override, port, asr_choice,
                                       whisper_model_override, initial_slide_id);
  }
  if (mode == "--bench-e2e") {
    const std::string loc =
        locale_override.empty() ? std::string("en") : normalize_ui_language(locale_override);
    return run_e2e_latency_benchmark(*loaded.deck, bench_wavs, loc, whisper_model_override);
  }
#endif

  std::cerr << "Usage: deckavox_cli [--preflight | --simulate | --interactive | --live] "
               "[path/to/deck.json] [--asr auto|whisper|apple] [--model models/ggml-base.bin] "
               "[--lang en|it|auto|en-US|it-IT] [--port 9070]\n";
  return 1;
}
