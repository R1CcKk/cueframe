#include "deckavox/state/slide_navigator.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <unordered_map>

namespace deckavox::state {

namespace {

char fold_latin1_utf8(unsigned char b1) noexcept {
  if ((b1 >= 0x80U && b1 <= 0x85U) || (b1 >= 0xA0U && b1 <= 0xA5U)) return 'a';
  if ((b1 >= 0x88U && b1 <= 0x8BU) || (b1 >= 0xA8U && b1 <= 0xABU)) return 'e';
  if ((b1 >= 0x8CU && b1 <= 0x8FU) || (b1 >= 0xACU && b1 <= 0xAFU)) return 'i';
  if ((b1 >= 0x92U && b1 <= 0x96U) || (b1 >= 0xB2U && b1 <= 0xB6U)) return 'o';
  if ((b1 >= 0x99U && b1 <= 0x9CU) || (b1 >= 0xB9U && b1 <= 0xBCU)) return 'u';
  if (b1 == 0x87U || b1 == 0xA7U) return 'c';
  if (b1 == 0x91U || b1 == 0xB1U) return 'n';
  return '\0';
}

std::string normalize_ascii_lower(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_space = true;
  for (std::size_t i = 0U; i < raw.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    if (c == 0xC3U && (i + 1U) < raw.size()) {
      const char folded = fold_latin1_utf8(static_cast<unsigned char>(raw[i + 1U]));
      if (folded != '\0') {
        out.push_back(folded);
        prev_space = false;
        ++i;
        continue;
      }
    }
    if (std::isalnum(c) != 0) {
      out.push_back(static_cast<char>(std::tolower(c)));
      prev_space = false;
    } else if (!prev_space) {
      out.push_back(' ');
      prev_space = true;
    }
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

std::vector<std::string> split_words(std::string_view norm) {
  std::vector<std::string> words;
  std::size_t i = 0U;
  while (i < norm.size()) {
    while (i < norm.size() && norm[i] == ' ') {
      ++i;
    }
    const std::size_t start = i;
    while (i < norm.size() && norm[i] != ' ') {
      ++i;
    }
    if (i > start) {
      words.emplace_back(norm.substr(start, i - start));
    }
  }
  return words;
}

// Bilingual EN + IT spoken number parser for slide numbers (1..199).
// Includes common Whisper ASR homophones ONLY used right after explicit slide/page jump prefixes.
int parse_number_token(std::string_view w) {
  if (!w.empty() && std::all_of(w.begin(), w.end(),
                                [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
    try {
      return std::stoi(std::string(w));
    } catch (...) {
      return -1;
    }
  }
  static const std::unordered_map<std::string_view, int> kNumMap = {
      {"one", 1},      {"won", 1},       {"first", 1},      {"two", 2},       {"to", 2},
      {"too", 2},      {"second", 2},    {"three", 3},      {"tree", 3},      {"third", 3},
      {"four", 4},     {"for", 4},       {"fore", 4},       {"fourth", 4},    {"five", 5},
      {"fifth", 5},    {"six", 6},       {"seven", 7},      {"eight", 8},     {"ate", 8},
      {"nine", 9},     {"ten", 10},      {"eleven", 11},    {"twelve", 12},   {"thirteen", 13},
      {"fourteen", 14},{"fifteen", 15},  {"sixteen", 16},   {"seventeen", 17},{"eighteen", 18},
      {"nineteen", 19},{"twenty", 20},   {"thirty", 30},    {"forty", 40},    {"fifty", 50},
      {"sixty", 60},   {"seventy", 70},  {"eighty", 80},    {"ninety", 90},   {"uno", 1},
      {"una", 1},      {"prima", 1},     {"due", 2},        {"seconda", 2},   {"tre", 3},
      {"terza", 3},    {"quattro", 4},   {"quarta", 4},     {"cinque", 5},    {"sei", 6},
      {"sette", 7},    {"otto", 8},      {"nove", 9},       {"dieci", 10},    {"undici", 11},
      {"dodici", 12},  {"tredici", 13},  {"quattordici", 14},{"quindici", 15},{"sedici", 16},
      {"diciassette", 17},{"diciotto", 18},{"diciannove", 19},{"venti", 20},   {"ventuno", 21},
      {"ventidue", 22},{"ventitre", 23}, {"ventiquattro", 24},{"venticinque", 25},
      {"ventisei", 26},{"ventisette", 27},{"ventotto", 28}, {"ventinove", 29},{"trenta", 30},
      {"quaranta", 40},{"cinquanta", 50},
  };
  const auto it = kNumMap.find(w);
  return (it != kNumMap.end()) ? it->second : -1;
}

int extract_leading_slide_number(const std::vector<std::string>& words) {
  std::size_t idx = 0U;
  while (idx < words.size() &&
         (words[idx] == "slide" || words[idx] == "page" || words[idx] == "pagina" ||
          words[idx] == "number" || words[idx] == "numero" || words[idx] == "n" ||
          words[idx] == "the")) {
    ++idx;
  }
  if (idx >= words.size()) {
    return -1;
  }
  const int v0 = parse_number_token(words[idx]);
  if (v0 <= 0) {
    return -1;
  }
  if (idx + 1U < words.size() && v0 >= 20 && (v0 % 10 == 0)) {
    const int v1 = parse_number_token(words[idx + 1U]);
    if (v1 >= 1 && v1 <= 9) {
      return v0 + v1;
    }
  }
  return v0;
}

bool contains_whole_phrase(std::string_view haystack, std::string_view needle) {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  std::size_t pos = haystack.find(needle);
  while (pos != std::string_view::npos) {
    const bool left_ok = (pos == 0U) || (haystack[pos - 1U] == ' ');
    const std::size_t end = pos + needle.size();
    const bool right_ok = (end == haystack.size()) || (haystack[end] == ' ');
    if (left_ok && right_ok) {
      return true;
    }
    pos = haystack.find(needle, pos + 1U);
  }
  return false;
}

bool is_stopword(std::string_view w) {
  if (w.size() <= 1U) {
    return true;
  }
  static const std::unordered_set<std::string_view> kStops = {
      "the",  "to",   "of",   "in",    "on",    "at",    "for",  "and",  "or",   "with",
      "this", "that", "slide","page",  "chart", "graph", "di",   "del",  "della","dello",
      "dei",  "degli","delle","al",    "alla",  "allo",  "all",  "sul",  "sulla","su",
      "il",   "lo",   "la",   "le",    "gli",   "un",    "una",  "con",  "per",  "nel",
      "nella","grafico","pagina","quella","questo","questa","unattimo","attimo",
  };
  return kStops.contains(w);
}

std::vector<std::string> filter_content_tokens(std::string_view norm) {
  std::vector<std::string> out;
  for (const std::string& w : split_words(norm)) {
    if (!is_stopword(w)) {
      out.push_back(w);
    }
  }
  return out;
}

std::string keep_tail_words(std::string_view norm, std::size_t max_words) {
  const auto words = split_words(norm);
  if (words.size() <= max_words) {
    return std::string(norm);
  }
  std::string out;
  for (std::size_t i = words.size() - max_words; i < words.size(); ++i) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out += words[i];
  }
  return out;
}

bool match_jump_prefix(std::string_view norm, std::string_view& remainder_out,
                       bool& numeric_only_out) {
  numeric_only_out = false;
  // Ordered longest-first so "go back to page" matches before "back to".
  static constexpr std::array<std::string_view, 34> kJumpPrefixes = {
      "go back to slide",   "go back to page",     "torna alla slide",   "torna alla pagina",
      "torna a pagina",     "vai alla slide",      "vai alla pagina",    "vai a pagina",
      "salta alla slide",   "salta alla pagina",   "andiamo alla slide", "andiamo alla pagina",
      "jump to slide",      "jump to page",        "go to slide",        "go to page",
      "back to slide",      "back to page",        "skip to slide",      "skip to page",
      "open slide",         "open page",           "go back to",         "jump back to",
      "return to",          "jump to",             "back to",            "skip to",
      "go to",              "torniamo all",        "torniamo alla",      "torniamo al",
      "torniamo sul",       "torniamo sulla",
  };
  for (const std::string_view pref : kJumpPrefixes) {
    const std::size_t pos = norm.rfind(pref);
    if (pos == std::string_view::npos) {
      continue;
    }
    const bool left_ok = (pos == 0U) || (norm[pos - 1U] == ' ');
    const std::size_t after = pos + pref.size();
    const bool right_ok = (after == norm.size()) || (norm[after] == ' ');
    if (left_ok && right_ok && after < norm.size()) {
      std::size_t rem_start = after;
      while (rem_start < norm.size() && norm[rem_start] == ' ') {
        ++rem_start;
      }
      if (rem_start < norm.size()) {
        remainder_out = norm.substr(rem_start);
        return true;
      }
    }
  }
  // Short IT navigation verb forms (allow topic or numeric jump)
  static constexpr std::array<std::string_view, 6> kShortVerbPrefixes = {
      "torniamo a", "andiamo alle", "andiamo al", "andiamo alla", "vai alle", "vai al",
  };
  for (const std::string_view pref : kShortVerbPrefixes) {
    const std::size_t pos = norm.rfind(pref);
    if (pos == std::string_view::npos) {
      continue;
    }
    const bool left_ok = (pos == 0U) || (norm[pos - 1U] == ' ');
    const std::size_t after = pos + pref.size();
    if (left_ok && after + 1U < norm.size() && norm[after] == ' ') {
      remainder_out = norm.substr(after + 1U);
      return true;
    }
  }
  // Bare "page N" / "pagina N" / "slide N" -> ONLY allow numeric jump (never false-trigger topic!)
  static constexpr std::array<std::string_view, 3> kNumericOnlyPrefixes = {
      "pagina", "page", "slide",
  };
  for (const std::string_view pref : kNumericOnlyPrefixes) {
    const std::size_t pos = norm.rfind(pref);
    if (pos == std::string_view::npos) {
      continue;
    }
    const bool left_ok = (pos == 0U) || (norm[pos - 1U] == ' ');
    const std::size_t after = pos + pref.size();
    if (left_ok && after + 1U < norm.size() && norm[after] == ' ') {
      remainder_out = norm.substr(after + 1U);
      numeric_only_out = true;
      return true;
    }
  }
  return false;
}

} // namespace

SlideNavigator::SlideNavigator(SlideNavigatorConfig config) : config_(config) {}

void SlideNavigator::index_deck(const std::vector<SlideNavSummary>& slides) {
  slides_.clear();
  slides_.reserve(slides.size());
  for (const SlideNavSummary& s : slides) {
    IndexedSlide idx;
    idx.id = s.id;
    idx.norm_title = normalize_ascii_lower(s.title);
    idx.title_tokens = filter_content_tokens(idx.norm_title);
    idx.target_count = s.target_count;
    idx.final_target_id = s.final_target_id;
    for (const std::string& kw : s.keywords) {
      for (std::string& tok : filter_content_tokens(normalize_ascii_lower(kw))) {
        if (std::find(idx.keyword_tokens.begin(), idx.keyword_tokens.end(), tok) ==
            idx.keyword_tokens.end()) {
          idx.keyword_tokens.push_back(std::move(tok));
        }
      }
    }
    slides_.push_back(std::move(idx));
  }
  current_slide_idx_ = 0U;
  visited_targets_.clear();
  armed_for_next_ = false;
}

void SlideNavigator::on_slide_entered(std::size_t slide_index, std::int64_t now_ms) {
  if (slides_.empty()) {
    current_slide_idx_ = 0U;
    armed_for_next_ = false;
    return;
  }
  current_slide_idx_ = std::min(slide_index, slides_.size() - 1U);
  slide_entered_ms_ = now_ms;
  visited_targets_.clear();
  armed_for_next_ = false;
  pending_kind_ = NavigationKind::kNone;
  pending_target_idx_ = 0U;
  pending_reason_.clear();
  pending_first_ms_ = 0;
}

NavigationDecision SlideNavigator::poll_pending(std::int64_t now_ms) {
  if (!auto_advance_enabled_ || pending_kind_ == NavigationKind::kNone || slides_.size() <= 1U) {
    return {};
  }
  if ((now_ms - last_nav_ms_) < config_.cooldown_ms) {
    return {};
  }
  if ((now_ms - pending_first_ms_) < config_.partial_confirm_ms) {
    return {};
  }
  NavigationDecision out{pending_kind_, pending_target_idx_, pending_reason_};
  pending_kind_ = NavigationKind::kNone;
  pending_reason_.clear();
  last_nav_ms_ = now_ms;
  return out;
}

void SlideNavigator::on_target_visited(std::string_view target_id) {
  if (slides_.empty() || target_id.empty()) {
    return;
  }
  visited_targets_.emplace(target_id);
  const IndexedSlide& cur = slides_[current_slide_idx_];
  if (cur.target_count == 0U) {
    return;
  }
  if ((!cur.final_target_id.empty() && target_id == cur.final_target_id) ||
      visited_targets_.size() >= cur.target_count) {
    armed_for_next_ = true;
  }
}

bool SlideNavigator::is_armed_for_next(std::int64_t now_ms) const noexcept {
  if (slides_.empty() || current_slide_idx_ + 1U >= slides_.size()) {
    return false;
  }
  const IndexedSlide& cur = slides_[current_slide_idx_];
  if (cur.target_count == 0U) {
    return (now_ms - slide_entered_ms_) >= config_.zero_target_dwell_ms;
  }
  return armed_for_next_;
}

NavigationDecision SlideNavigator::evaluate_utterance(std::string_view utterance, bool is_stable,
                                                      std::int64_t now_ms) {
  if (!auto_advance_enabled_ || slides_.size() <= 1U) {
    return {};
  }
  if ((now_ms - last_nav_ms_) < config_.cooldown_ms) {
    return {};
  }

  const std::string full_norm = normalize_ascii_lower(utterance);
  if (full_norm.empty()) {
    return {};
  }
  // Inspect the tail 10 words so continuous speech / Apple Speech session transcripts stay responsive.
  const std::string norm = keep_tail_words(full_norm, 10U);

  // Negation / deferral guard for slide navigation (e.g. "don't go to the next slide yet",
  // "non andiamo ancora alla prossima slide", "prima di passare alla prossima slide").
  // Stops at adversative pivots ("ma", "pero", "invece", "but", "instead") so
  // "non guardate questo ma andiamo alla prossima slide" still advances cleanly!
  {
    const auto nav_words = split_words(norm);
    std::size_t clause_start = nav_words.size();
    while (clause_start > 0U) {
      const std::string_view w = nav_words[clause_start - 1U];
      if (w == "ma" || w == "pero" || w == "invece" || w == "but" || w == "however" ||
          w == "instead") {
        break;
      }
      --clause_start;
    }
    std::string active_clause;
    for (std::size_t wi = clause_start; wi < nav_words.size(); ++wi) {
      if (!active_clause.empty()) {
        active_clause.push_back(' ');
      }
      active_clause += nav_words[wi];
    }
    static constexpr std::array<std::string_view, 27> kNavNegations = {
        "non andiamo",   "non passare",   "non passiamo",   "non saltiamo",  "non torniamo",
        "non ancora",    "non ora",       "non adesso",     "prima di andare","prima di passare",
        "don t skip",    "dont skip",     "do not skip",    "don t go",      "dont go",
        "do not go",     "don t move",    "dont move",      "do not move",   "don t jump",
        "dont jump",     "do not jump",   "not yet",        "not now",       "before going",
        "before moving", "before jumping",
    };
    for (const std::string_view neg : kNavNegations) {
      if (contains_whole_phrase(active_clause, neg)) {
        pending_kind_ = NavigationKind::kNone;
        return {};
      }
    }
  }

  auto commit_or_hold = [&](NavigationDecision cand) -> NavigationDecision {
    if (cand.kind == NavigationKind::kNone) {
      pending_kind_ = NavigationKind::kNone;
      return {};
    }
    if (is_stable) {
      pending_kind_ = NavigationKind::kNone;
      last_nav_ms_ = now_ms;
      return cand;
    }
    // Streaming partial token (e.g. noisy mic preventing 560ms silence pause, or AppleSpeechAsr):
    // confirm once the exact same navigation decision holds steady for >= partial_confirm_ms (320ms),
    // preventing premature "slide 1" jumps while the speaker is saying "slide 14".
    if (cand.kind == pending_kind_ && cand.target_slide_index == pending_target_idx_) {
      if ((now_ms - pending_first_ms_) >= config_.partial_confirm_ms) {
        pending_kind_ = NavigationKind::kNone;
        last_nav_ms_ = now_ms;
        return cand;
      }
    } else {
      pending_kind_ = cand.kind;
      pending_target_idx_ = cand.target_slide_index;
      pending_reason_ = cand.reason;
      pending_first_ms_ = now_ms;
    }
    return {};
  };

  // 1. Q&A Random-Access Jump (requires explicit navigation prefix -> 0% false mid-talk jumps)
  std::string_view jump_rem;
  bool numeric_only = false;
  if (match_jump_prefix(norm, jump_rem, numeric_only)) {
    const auto rem_words = split_words(jump_rem);
    const int slide_num = extract_leading_slide_number(rem_words);
    if (slide_num >= 1) {
      // Never fall through to topic jump when the user explicitly spoke a slide number!
      if (static_cast<std::size_t>(slide_num) <= slides_.size()) {
        const std::size_t target_idx = static_cast<std::size_t>(slide_num - 1);
        if (target_idx != current_slide_idx_) {
          return commit_or_hold({NavigationKind::kJumpToSlide, target_idx,
                                 "voice_jump_number:" + std::to_string(slide_num)});
        }
      }
      pending_kind_ = NavigationKind::kNone;
      return {};
    }
    if (numeric_only) {
      // Bare "page ..." / "slide ..." without a number must NOT trigger topic jump!
      pending_kind_ = NavigationKind::kNone;
      return {};
    }

    // Topic jump across the full deck (title weighted 1.0, keywords weighted 0.75)
    const auto query_tokens = filter_content_tokens(jump_rem);
    if (!query_tokens.empty()) {
      float best_score = 0.0F;
      std::size_t best_idx = current_slide_idx_;
      for (std::size_t i = 0U; i < slides_.size(); ++i) {
        if (i == current_slide_idx_) {
          continue;
        }
        const IndexedSlide& cand = slides_[i];
        float matched_weight = 0.0F;
        for (const std::string& qt : query_tokens) {
          bool in_title = false;
          for (const std::string& tt : cand.title_tokens) {
            if (tt == qt || (qt.size() >= 4U && tt.size() >= 4U &&
                             (tt.starts_with(qt) || qt.starts_with(tt)))) {
              in_title = true;
              break;
            }
          }
          if (in_title) {
            matched_weight += 1.0F;
            continue;
          }
          bool in_kw = false;
          for (const std::string& kt : cand.keyword_tokens) {
            if (kt == qt || (qt.size() >= 4U && kt.size() >= 4U &&
                             (kt.starts_with(qt) || qt.starts_with(kt)))) {
              in_kw = true;
              break;
            }
          }
          if (in_kw) {
            matched_weight += 0.75F;
          }
        }
        const float score = matched_weight / static_cast<float>(query_tokens.size());
        if (score > best_score) {
          best_score = score;
          best_idx = i;
        }
      }
      if (best_score >= 0.50F && best_idx != current_slide_idx_) {
        return commit_or_hold({NavigationKind::kJumpToSlide, best_idx, "voice_jump_topic"});
      }
    }
  }

  // 2. Voice Undo / Previous Slide (always allowed if not on slide 0)
  static constexpr std::array<std::string_view, 7> kPrevPhrases = {
      "previous slide", "go back",           "slide precedente", "torna indietro",
      "indietro",       "torna alla prima",  "back one slide",
  };
  if (current_slide_idx_ > 0U) {
    for (const std::string_view p : kPrevPhrases) {
      if (p == "indietro") {
        // Require explicit multi-word context for bare "indietro" so normal speech never misfires.
        continue;
      }
      if (contains_whole_phrase(norm, p)) {
        const std::size_t dst = (p == "torna alla prima") ? 0U : (current_slide_idx_ - 1U);
        return commit_or_hold({NavigationKind::kPrevious, dst, "voice_previous"});
      }
    }
  }

  // 3. Time-Crunch Bypass (advances even BEFORE slide targets are finished!)
  static constexpr std::array<std::string_view, 9> kForceNextPhrases = {
      "next slide",        "prossima slide",       "slide successiva",
      "skip this slide",   "skip this",            "saltiamo questa",
      "saltiamo avanti",   "andiamo direttamente", "moving directly on",
  };
  if (current_slide_idx_ + 1U < slides_.size()) {
    for (const std::string_view p : kForceNextPhrases) {
      if (contains_whole_phrase(norm, p)) {
        return commit_or_hold(
            {NavigationKind::kNext, current_slide_idx_ + 1U, "voice_time_crunch_next"});
      }
    }
  }

  // 4. Natural End-of-Slide Bridge (ONLY when ARMED_FOR_NEXT -> 100% digression-safe!)
  static constexpr std::array<std::string_view, 16> kBridgePhrases = {
      "moving on",          "let s move on",      "lets move on",        "now let s see",
      "now lets see",       "now let s look",     "with that said",      "that brings us to",
      "andiamo avanti",     "passiamo avanti",    "passiamo oltre",      "detto questo vediamo",
      "detto questo passiamo", "ora vediamo",     "ora passiamo",        "quindi passiamo",
  };
  if (is_armed_for_next(now_ms) && current_slide_idx_ + 1U < slides_.size()) {
    for (const std::string_view p : kBridgePhrases) {
      if (contains_whole_phrase(norm, p)) {
        return commit_or_hold(
            {NavigationKind::kNext, current_slide_idx_ + 1U, "voice_end_of_slide_bridge"});
      }
    }
  }

  pending_kind_ = NavigationKind::kNone;
  return {};
}

} // namespace deckavox::state
