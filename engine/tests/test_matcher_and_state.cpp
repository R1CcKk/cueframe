#include "deckavox/nlp/matcher.hpp"
#include "deckavox/state/slide_navigator.hpp"
#include "deckavox/state/state_machine.hpp"
#include "test_harness.hpp"

#include <string>
#include <vector>

namespace {

std::vector<deckavox::nlp::SlideTargetSpec> make_targets() {
  return {
      deckavox::nlp::SlideTargetSpec{
          .id = "code-sync-barrier",
          .label = "Thread Synchronization Barrier",
          .triggers = {"syncthreads", "thread barrier"},
          .paraphrases = {"every thread pauses and waits until the block finishes writing"},
          .negative_triggers = {"cpu mutex lock"},
      },
      deckavox::nlp::SlideTargetSpec{
          .id = "chart-a100-spike",
          .label = "A100 Latency Spike",
          .triggers = {"a100 spike", "tail latency"},
          .paraphrases = {"sharp tail latency jump on the gpu benchmark curve"},
          .negative_triggers = {},
      },
      deckavox::nlp::SlideTargetSpec{
          .id = "person-marco",
          .label = "Marco Rossi Firmware Lead",
          .triggers = {"marco rossi", "firmware lead"},
          .paraphrases = {"leads low level fpga and board bring up"},
          .negative_triggers = {},
      },
  };
}

} // namespace

DECKAVOX_TEST(matcher_lexical_fuzzy_paraphrase_and_background_rejection) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(make_targets());

  // 1. Exact lexical fast-path.
  const auto exact = matcher.evaluate("now look at syncthreads", "");
  CF_REQUIRE_EQ(exact.target_id, std::string("code-sync-barrier"));
  CF_REQUIRE(exact.source == deckavox::nlp::MatchSource::kLexical);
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

  // 8. Sequential cues in the same rolling window: newer disjoint cue wins immediately on 1st try
  // instead of tying 1.00 vs 1.00 against the older cue.
  const auto back_to_back = matcher.evaluate("syncthreads tail latency", "syncthreads tail latency");
  CF_REQUIRE_EQ(back_to_back.target_id, std::string("chart-a100-spike"));
  CF_REQUIRE(back_to_back.source == deckavox::nlp::MatchSource::kLexical);
  CF_REQUIRE(back_to_back.confidence >= 0.99F);
  CF_REQUIRE(back_to_back.margin_over_runner_up >= 0.50F);

  const auto same_sentence =
      matcher.evaluate("after syncthreads look at firmware lead", "");
  CF_REQUIRE_EQ(same_sentence.target_id, std::string("person-marco"));
  CF_REQUIRE(same_sentence.confidence >= 0.99F);
}

DECKAVOX_TEST(state_machine_hysteresis_cooldown_freeze_and_manual_override) {
  deckavox::state::PresentationStateMachine fsm;
  const std::vector<std::string> order = {"code-sync-barrier", "chart-a100-spike", "person-marco"};
  fsm.load_slide_targets(order);

  // High confidence instant switch.
  const deckavox::nlp::MatchDecision m1{
      .target_id = "code-sync-barrier",
      .confidence = 0.95F,
      .margin_over_runner_up = 0.4F,
      .source = deckavox::nlp::MatchSource::kLexical,
  };
  const auto u1 = fsm.on_voice_match(m1, 1000);
  CF_REQUIRE(u1.changed);
  CF_REQUIRE_EQ(u1.active_target_id, std::string("code-sync-barrier"));

  // Cooldown blocks immediate bounce 150 ms later.
  const deckavox::nlp::MatchDecision m_bounce{
      .target_id = "person-marco",
      .confidence = 0.96F,
      .margin_over_runner_up = 0.4F,
      .source = deckavox::nlp::MatchSource::kLexical,
  };
  const auto u_blocked = fsm.on_voice_match(m_bounce, 1150);
  CF_REQUIRE(!u_blocked.changed);
  CF_REQUIRE_EQ(fsm.active_target_id(), std::string("code-sync-barrier"));

  // Medium confidence unstable partial requires 2 consecutive frames (Schmitt trigger hysteresis).
  const deckavox::nlp::MatchDecision m_med{
      .target_id = "person-marco",
      .confidence = 0.70F,
      .margin_over_runner_up = 0.15F,
      .source = deckavox::nlp::MatchSource::kSemantic,
  };
  const auto u_p1 = fsm.on_voice_match(m_med, 1600, /*is_stable_utterance=*/false);
  CF_REQUIRE(!u_p1.changed);
  const auto u_p2 = fsm.on_voice_match(m_med, 1720, /*is_stable_utterance=*/false);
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

  // A finalized (stable) utterance above confirm_switch_threshold fires immediately on the 1st say.
  fsm.set_frozen(false);
  const deckavox::nlp::MatchDecision m_final{
      .target_id = "code-sync-barrier",
      .confidence = 0.74F,
      .margin_over_runner_up = 0.18F,
      .source = deckavox::nlp::MatchSource::kLexical,
  };
  const auto u_final = fsm.on_voice_match(m_final, 3600, /*is_stable_utterance=*/true);
  CF_REQUIRE(u_final.changed);
  CF_REQUIRE_EQ(u_final.active_target_id, std::string("code-sync-barrier"));
}


