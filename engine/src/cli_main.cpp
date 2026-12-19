#include "cueframe/asr/apple_speech_asr.hpp"
#include "cueframe/asr/transcript_buffer.hpp"
#include "cueframe/audio/audio_capture.hpp"
#include "cueframe/audio/vad_gate.hpp"
#include "cueframe/audio/wav_reader.hpp"
#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "cueframe/security/security.hpp"
#include "cueframe/state/state_machine.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace {

std::string render_vu_bar(float rms) {
  // Scale typical speech RMS [0.002 .. 0.10] across 8 visual bars.
  const float norm = std::min(1.0F, rms * 16.0F);
  const int filled = static_cast<int>(norm * 8.0F + 0.5F);
  std::string bar = "[";
  for (int i = 0; i < 8; ++i) {
    bar.push_back((i < filled) ? '#' : '.');
  }
  bar.push_back(']');
  return bar;
}

std::atomic<bool> g_keep_running{true};

void handle_sigint(int /*sig*/) noexcept { g_keep_running.store(false, std::memory_order_relaxed); }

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

int run_interactive_on_deck(const cueframe::deck::Deck& deck) {
  const cueframe::deck::Slide& slide = deck.slides.front();
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(slide.collect_target_specs());

  cueframe::state::PresentationStateMachine fsm;
  const auto ordered_ids = slide.collect_ordered_target_ids();
  fsm.load_slide_targets(ordered_ids);

  std::cout << "INTERACTIVE REPL — SLIDE: " << slide.title << "\n";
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

  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(5U, 18U);
  std::int64_t virtual_clock_ms = 1000;
  std::string line;

  while (std::cout << "cueframe> " && std::getline(std::cin, line)) {
    if (line.empty()) {
      continue;
    }
    virtual_clock_ms += 600;

    if (line == "!quit" || line == "!exit") {
      break;
    }
    if (line == "!freeze") {
      fsm.set_frozen(true);
      std::cout << "  [STATE] FROZEN (voice ignored, manual !focus still active)\n";
      continue;
    }
    if (line == "!unfreeze") {
      fsm.set_frozen(false);
      std::cout << "  [STATE] LIVE\n";
      continue;
    }
    if (line == "!reset") {
      const auto u = fsm.manual_reset(virtual_clock_ms);
      transcript_buf.clear();
      std::cout << "  [MANUAL RESET] active="
                << (u.active_target_id.empty() ? "none" : u.active_target_id) << "\n";
      continue;
    }
    if (line.rfind("!focus ", 0U) == 0U) {
      const std::string tid = line.substr(7U);
      const auto u = fsm.manual_focus(tid, virtual_clock_ms);
      std::cout << "  [MANUAL FOCUS] active=" << u.active_target_id << " -> "
                << format_transition_summary(slide, u.active_target_id) << "\n";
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
              << format_transition_summary(slide, update.active_target_id) << "\n";
  }

  return 0;
}

#ifdef __APPLE__
int run_live_microphone_on_deck(const cueframe::deck::Deck& deck, const std::string& locale_id) {
  const cueframe::deck::Slide& slide = deck.slides.front();
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(slide.collect_target_specs());

  cueframe::state::PresentationStateMachine fsm;
  const auto ordered_ids = slide.collect_ordered_target_ids();
  fsm.load_slide_targets(ordered_ids);

  cueframe::asr::AppleSpeechAsr asr(locale_id, /*require_on_device=*/true);
  const std::string asr_err = asr.start();
  if (!asr_err.empty()) {
    std::cerr << "ASR START ERROR: " << asr_err << "\n";
    return 3;
  }
  asr.set_slide_hotwords(build_slide_contextual_hotwords(slide));

  cueframe::audio::CoreAudioCapture mic(16000U * 5U, 640U);
  const std::string mic_err = mic.start();
  if (!mic_err.empty()) {
    asr.stop();
    std::cerr << "MICROPHONE START ERROR: " << mic_err << "\n";
    return 4;
  }

  std::signal(SIGINT, handle_sigint);
  g_keep_running.store(true, std::memory_order_release);

  std::cout << "============================================================================\n";
  std::cout << "CUEFRAME LIVE MICROPHONE   [● ON-DEVICE M2 NEURAL ENGINE | " << locale_id << "]\n";
  std::cout << "INPUT MIC   " << mic.device_name() << "\n";
  std::cout << "SLIDE       " << slide.title << "\n";
  std::cout << "TARGETS     ";
  for (std::size_t i = 0U; i < ordered_ids.size(); ++i) {
    if (i > 0U) {
      std::cout << "  ·  ";
    }
    std::cout << ordered_ids[i];
  }
  std::cout << "\nSpeak naturally into your microphone. Press Ctrl+C to stop.\n";
  std::cout << "============================================================================\n";

  cueframe::audio::EnergyVadGate vad(
      cueframe::audio::VadConfig{.rms_threshold = 0.003F, .hangover_chunks = 6});
  cueframe::asr::IncrementalTranscriptBuffer transcript_buf(5U, 18U);
  std::array<float, 640> pcm_chunk{};
  const auto t_origin = std::chrono::steady_clock::now();
  std::int64_t last_meter_print_ms = 0;
  std::string latest_short_win;
  std::string latest_match_label = "background";
  float latest_match_conf = 0.0F;

  while (g_keep_running.load(std::memory_order_relaxed)) {
    const auto now_tp = std::chrono::steady_clock::now();
    const auto now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - t_origin).count();

    bool did_work = false;
    while (true) {
      const std::size_t n = mic.read_samples(pcm_chunk);
      if (n == 0U) {
        break;
      }
      did_work = true;
      const std::span<const float> slice(pcm_chunk.data(), n);
      (void)vad.process_chunk(slice);
      // Feed continuous 16 kHz PCM stream so Apple's acoustic decoder maintains uninterrupted
      // frame timing across word boundaries and pauses.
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

      if (update.changed) {
        std::cout << "\r                                                                           "
                     "                         \r";
        std::cout << ">>> [FOCUS SWITCH | " << match_us << " us | conf=" << std::fixed
                  << std::setprecision(2) << update.effective_confidence << "]  "
                  << update.active_target_id << "  -->  "
                  << format_transition_summary(slide, update.active_target_id) << "\n"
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
      const std::string scr = fsm.active_target_id().empty() ? "overview" : fsm.active_target_id();
      std::cout << "\r  mic " << render_vu_bar(vad.last_rms()) << " | screen=" << scr
                << " | match=" << latest_match_label << "(" << std::fixed << std::setprecision(2)
                << latest_match_conf << ") | voice: \"" << latest_short_win << "\"          "
                << std::flush;
    }

    if (!did_work) {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    }
  }

  mic.stop();
  asr.stop();
  std::cout << "\nStopped cleanly. Dropped audio samples: " << mic.dropped_samples() << "\n";
  return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
  std::string_view mode = "--simulate";
  std::filesystem::path deck_path = "examples/gpu_bottleneck.deck.json";
  std::string locale_override;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--preflight" || arg == "--simulate" || arg == "--interactive" || arg == "--live") {
      mode = arg;
    } else if (arg == "--lang" && (i + 1) < argc) {
      locale_override = argv[++i];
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
    return run_interactive_on_deck(*loaded.deck);
  }
#ifdef __APPLE__
  if (mode == "--live") {
    const std::string loc =
        locale_override.empty() ? default_locale_for_deck(*loaded.deck) : locale_override;
    return run_live_microphone_on_deck(*loaded.deck, loc);
  }
#endif

  std::cerr << "Usage: cueframe_cli [--preflight | --simulate | --interactive | --live] "
               "[path/to/deck.json] [--lang en-US|it-IT]\n";
  return 1;
}
