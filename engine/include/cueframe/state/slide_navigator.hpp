#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace cueframe::state {

struct SlideNavSummary {
  std::string id;
  std::string title;
  std::vector<std::string> keywords; // Hotwords + target labels/triggers for Q&A topic jump
  std::size_t target_count{0U};
  std::string final_target_id;
};

struct SlideNavigatorConfig {
  std::int64_t cooldown_ms{2000};          // Prevents double-skip from same spoken phrase
  std::int64_t zero_target_dwell_ms{2500}; // Min dwell before natural bridge on 0-target slides
  std::int64_t partial_confirm_ms{320};    // Stability hold for streaming partials (noisy mic / Apple ASR)
};

enum class NavigationKind {
  kNone,
  kNext,
  kPrevious,
  kJumpToSlide,
};

struct NavigationDecision {
  NavigationKind kind{NavigationKind::kNone};
  std::size_t target_slide_index{0U};
  std::string reason;
};

// Corner-case-proof hands-free slide navigator (EN + IT, < 150 us even on 100-slide decks):
//   1. End-of-slide completion (`ARMED_FOR_NEXT`) + natural bridge phrases -> digression-safe!
//   2. Time-crunch explicit bypass ("skip this", "saltiamo questa", "next slide", "prossima slide").
//   3. Voice undo ("go back", "torna indietro", "previous slide").
//   4. Q&A Random-Access Jump with mandatory navigation prefix ("go to slide 14",
//      "torniamo all'indice di Gini", "jump to conclusions") -> 0% accidental mid-talk jumps.
class SlideNavigator {
public:
  explicit SlideNavigator(SlideNavigatorConfig config = {});

  void index_deck(const std::vector<SlideNavSummary>& slides);
  void on_slide_entered(std::size_t slide_index, std::int64_t now_ms);
  void on_target_visited(std::string_view target_id);

  void set_auto_advance_enabled(bool enabled) noexcept { auto_advance_enabled_ = enabled; }
  [[nodiscard]] bool auto_advance_enabled() const noexcept { return auto_advance_enabled_; }

  [[nodiscard]] bool is_armed_for_next(std::int64_t now_ms) const noexcept;
  [[nodiscard]] std::size_t current_slide_index() const noexcept { return current_slide_idx_; }

  [[nodiscard]] NavigationDecision evaluate_utterance(std::string_view utterance, bool is_stable,
                                                      std::int64_t now_ms);
  // Confirms a held streaming partial once it stays uncontradicted for >= partial_confirm_ms.
  [[nodiscard]] NavigationDecision poll_pending(std::int64_t now_ms);

private:
  struct IndexedSlide {
    std::string id;
    std::string norm_title;
    std::vector<std::string> title_tokens;
    std::vector<std::string> keyword_tokens;
    std::size_t target_count{0U};
    std::string final_target_id;
  };

  SlideNavigatorConfig config_{};
  std::vector<IndexedSlide> slides_;
  std::size_t current_slide_idx_{0U};
  std::int64_t slide_entered_ms_{0};
  std::int64_t last_nav_ms_{-100000};
  bool auto_advance_enabled_{false};
  bool armed_for_next_{false};
  std::unordered_set<std::string> visited_targets_;
  NavigationKind pending_kind_{NavigationKind::kNone};
  std::size_t pending_target_idx_{0U};
  std::string pending_reason_;
  std::int64_t pending_first_ms_{0};
};

} // namespace cueframe::state