DECKAVOX_TEST(matcher_canonicalizes_spoken_numbers_and_digits_bilingually) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);

  const std::vector<deckavox::nlp::SlideTargetSpec> specs = {
      {
          .id = "chart-linear-16",
          .label = "1->16 Linear Flow",
          .triggers = {"sixteen gpus", "linear scaling"},
      },
      {
          .id = "chart-knee-64",
          .label = "64-GPU Knee",
          .triggers = {"64 gpus", "infiniband"},
      },
      {
          .id = "chart-pipelined-128",
          .label = "128-GPU Async",
          .triggers = {"128 gpus", "pipelined"},
      },
  };
  matcher.index_slide(specs);

  // ASR outputs digits "16 GPUs" when trigger was written "sixteen gpus":
  const auto m16 = matcher.evaluate("from 1 up to 16 GPUs", "");
  CF_REQUIRE_EQ(m16.target_id, std::string("chart-linear-16"));
  CF_REQUIRE_NEAR(m16.confidence, 1.0F, 1e-4);

  // ASR outputs words "sixty four gpus" (or Italian "sessantaquattro gpus") when trigger is "64 gpus":
  const auto m64 = matcher.evaluate("at sixty four gpus we saturate", "");
  CF_REQUIRE_EQ(m64.target_id, std::string("chart-knee-64"));
  CF_REQUIRE_NEAR(m64.confidence, 1.0F, 1e-4);

  // Compound hundred number "one hundred and twenty eight gpus" -> "128 gpus":
  const auto m128 = matcher.evaluate("at one hundred and twenty eight gpus", "");
  CF_REQUIRE_EQ(m128.target_id, std::string("chart-pipelined-128"));
  CF_REQUIRE_NEAR(m128.confidence, 1.0F, 1e-4);
}


DECKAVOX_TEST(matcher_phonetic_accent_homophones_and_live_calibration) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);

  CF_REQUIRE_EQ(deckavox::nlp::encode_technical_phonetic("throughput"),
                deckavox::nlp::encode_technical_phonetic("true put"));
  CF_REQUIRE_EQ(deckavox::nlp::encode_technical_phonetic("gemm"),
                deckavox::nlp::encode_technical_phonetic("jam"));
  CF_REQUIRE_EQ(deckavox::nlp::encode_technical_phonetic("nvlink"),
                deckavox::nlp::encode_technical_phonetic("envy link"));

  const std::vector<deckavox::nlp::SlideTargetSpec> specs = {
      {.id = "t-throughput", .label = "Throughput", .triggers = {"throughput"}},
      {.id = "t-gemm", .label = "GEMM", .triggers = {"gemm"}},
      {.id = "t-nvlink", .label = "NVLink", .triggers = {"nvlink"}},
  };
  matcher.index_slide(specs);

  // Typical ASR substitutions of Italian-accented technical English:
  CF_REQUIRE_EQ(matcher.evaluate("look how the true put grows", "").target_id,
                std::string("t-throughput"));
  CF_REQUIRE_EQ(matcher.evaluate("we launch the jam kernel", "").target_id, std::string("t-gemm"));
  CF_REQUIRE_EQ(matcher.evaluate("bandwidth over envy link", "").target_id,
                std::string("t-nvlink"));

  // Unrelated speech must still be rejected as background.
  CF_REQUIRE(matcher.evaluate("good morning everyone welcome", "").target_id.empty());

  // Live calibration: a totally garbled transcription becomes an active trigger once learned.
  CF_REQUIRE(matcher.evaluate("in feeny bend wall", "").target_id.empty());
  matcher.record_rehearsal_positive("t-nvlink", "in feeny bend wall");
  CF_REQUIRE_EQ(matcher.evaluate("so the in feeny bend wall appears", "").target_id,
                std::string("t-nvlink"));
}

