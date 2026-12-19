#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "cueframe/security/security.hpp"
#include "cueframe/state/state_machine.hpp"

#include <chrono>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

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

std::string join_last_words(const std::deque<std::string>& words, std::size_t max_words) {
  if (words.empty() || max_words == 0U) {
    return {};
  }
  const std::size_t start = (words.size() > max_words) ? (words.size() - max_words) : 0U;
  std::string out;
  for (std::size_t i = start; i < words.size(); ++i) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out += words[i];
  }
  return out;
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
      timeline.push_back({ts, "focus on " + t.triggers.front(),
                          "now let us focus on " + t.triggers.front()});
      ts += 900;
    }
    if (!t.paraphrases.empty()) {
      // Feed two consecutive frames for medium-confidence paraphrase Schmitt-trigger confirmation.
      timeline.push_back({ts, t.paraphrases.front(), t.paraphrases.front()});
      timeline.push_back({ts + 140, t.paraphrases.front(), t.paraphrases.front()});
      ts += 1000;
    }
  }
  timeline.push_back({ts, "quick sip of water", "let me take a quick sip of water before questions"});

  const std::string token = cueframe::security::generate_session_token_hex();
  std::cout << "DECK        " << deck.title << "  |  SLIDE " << slide.id << "\n";
  std::cout << "IPC GUARD   127.0.0.1  |  TOKEN " << token.substr(0U, 12U) << "... (256-bit)\n";
  std::cout << "--------------------------------------------------------------------------------------\n";
  std::cout << "  TS(ms)   MATCH_US   CONF   ACTIVE_TARGET           STAGE_TRANSITION\n";
  std::cout << "--------------------------------------------------------------------------------------\n";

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
  std::cout << "\nCommands: type spoken words, or !freeze | !unfreeze | !reset | !focus <id> | !quit\n";
  std::cout << "----------------------------------------------------------------------------\n";

  std::deque<std::string> rolling_words;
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
      rolling_words.clear();
      std::cout << "  [MANUAL RESET] active=" << (u.active_target_id.empty() ? "none" : u.active_target_id)
                << "\n";
      continue;
    }
    if (line.rfind("!focus ", 0U) == 0U) {
      const std::string tid = line.substr(7U);
      const auto u = fsm.manual_focus(tid, virtual_clock_ms);
      std::cout << "  [MANUAL FOCUS] active=" << u.active_target_id << " -> "
                << format_transition_summary(slide, u.active_target_id) << "\n";
      continue;
    }

    std::istringstream iss(line);
    std::string w;
    while (iss >> w) {
      rolling_words.push_back(w);
      if (rolling_words.size() > 18U) {
        rolling_words.pop_front();
      }
    }

    const std::string short_win = join_last_words(rolling_words, 5U);
    const std::string med_win = join_last_words(rolling_words, 18U);

    const auto t0 = std::chrono::steady_clock::now();
    const auto decision = matcher.evaluate(short_win, med_win);
    const auto update = fsm.on_voice_match(decision, virtual_clock_ms);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_us =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    std::cout << "  [" << elapsed_us << " us] match="
              << (decision.target_id.empty() ? "background" : decision.target_id)
              << " (conf=" << std::fixed << std::setprecision(2) << decision.confidence
              << ", margin=" << decision.margin_over_runner_up << ")  |  active="
              << (update.active_target_id.empty() ? "none" : update.active_target_id) << " -> "
              << format_transition_summary(slide, update.active_target_id) << "\n";
  }

  return 0;
}

} // namespace

int main(int argc, char** argv) {
  std::string_view mode = "--simulate";
  std::filesystem::path deck_path = "examples/gpu_bottleneck.deck.json";

  if (argc > 1) {
    mode = argv[1];
  }
  if (argc > 2) {
    deck_path = argv[2];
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

  std::cerr << "Usage: cueframe_cli [--preflight | --simulate | --interactive] [path/to/deck.json]\n";
  return 1;
}
