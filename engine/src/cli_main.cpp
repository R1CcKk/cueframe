#include "cueframe/asr/apple_speech_asr.hpp"
#include "cueframe/asr/transcript_buffer.hpp"
#include "cueframe/audio/audio_capture.hpp"
#include "cueframe/audio/vad_gate.hpp"
#include "cueframe/audio/wav_reader.hpp"
#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/ipc/local_bridge_server.hpp"
#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "cueframe/security/security.hpp"
#include "cueframe/state/state_machine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

#ifndef CUEFRAME_DEFAULT_UI_DIR
#define CUEFRAME_DEFAULT_UI_DIR "ui"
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
  std::ifstream in(p, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return "{}";
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

std::filesystem::path resolve_ui_directory() {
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
  } else if (!dt->transition.series.empty()) {
    oss << " series=" << dt->transition.series;
  } else if (dt->transition.region.has_value()) {
    const auto& r = *dt->transition.region;
    oss << " pdf_rect(" << r.x << "," << r.y << "," << r.w << "," << r.h << ")";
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

// Builds JSON messages adhering strictly to Cueframe IPC v1.
std::string build_deck_sync_json(std::string_view raw_deck_json, std::string_view active_slide_id,
                                 std::string_view active_target_id, bool frozen,
                                 int readiness_score, std::size_t diag_count,
                                 std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"deck_sync\",\"ts_ms\":" << ts_ms << ",\"slide_id\":\""
      << cueframe::ipc::json_escape(active_slide_id) << "\",\"target_id\":\""
      << cueframe::ipc::json_escape(active_target_id)
      << "\",\"frozen\":" << (frozen ? "true" : "false")
      << ",\"readiness_score\":" << readiness_score << ",\"diagnostics_count\":" << diag_count
      << ",\"deck\":" << raw_deck_json << "}";
  return oss.str();
}

std::string build_status_json(bool frozen, std::string_view slide_id, std::string_view target_id,
                              float rms, std::int64_t ts_ms) {
  std::ostringstream oss;
  oss << "{\"v\":1,\"type\":\"engine_status\",\"ts_ms\":" << ts_ms
      << ",\"frozen\":" << (frozen ? "true" : "false") << ",\"slide_id\":\""
      << cueframe::ipc::json_escape(slide_id) << "\",\"target_id\":\""
      << cueframe::ipc::json_escape(target_id) << "\",\"rms\":" << std::fixed
      << std::setprecision(4) << rms << "}";
  return oss.str();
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

int run_interactive_on_deck(const cueframe::deck::Deck& deck,
                            const std::filesystem::path& deck_file_path, std::uint16_t port) {
  std::size_t slide_idx = 0U;
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  cueframe::state::PresentationStateMachine fsm;
  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(5U, 18U);

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    transcript_buf.clear();
  };
  activate_slide(0U);

  const std::string raw_deck_json = read_raw_file_text(deck_file_path);
  cueframe::ipc::LocalBridgeServer bridge({
      .bind_host = "127.0.0.1",
      .port = port,
      .ui_root_dir = resolve_ui_directory(),
      .deck_root_dir = deck.root_dir,
  });
  const std::string bridge_err = bridge.start();

  std::int64_t virtual_clock_ms = 1000;

  auto send_full_sync = [&](int client_id) {
    const auto& s = deck.slides[slide_idx];
    const auto report = analyzer.analyze(s.collect_target_specs());
    const std::string msg =
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(),
                             report.readiness_score, report.diagnostics.size(), virtual_clock_ms);
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  bridge.set_on_client_authenticated([&](int client_id) { send_full_sync(client_id); });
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
          send_full_sync(0);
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
  std::cout << "----------------------------------------------------------------------------\n";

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
int run_live_microphone_on_deck(const cueframe::deck::Deck& deck,
                                const std::filesystem::path& deck_file_path,
                                const std::string& locale_id, std::uint16_t port) {
  std::size_t slide_idx = 0U;
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  cueframe::state::PresentationStateMachine fsm;
  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(5U, 18U);

  cueframe::asr::AppleSpeechAsr asr(locale_id, /*require_on_device=*/true);
  const std::string asr_err = asr.start();
  if (!asr_err.empty()) {
    std::cerr << "ASR START ERROR: " << asr_err << "\n";
    return 3;
  }

  auto activate_slide = [&](std::size_t idx) {
    slide_idx = idx;
    const auto& s = deck.slides[slide_idx];
    matcher.index_slide(s.collect_target_specs());
    fsm.load_slide_targets(s.collect_ordered_target_ids());
    asr.set_slide_hotwords(build_slide_contextual_hotwords(s));
    transcript_buf.clear();
  };
  activate_slide(0U);

  const std::string raw_deck_json = read_raw_file_text(deck_file_path);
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

  cueframe::audio::CoreAudioCapture mic(16000U * 5U, 640U);
  const std::string mic_err = mic.start();
  if (!mic_err.empty()) {
    bridge.stop();
    asr.stop();
    std::cerr << "MICROPHONE START ERROR: " << mic_err << "\n";
    return 4;
  }

  std::signal(SIGINT, handle_sigint);
  g_keep_running.store(true, std::memory_order_release);

  const auto t_origin = std::chrono::steady_clock::now();
  auto current_ms = [&]() -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t_origin)
        .count();
  };

  auto send_full_sync = [&](int client_id) {
    const auto& s = deck.slides[slide_idx];
    const auto report = analyzer.analyze(s.collect_target_specs());
    const std::string msg =
        build_deck_sync_json(raw_deck_json, s.id, fsm.active_target_id(), fsm.is_frozen(),
                             report.readiness_score, report.diagnostics.size(), current_ms());
    if (client_id > 0) {
      bridge.send_to_client(client_id, msg);
    } else {
      bridge.broadcast_json(msg);
    }
  };

  bridge.set_on_client_authenticated([&](int client_id) {
    send_full_sync(client_id);
    std::cout << "\r                                                                              \r"
              << "[UI CONNECTED] Browser surface authenticated (active tabs: "
              << bridge.authenticated_client_count() << ")\n"
              << std::flush;
  });

  bridge.set_on_command([&](const cueframe::ipc::ClientCommandMessage& cmd) {
    const std::int64_t now_ms = current_ms();
    if (cmd.type == "set_freeze") {
      fsm.set_frozen(cmd.frozen);
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), 0.0F, now_ms));
    } else if (cmd.type == "manual_focus") {
      const auto u = fsm.manual_focus(cmd.target_id, now_ms);
      bridge.broadcast_json(build_focus_json(u.active_target_id, 1.0F, 0, "manual", now_ms));
    } else if (cmd.type == "manual_reset") {
      (void)fsm.manual_reset(now_ms);
      bridge.broadcast_json(build_focus_json("", 1.0F, 0, "manual", now_ms));
    } else if (cmd.type == "load_slide") {
      for (std::size_t i = 0U; i < deck.slides.size(); ++i) {
        if (deck.slides[i].id == cmd.slide_id) {
          activate_slide(i);
          send_full_sync(0);
          break;
        }
      }
    }
  });

  const auto& slide0 = deck.slides[slide_idx];
  const auto ordered_ids = slide0.collect_ordered_target_ids();
  std::cout << "============================================================================\n";
  std::cout << "CUEFRAME LIVE ENGINE   [● ON-DEVICE M2 NEURAL ENGINE | " << locale_id << "]\n";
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
  std::cout << "============================================================================\n";

  cueframe::audio::EnergyVadGate vad(
      cueframe::audio::VadConfig{.rms_threshold = 0.003F, .hangover_chunks = 6});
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
      asr.push_audio(slice, now_ms);
    }

    const auto tokens = asr.poll_tokens();
    for (const auto& tok : tokens) {
      did_work = true;
      transcript_buf.ingest(tok);

      const std::string short_win = transcript_buf.short_window();
      const std::string med_win = transcript_buf.medium_window();
      latest_short_win = short_win;

      const auto m0 = std::chrono::steady_clock::now();
      const auto decision = matcher.evaluate(short_win, med_win);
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

    if ((now_ms - last_meter_print_ms) >= 120) {
      last_meter_print_ms = now_ms;
      bridge.broadcast_json(build_status_json(fsm.is_frozen(), deck.slides[slide_idx].id,
                                              fsm.active_target_id(), vad.last_rms(), now_ms));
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
  asr.stop();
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
  std::uint16_t port = 9070U;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--preflight" || arg == "--simulate" || arg == "--interactive" || arg == "--live") {
      mode = arg;
    } else if (arg == "--lang" && (i + 1) < argc) {
      locale_override = argv[++i];
    } else if (arg == "--port" && (i + 1) < argc) {
      const int p = std::stoi(argv[++i]);
      if (p > 0 && p <= 65535) {
        port = static_cast<std::uint16_t>(p);
      }
    } else if (!arg.empty() && arg[0] != '-') {
      deck_path = arg;
    }
  }

  const auto loaded = cueframe::deck::load_deck_from_file(deck_path, /*require_assets_exist=*/true);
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
    return run_live_microphone_on_deck(*loaded.deck, deck_path, loc, port);
  }
#endif

  std::cerr << "Usage: cueframe_cli [--preflight | --simulate | --interactive | --live] "
               "[path/to/deck.json] [--lang en-US|it-IT] [--port 9070]\n";
  return 1;
}