DECKAVOX_TEST(matcher_strict_numeric_integrity_prevents_8_vs_28_false_matches) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);

  const std::vector<deckavox::nlp::SlideTargetSpec> specs = {
      {.id = "climb-8", .label = "Rise 1->8", .triggers = {"1 to 8", "8 threads", "initial scaling"}},
      {.id = "peak-28", .label = "Peak 28", .triggers = {"28 threads", "speedup", "maximum"}},
      {.id = "l2-cache", .label = "L2 Cache", .triggers = {"l2 cache"}},
  };
  matcher.index_slide(specs);

  // "8 threads" MUST match climb-8 and NEVER fuzzy-match "28 threads"!
  CF_REQUIRE_EQ(matcher.evaluate("we get to 8 threads", "").target_id, std::string("climb-8"));
  CF_REQUIRE_EQ(matcher.evaluate("we get to eight threads", "").target_id, std::string("climb-8"));
  CF_REQUIRE_EQ(matcher.evaluate("at twenty eight threads", "").target_id, std::string("peak-28"));

  // "l1 cache" must NEVER fuzzy-match "l2 cache", and "4 threads" must not fuzzy-match "28 threads".
  CF_REQUIRE(matcher.evaluate("inside the l1 cache", "").target_id.empty());
  CF_REQUIRE(matcher.evaluate("running on 4 threads", "").target_id.empty());
}

