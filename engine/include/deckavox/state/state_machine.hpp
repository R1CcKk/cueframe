#pragma once

#include "deckavox/nlp/matcher.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::state {

struct StateMachineConfig {
  float instant_switch_threshold{0.84F}; // Single-frame high-confidence trigger (partials)
  float confirm_switch_threshold{0.65F}; // Confirmed on 1 finalized utterance OR 2 consecutive partials
  float sequential_prior_bonus{0.05F};   // Soft bias toward next ordered target
  std::int64_t cooldown_ms{380};         // Minimum interval between automatic switches
};

enum class TransitionReason {
  kNone,
  kVoiceInstant,
  kVoiceHysteresisConfirmed,
  kManualOverride,
  kManualReset
};

struct StateUpdate {
  bool changed{false};
  std::string active_target_id;
  TransitionReason reason{TransitionReason::kNone};
  float effective_confidence{0.0F};
};

// Pure deterministic state machine (100% testable without audio hardware or UI).
class PresentationStateMachine {
public:
  explicit PresentationStateMachine(StateMachineConfig config = {});

  // Loads ordered target IDs for the active slide and resets transient state.
  void load_slide_targets(std::span<const std::string> ordered_target_ids);

  // Processes a matcher decision at monotonic timestamp now_ms.
  // When is_stable_utterance is true (finalized ASR utterance), a clear match above
  // confirm_switch_threshold fires immediately without forcing the speaker to repeat the cue.
  [[nodiscard]] StateUpdate on_voice_match(const nlp::MatchDecision& match, std::int64_t now_ms,
                                           bool is_stable_utterance = false);

  // Manual keyboard/clicker override always wins immediately, even when frozen.
  [[nodiscard]] StateUpdate manual_focus(std::string_view target_id, std::int64_t now_ms);
  [[nodiscard]] StateUpdate manual_reset(std::int64_t now_ms);

  void set_frozen(bool frozen) noexcept { frozen_ = frozen; }
  [[nodiscard]] bool is_frozen() const noexcept { return frozen_; }
  [[nodiscard]] const std::string& active_target_id() const noexcept { return active_target_; }

private:
  [[nodiscard]] bool is_next_in_order(std::string_view candidate) const noexcept;

  StateMachineConfig config_;
  std::vector<std::string> ordered_targets_;
  std::string active_target_;
  std::string pending_candidate_;
  int pending_streak_{0};
  std::int64_t last_switch_ms_{-100000};
  bool frozen_{false};
};

} // namespace deckavox::state
