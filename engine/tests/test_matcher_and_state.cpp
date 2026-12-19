#include "cueframe/nlp/matcher.hpp"
#include "cueframe/state/state_machine.hpp"
#include "test_harness.hpp"

#include <string>
#include <vector>

namespace {

std::vector<cueframe::nlp::SlideTargetSpec> make_targets() {
  return {
      cueframe::nlp::SlideTargetSpec{
          .id = "code-sync-barrier",
          .label = "Thread Synchronization Barrier",
          .triggers = {"syncthreads", "thread barrier"},
          .paraphrases = {"every thread pauses and waits until the block finishes writing"},
          .negative_triggers = {"cpu mutex lock"},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "chart-a100-spike",
          .label = "A100 Latency Spike",
          .triggers = {"a100 spike", "tail latency"},
          .paraphrases = {"sharp tail latency jump on the gpu benchmark curve"},
          .negative_triggers = {},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "person-marco",
          .label = "Marco Rossi Firmware Lead",
          .triggers = {"marco rossi", "firmware lead"},
          .paraphrases = {"leads low level fpga and board bring up"},
          .negative_triggers = {},
      },
  };
}

} // namespace

CUEFRAME_TEST(matcher_lexical_fuzzy_paraphrase_and_background_rejection) {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(make_targets());

  // 1. Exact lexical fast-path.
  const auto exact = matcher.evaluate("now look at syncthreads", "");
  CF_REQUIRE_EQ(exact.target_id, std::string("code-sync-barrier"));
  CF_REQUIRE(exact.source == cueframe::nlp::MatchSource::kLexical);
  CF_REQUIRE(exact.confidence > 0.95F);

  // 2. Minor ASR spelling distortion recovered via fuzzy edit similarity.
  const auto typo = matcher.evaluate("here syncthred blocks", "");
  CF_REQUIRE_EQ(typo.target_id, std::string("code-sync-barrier"));

  // 3. Paraphrase match without exact trigger keyword.
  const auto para = matcher.evaluate(
      "pauses and waits", "every thread pauses and waits until the block finishes");
  CF_REQUIRE_EQ(para.target_id, std::string("code-sync-barrier"));

  // 4. Open-set rejection on casual background chitchat.
  const auto bg = matcher.evaluate("can everyone hear me in the back row",
                                   "can everyone hear me in the back row let me grab water");
  CF_REQUIRE(bg.target_id.empty());

  // 5. Rehearsal positive adaptation teaches a brand-new user metaphor.
  matcher.record_rehearsal_positive("chart-a100-spike", "the sudden cliff on the right side");
  const auto rehearsed =
      matcher.evaluate("sudden cliff", "notice the sudden cliff on the right side");
  CF_REQUIRE_EQ(rehearsed.target_id, std::string("chart-a100-spike"));

  // 6. Live ASR space-splitting recovery ("sync threads" -> "syncthreads", "a 100 spike" -> "a100 spike").
  const auto split_sync = matcher.evaluate("now look at sync threads", "");
  CF_REQUIRE_EQ(split_sync.target_id, std::string("code-sync-barrier"));
  CF_REQUIRE_NEAR(split_sync.confidence, 1.0F, 1e-4);

  const auto split_a100 = matcher.evaluate("on the a 100 spike", "");
  CF_REQUIRE_EQ(split_a100.target_id, std::string("chart-a100-spike"));
  CF_REQUIRE_NEAR(split_a100.confidence, 1.0F, 1e-4);

  // 7. Short-window undiluted paraphrase match even when medium_window carries old greeting words.
  const auto undiluted = matcher.evaluate(
      "every thread pauses and waits",
      "good morning everyone welcome to my presentation today we check how every thread pauses and waits");
  CF_REQUIRE_EQ(undiluted.target_id, std::string("code-sync-barrier"));
}

CUEFRAME_TEST(state_machine_hysteresis_cooldown_freeze_and_manual_override) {
  cueframe::state::PresentationStateMachine fsm;
  const std::vector<std::string> order = {"code-sync-barrier", "chart-a100-spike", "person-marco"};
  fsm.load_slide_targets(order);

  // High confidence instant switch.
  const cueframe::nlp::MatchDecision m1{
      .target_id = "code-sync-barrier",
      .confidence = 0.95F,
      .margin_over_runner_up = 0.4F,
      .source = cueframe::nlp::MatchSource::kLexical,
  };
  const auto u1 = fsm.on_voice_match(m1, 1000);
  CF_REQUIRE(u1.changed);
  CF_REQUIRE_EQ(u1.active_target_id, std::string("code-sync-barrier"));

  // Cooldown blocks immediate bounce 150 ms later.
  const cueframe::nlp::MatchDecision m_bounce{
      .target_id = "person-marco",
      .confidence = 0.96F,
      .margin_over_runner_up = 0.4F,
      .source = cueframe::nlp::MatchSource::kLexical,
  };
  const auto u_blocked = fsm.on_voice_match(m_bounce, 1150);
  CF_REQUIRE(!u_blocked.changed);
  CF_REQUIRE_EQ(fsm.active_target_id(), std::string("code-sync-barrier"));

  // Medium confidence requires 2 consecutive frames (Schmitt trigger hysteresis).
  const cueframe::nlp::MatchDecision m_med{
      .target_id = "person-marco",
      .confidence = 0.70F,
      .margin_over_runner_up = 0.15F,
      .source = cueframe::nlp::MatchSource::kSemantic,
  };
  const auto u_p1 = fsm.on_voice_match(m_med, 1600);
  CF_REQUIRE(!u_p1.changed);
  const auto u_p2 = fsm.on_voice_match(m_med, 1720);
  CF_REQUIRE(u_p2.changed);
  CF_REQUIRE_EQ(u_p2.active_target_id, std::string("person-marco"));

  // Freeze blocks voice transitions, while manual keyboard override still succeeds immediately.
  fsm.set_frozen(true);
  const auto u_frozen = fsm.on_voice_match(m1, 3000);
  CF_REQUIRE(!u_frozen.changed);
  CF_REQUIRE_EQ(fsm.active_target_id(), std::string("person-marco"));

  const auto u_manual = fsm.manual_focus("chart-a100-spike", 3050);
  CF_REQUIRE(u_manual.changed);
  CF_REQUIRE_EQ(fsm.active_target_id(), std::string("chart-a100-spike"));
}