DECKAVOX_TEST(slide_navigator_digression_safety_time_crunch_and_qa_jump) {
  deckavox::state::SlideNavigator nav(
      {.cooldown_ms = 2000, .zero_target_dwell_ms = 2500});
  const std::vector<deckavox::state::SlideNavSummary> deck = {
      {.id = "s1",
       .title = "Introduction & Problem Statement",
       .keywords = {"motivation", "team creation"},
       .target_count = 2U,
       .final_target_id = "t-intro-2"},
      {.id = "s2",
       .title = "OpenMP Parallel Strong Scaling",
       .keywords = {"threads", "speedup", "openmp"},
       .target_count = 2U,
       .final_target_id = "t-scale-2"},
      {.id = "s3",
       .title = "Gini Index Distribution",
       .keywords = {"gini", "histogram", "fairness"},
       .target_count = 0U,
       .final_target_id = ""},
      {.id = "s4",
       .title = "Conclusions & Future Work",
       .keywords = {"summary", "conclusions", "conclusioni"},
       .target_count = 0U,
       .final_target_id = ""},
  };
  nav.index_deck(deck);
  nav.on_slide_entered(0U, 1000);

  // Beta default safety: voice auto-advance MUST start disabled until explicitly enabled!
  CF_REQUIRE(!nav.auto_advance_enabled());
  CF_REQUIRE(nav.evaluate_utterance("next slide", true, 1500).kind ==
             deckavox::state::NavigationKind::kNone);
  nav.set_auto_advance_enabled(true);

  // 1) Before visiting final target, natural bridge MUST NOT advance (still explaining slide 1!)
  CF_REQUIRE(!nav.is_armed_for_next(2000));
  CF_REQUIRE(nav.evaluate_utterance("ora vediamo i dettagli", true, 2000).kind ==
             deckavox::state::NavigationKind::kNone);

  // 2) Mentioning a future slide topic WITHOUT a navigation prefix MUST NOT jump!
  CF_REQUIRE(nav.evaluate_utterance("later we will discuss the gini index distribution", true, 2500)
                 .kind == deckavox::state::NavigationKind::kNone);

  // 3) Visiting the final target arms ARMED_FOR_NEXT, yet free digressions STILL stay on slide 1!
  nav.on_target_visited("t-intro-2");
  CF_REQUIRE(nav.is_armed_for_next(3000));
  CF_REQUIRE(nav.evaluate_utterance("by the way in real university teams people often struggle", true,
                                    3500)
                 .kind == deckavox::state::NavigationKind::kNone);

  // 4) Natural bridge phrase while ARMED_FOR_NEXT advances smoothly to Slide 2!
  const auto d_next = nav.evaluate_utterance("ok detto questo vediamo il prossimo passo", true, 4000);
  CF_REQUIRE(d_next.kind == deckavox::state::NavigationKind::kNext);
  CF_REQUIRE_EQ(d_next.target_slide_index, std::size_t{1U});
  nav.on_slide_entered(d_next.target_slide_index, 4000);

  // 5) Anti-double-skip cooldown (2.0 s) blocks immediate repeat from the same utterance tail!
  CF_REQUIRE(nav.evaluate_utterance("next slide", true, 5200).kind ==
             deckavox::state::NavigationKind::kNone);

  // 6) Time-crunch bypass advances BEFORE targets on Slide 2 are finished!
  const auto d_skip = nav.evaluate_utterance("saltiamo questa", true, 6500);
  CF_REQUIRE(d_skip.kind == deckavox::state::NavigationKind::kNext);
  CF_REQUIRE_EQ(d_skip.target_slide_index, std::size_t{2U});
  nav.on_slide_entered(d_skip.target_slide_index, 6500);

  // 7) Q&A Voice Jump by topic ("torniamo al scaling" or "andiamo alle conclusioni")
  const auto d_conc = nav.evaluate_utterance("andiamo alle conclusioni", true, 9000);
  CF_REQUIRE(d_conc.kind == deckavox::state::NavigationKind::kJumpToSlide);
  CF_REQUIRE_EQ(d_conc.target_slide_index, std::size_t{3U});
  nav.on_slide_entered(d_conc.target_slide_index, 9000);

  // 8) Q&A Voice Jump by number ("vai alla slide due" / "go to page 4" / Whisper "go to page for")
  const auto d_num = nav.evaluate_utterance("vai alla slide due", true, 12000);
  CF_REQUIRE(d_num.kind == deckavox::state::NavigationKind::kJumpToSlide);
  CF_REQUIRE_EQ(d_num.target_slide_index, std::size_t{1U});
  nav.on_slide_entered(d_num.target_slide_index, 12000);

  const auto d_page4 = nav.evaluate_utterance("go to page 4", true, 15000);
  CF_REQUIRE(d_page4.kind == deckavox::state::NavigationKind::kJumpToSlide);
  CF_REQUIRE_EQ(d_page4.target_slide_index, std::size_t{3U});
  nav.on_slide_entered(d_page4.target_slide_index, 15000);

  // Whisper homophone ("go to page for" -> 4) & out-of-bounds number must NEVER fall back to Slide 1!
  nav.on_slide_entered(1U, 17500);
  const auto d_hom = nav.evaluate_utterance("go to page for", true, 18000);
  CF_REQUIRE(d_hom.kind == deckavox::state::NavigationKind::kJumpToSlide);
  CF_REQUIRE_EQ(d_hom.target_slide_index, std::size_t{3U});
  nav.on_slide_entered(d_hom.target_slide_index, 18000);

  CF_REQUIRE(nav.evaluate_utterance("go to page 99", true, 21000).kind ==
             deckavox::state::NavigationKind::kNone);

  // Bare "on this page we see gini" without a number must NOT trigger a topic jump!
  CF_REQUIRE(nav.evaluate_utterance("on this page we see gini index", true, 24000).kind ==
             deckavox::state::NavigationKind::kNone);

  // 9) Voice undo ("torna indietro") goes back to Slide 3 (idx 2)
  const auto d_back = nav.evaluate_utterance("torna indietro", true, 27000);
  CF_REQUIRE(d_back.kind == deckavox::state::NavigationKind::kPrevious);
  CF_REQUIRE_EQ(d_back.target_slide_index, std::size_t{2U});
  nav.on_slide_entered(d_back.target_slide_index, 27000);

  // 10) Streaming partial confirmation (noisy mic / AppleSpeechAsr where is_stable stays false):
  //     must NOT fire on first partial ("slide 1" -> "slide 4"), fires via poll_pending once steady >= 320 ms!
  CF_REQUIRE(nav.evaluate_utterance("go to slide 1", false, 30000).kind ==
             deckavox::state::NavigationKind::kNone);
  CF_REQUIRE(nav.evaluate_utterance("go to slide 4", false, 30200).kind ==
             deckavox::state::NavigationKind::kNone);
  CF_REQUIRE(nav.poll_pending(30400).kind == deckavox::state::NavigationKind::kNone);
  const auto d_part = nav.poll_pending(30550);
  CF_REQUIRE(d_part.kind == deckavox::state::NavigationKind::kJumpToSlide);
  CF_REQUIRE_EQ(d_part.target_slide_index, std::size_t{3U});

  // 11) Negated/deferred navigation phrases MUST NOT advance or jump slides, while adversative
  //     pivots ("non guardate questo ma andiamo alla prossima slide") still work cleanly!
  nav.on_slide_entered(1U, 33000);
  CF_REQUIRE(nav.evaluate_utterance("don't go to the next slide yet", true, 36000).kind ==
             deckavox::state::NavigationKind::kNone);
  CF_REQUIRE(nav.evaluate_utterance("non andiamo ancora alla prossima slide", true, 39000).kind ==
             deckavox::state::NavigationKind::kNone);
  CF_REQUIRE(nav.evaluate_utterance("prima di passare alla prossima slide", true, 42000).kind ==
             deckavox::state::NavigationKind::kNone);
  const auto d_pivot_nav =
      nav.evaluate_utterance("non guardate questo ma prossima slide", true, 45000);
  CF_REQUIRE(d_pivot_nav.kind == deckavox::state::NavigationKind::kNext);
  CF_REQUIRE_EQ(d_pivot_nav.target_slide_index, std::size_t{2U});
}

