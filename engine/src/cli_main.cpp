#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "cueframe/security/security.hpp"
#include "cueframe/state/state_machine.hpp"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<cueframe::nlp::SlideTargetSpec> build_demo_slide_targets() {
  return {
      cueframe::nlp::SlideTargetSpec{
          .id = "code-shmem-load",
          .label = "Shared Memory Load",
          .triggers = {"shared load", "sdata", "coalesced read"},
          .paraphrases = {"copying input block from global memory into fast shared tile"},
          .negative_triggers = {},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "code-sync-barrier",
          .label = "Thread Barrier",
          .triggers = {"syncthreads", "barrier", "synchronization"},
          .paraphrases = {"every thread pauses and waits until the block finishes writing"},
          .negative_triggers = {"cpu mutex"},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "code-tree-loop",
          .label = "Tree Reduction Loop",
          .triggers = {"tree reduction", "stride loop", "halving stride"},
          .paraphrases = {"iteratively halving active threads to accumulate partial sums"},
          .negative_triggers = {},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "chart-a100-spike",
          .label = "A100 P99 Latency Spike",
          .triggers = {"a100", "latency spike", "tail latency"},
          .paraphrases = {"sharp tail latency jump on the accelerator benchmark curve"},
          .negative_triggers = {},
      },
  };
}

void run_preflight_demo() {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  const auto targets = build_demo_slide_targets();

  const auto report = analyzer.analyze(targets);
  std::cout << "CUEFRAME PRE-FLIGHT   READINESS " << report.readiness_score << "%\n";
  std::cout << "TARGETS               " << targets.size() << "\n";
  std::cout << "DIAGNOSTICS           " << report.diagnostics.size() << "\n";
  for (const auto& d : report.diagnostics) {
    std::cout << "  - " << d.message << "\n";
  }
}

void run_simulation_demo() {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  const auto targets = build_demo_slide_targets();
  matcher.index_slide(targets);

  cueframe::state::PresentationStateMachine fsm;
  const std::vector<std::string> order = {"code-shmem-load", "code-sync-barrier", "code-tree-loop",
                                          "chart-a100-spike"};
  fsm.load_slide_targets(order);

  struct Step {
    std::int64_t ts_ms;
    std::string_view short_win;
    std::string_view med_win;
  };

  const std::vector<Step> timeline = {
      {400, "good morning everyone", "good morning everyone welcome to this talk"},
      {1100, "coalesced read into sdata", "first we perform a coalesced read into sdata"},
      {2200, "every thread pauses", "every thread pauses and waits until the block finishes writing"},
      {2360, "waits until block finishes",
       "every thread pauses and waits until the block finishes writing"},
      {3500, "quick sip of water", "let me take a quick sip of water before continuing"},
      {4600, "look at the latency spike", "on the right chart look at the latency spike on a100"},
  };

  const std::string token = cueframe::security::generate_session_token_hex();
  std::cout << "IPC LOOPBACK   127.0.0.1   TOKEN " << token.substr(0U, 12U) << "... (256-bit)\n";
  std::cout << "----------------------------------------------------------------------------\n";
  std::cout << "  TS(ms)   MATCH_US   CONF    ACTIVE_TARGET          UTTERANCE\n";
  std::cout << "----------------------------------------------------------------------------\n";

  for (const Step& step : timeline) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto decision = matcher.evaluate(step.short_win, step.med_win);
    const auto update = fsm.on_voice_match(decision, step.ts_ms);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_us =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    const std::string display_target =
        update.active_target_id.empty() ? "— (background)" : update.active_target_id;
    std::cout << std::setw(7) << step.ts_ms << "   " << std::setw(7) << elapsed_us << "   "
              << std::fixed << std::setprecision(2) << std::setw(5) << decision.confidence << "    "
              << std::left << std::setw(21) << display_target << std::right << "  \""
              << step.short_win << "\"\n";
  }
}

} // namespace

int main(int argc, char** argv) {
  std::string_view mode = "--simulate";
  if (argc > 1) {
    mode = argv[1];
  }

  if (mode == "--preflight") {
    run_preflight_demo();
    return 0;
  }
  if (mode == "--simulate") {
    run_simulation_demo();
    return 0;
  }

  std::cerr << "Usage: cueframe_cli [--preflight | --simulate]\n";
  return 1;
}
