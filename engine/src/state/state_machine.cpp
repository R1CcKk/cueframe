#include "cueframe/state/state_machine.hpp"

#include <algorithm>

namespace cueframe::state {

PresentationStateMachine::PresentationStateMachine(StateMachineConfig config) : config_(config) {}

void PresentationStateMachine::load_slide_targets(std::span<const std::string> ordered_target_ids) {
  ordered_targets_.assign(ordered_target_ids.begin(), ordered_target_ids.end());
  active_target_.clear();
  pending_candidate_.clear();
  pending_streak_ = 0;
  last_switch_ms_ = -100000;
}

bool PresentationStateMachine::is_next_in_order(std::string_view candidate) const noexcept {
  if (ordered_targets_.empty() || candidate.empty()) {
    return false;
  }
  if (active_target_.empty()) {
    return ordered_targets_.front() == candidate;
  }
  for (std::size_t i = 0U; i + 1U < ordered_targets_.size(); ++i) {
    if (ordered_targets_[i] == active_target_) {
      return ordered_targets_[i + 1U] == candidate;
    }
  }
  return false;
}

StateUpdate PresentationStateMachine::on_voice_match(const nlp::MatchDecision& match,
                                                     std::int64_t now_ms,
                                                     bool is_stable_utterance) {
  if (frozen_ || match.target_id.empty()) {
    pending_candidate_.clear();
    pending_streak_ = 0;
    return StateUpdate{
        .changed = false,
        .active_target_id = active_target_,
        .reason = TransitionReason::kNone,
        .effective_confidence = 0.0F,
    };
  }

  if (match.target_id == active_target_) {
    pending_candidate_.clear();
    pending_streak_ = 0;
    return StateUpdate{
        .changed = false,
        .active_target_id = active_target_,
        .reason = TransitionReason::kNone,
        .effective_confidence = match.confidence,
    };
  }

  if ((now_ms - last_switch_ms_) < config_.cooldown_ms) {
    return StateUpdate{
        .changed = false,
        .active_target_id = active_target_,
        .reason = TransitionReason::kNone,
        .effective_confidence = match.confidence,
    };
  }

  const float bonus = is_next_in_order(match.target_id) ? config_.sequential_prior_bonus : 0.0F;
  const float effective_conf = std::min(1.0F, match.confidence + bonus);

  if (effective_conf >= config_.instant_switch_threshold ||
      (is_stable_utterance && effective_conf >= config_.confirm_switch_threshold)) {
    active_target_ = match.target_id;
    pending_candidate_.clear();
    pending_streak_ = 0;
    last_switch_ms_ = now_ms;
    return StateUpdate{
        .changed = true,
        .active_target_id = active_target_,
        .reason = TransitionReason::kVoiceInstant,
        .effective_confidence = effective_conf,
    };
  }

  if (effective_conf >= config_.confirm_switch_threshold) {
    if (pending_candidate_ == match.target_id) {
      ++pending_streak_;
    } else {
      pending_candidate_ = match.target_id;
      pending_streak_ = 1;
    }

    if (pending_streak_ >= 2) {
      active_target_ = match.target_id;
      pending_candidate_.clear();
      pending_streak_ = 0;
      last_switch_ms_ = now_ms;
      return StateUpdate{
          .changed = true,
          .active_target_id = active_target_,
          .reason = TransitionReason::kVoiceHysteresisConfirmed,
          .effective_confidence = effective_conf,
      };
    }
  } else {
    pending_candidate_.clear();
    pending_streak_ = 0;
  }

  return StateUpdate{
      .changed = false,
      .active_target_id = active_target_,
      .reason = TransitionReason::kNone,
      .effective_confidence = effective_conf,
  };
}

StateUpdate PresentationStateMachine::manual_focus(std::string_view target_id,
                                                   std::int64_t now_ms) {
  const bool changed = (active_target_ != target_id);
  active_target_ = std::string(target_id);
  pending_candidate_.clear();
  pending_streak_ = 0;
  last_switch_ms_ = now_ms;
  return StateUpdate{
      .changed = changed,
      .active_target_id = active_target_,
      .reason = TransitionReason::kManualOverride,
      .effective_confidence = 1.0F,
  };
}

StateUpdate PresentationStateMachine::manual_reset(std::int64_t now_ms) {
  const bool changed = !active_target_.empty();
  active_target_.clear();
  pending_candidate_.clear();
  pending_streak_ = 0;
  last_switch_ms_ = now_ms;
  return StateUpdate{
      .changed = changed,
      .active_target_id = active_target_,
      .reason = TransitionReason::kManualReset,
      .effective_confidence = 1.0F,
  };
}

} // namespace cueframe::state