DECKAVOX_TEST(matcher_negation_deferral_guard_and_utf8_diacritics) {
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  const std::vector<deckavox::nlp::SlideTargetSpec> targets = {
      deckavox::nlp::SlideTargetSpec{
          .id = "t-coreaudio",
          .label = "CoreAudio Capture",
          .triggers = {"coreaudio", "velocità"},
          .paraphrases = {"raw microphone capture"},
          .negative_triggers = {},
      },
      deckavox::nlp::SlideTargetSpec{
          .id = "t-metal",
          .label = "Metal GPU",
          .triggers = {"metal gpu"},
          .paraphrases = {"gpu neural inference"},
          .negative_triggers = {},
      },
  };
  matcher.index_slide(targets);

  // 1. Pre-trigger negations & deferrals (IT + EN) MUST suppress the trigger!
  const auto it_neg = matcher.evaluate("non guardate ancora il metal gpu", "");
  CF_REQUIRE(it_neg.target_id.empty());
  CF_REQUIRE(it_neg.negated);

  const auto en_neg = matcher.evaluate("don't look at coreaudio yet", "");
  CF_REQUIRE(en_neg.target_id.empty());
  CF_REQUIRE(en_neg.negated);

  const auto en_skip = matcher.evaluate("ignore metal gpu for a second", "");
  CF_REQUIRE(en_skip.target_id.empty());
  CF_REQUIRE(en_skip.negated);

  const auto post_defer = matcher.evaluate("metal gpu lo vediamo dopo", "");
  CF_REQUIRE(post_defer.target_id.empty());
  CF_REQUIRE(post_defer.negated);

  const auto en_later = matcher.evaluate("we'll come back to coreaudio later", "");
  CF_REQUIRE(en_later.target_id.empty());
  CF_REQUIRE(en_later.negated);

  // 2. Adversative clause pivot ("ma" / "but" / "instead") resets negation cleanly!
  const auto it_pivot =
      matcher.evaluate("non guardate coreaudio ma guardate metal gpu", "");
  CF_REQUIRE_EQ(it_pivot.target_id, std::string("t-metal"));
  CF_REQUIRE(!it_pivot.negated);

  const auto en_pivot =
      matcher.evaluate("don't look at coreaudio but look at metal gpu", "");
  CF_REQUIRE_EQ(en_pivot.target_id, std::string("t-metal"));
  CF_REQUIRE(!en_pivot.negated);

  // 3. Positive mention followed by a negated second clause MUST still trigger the first!
  const auto first_pos_second_neg =
      matcher.evaluate("guardiamo coreaudio ma metal gpu dopo", "");
  CF_REQUIRE_EQ(first_pos_second_neg.target_id, std::string("t-coreaudio"));
  CF_REQUIRE(!first_pos_second_neg.negated);

  // 4. UTF-8 Italian accents fold cleanly ("velocità" == "velocita").
  const auto accent_hit = matcher.evaluate("qui vediamo la velocità del sistema", "");
  CF_REQUIRE_EQ(accent_hit.target_id, std::string("t-coreaudio"));
  CF_REQUIRE(!accent_hit.negated);
}
