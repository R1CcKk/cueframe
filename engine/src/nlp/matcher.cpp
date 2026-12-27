#include "deckavox/nlp/matcher.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <optional>

namespace deckavox::nlp {

namespace {

std::vector<std::string> split_words(std::string_view normalized) {
  std::vector<std::string> words;
  std::size_t start = 0U;
  while (start < normalized.size()) {
    const std::size_t space = normalized.find(' ', start);
    if (space == std::string_view::npos) {
      words.emplace_back(normalized.substr(start));
      break;
    }
    if (space > start) {
      words.emplace_back(normalized.substr(start, space - start));
    }
    start = space + 1U;
  }
  return words;
}

std::optional<int> lookup_number_word(std::string_view w) noexcept {
  struct Entry {
    std::string_view word;
    int value;
  };
  static constexpr Entry kTable[] = {
      {"zero", 0},         {"one", 1},          {"uno", 1},          {"una", 1},
      {"two", 2},          {"due", 2},          {"three", 3},        {"tre", 3},
      {"four", 4},         {"quattro", 4},      {"five", 5},         {"cinque", 5},
      {"six", 6},          {"sei", 6},          {"seven", 7},        {"sette", 7},
      {"eight", 8},        {"otto", 8},         {"nine", 9},         {"nove", 9},
      {"ten", 10},         {"dieci", 10},       {"eleven", 11},      {"undici", 11},
      {"twelve", 12},      {"dodici", 12},      {"thirteen", 13},    {"tredici", 13},
      {"fourteen", 14},    {"quattordici", 14}, {"fifteen", 15},     {"quindici", 15},
      {"sixteen", 16},     {"sedici", 16},      {"seventeen", 17},   {"diciassette", 17},
      {"eighteen", 18},    {"diciotto", 18},    {"nineteen", 19},    {"diciannove", 19},
      {"twenty", 20},      {"venti", 20},       {"thirty", 30},      {"trenta", 30},
      {"forty", 40},       {"quaranta", 40},    {"fifty", 50},       {"cinquanta", 50},
      {"sixty", 60},       {"sessanta", 60},    {"seventy", 70},     {"settanta", 70},
      {"eighty", 80},      {"ottanta", 80},     {"ninety", 90},      {"novanta", 90},
      {"ventiquattro", 24},{"trentadue", 32},   {"quarantotto", 48}, {"sessantaquattro", 64},
      {"cento", 100},      {"centoventotto", 128}, {"duecentocinquantasei", 256},
      {"cinquecentododici", 512}, {"mille", 1000}, {"milleventiquattro", 1024},
  };
  for (const auto& e : kTable) {
    if (e.word == w) {
      return e.value;
    }
  }
  return std::nullopt;
}

bool is_scale_word(std::string_view w, int& scale_out) noexcept {
  if (w == "hundred") {
    scale_out = 100;
    return true;
  }
  if (w == "thousand") {
    scale_out = 1000;
    return true;
  }
  return false;
}

// Canonicalizes spoken English/Italian numbers ("sixteen", "sixty four", "one hundred twenty eight",
// "sessantaquattro") into digits ("16", "64", "128") so live ASR digit formatting always matches.
std::string canonicalize_spoken_numbers(std::string_view basic_norm) {
  const std::vector<std::string> tokens = split_words(basic_norm);
  if (tokens.empty()) {
    return {};
  }

  std::string out;
  out.reserve(basic_norm.size());
  auto append_tok = [&](std::string_view t) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(t);
  };

  std::size_t i = 0U;
  while (i < tokens.size()) {
    int scale = 0;
    const auto v0 = lookup_number_word(tokens[i]);
    const bool s0 = is_scale_word(tokens[i], scale);
    if (!v0.has_value() && !s0) {
      append_tok(tokens[i]);
      ++i;
      continue;
    }

    int total = 0;
    int current = 0;
    std::size_t j = i;
    while (j < tokens.size()) {
      const std::string_view w = tokens[j];
      int sc = 0;
      if (const auto val = lookup_number_word(w); val.has_value()) {
        current += *val;
        ++j;
      } else if (is_scale_word(w, sc)) {
        current = (current == 0 ? 1 : current) * sc;
        if (sc >= 1000) {
          total += current;
          current = 0;
        }
        ++j;
      } else if ((w == "and" || w == "e") && (j + 1U) < tokens.size() &&
                 (lookup_number_word(tokens[j + 1U]).has_value() ||
                  is_scale_word(tokens[j + 1U], sc))) {
        ++j;
      } else {
        break;
      }
    }
    append_tok(std::to_string(total + current));
    i = j;
  }
  return out;
}

char fold_latin1_utf8(unsigned char b1) noexcept {
  if ((b1 >= 0x80U && b1 <= 0x85U) || (b1 >= 0xA0U && b1 <= 0xA5U)) {
    return 'a';
  }
  if ((b1 >= 0x88U && b1 <= 0x8BU) || (b1 >= 0xA8U && b1 <= 0xABU)) {
    return 'e';
  }
  if ((b1 >= 0x8CU && b1 <= 0x8FU) || (b1 >= 0xACU && b1 <= 0xAFU)) {
    return 'i';
  }
  if ((b1 >= 0x92U && b1 <= 0x96U) || (b1 >= 0xB2U && b1 <= 0xB6U)) {
    return 'o';
  }
  if ((b1 >= 0x99U && b1 <= 0x9CU) || (b1 >= 0xB9U && b1 <= 0xBCU)) {
    return 'u';
  }
  if (b1 == 0x87U || b1 == 0xA7U) {
    return 'c';
  }
  if (b1 == 0x91U || b1 == 0xB1U) {
    return 'n';
  }
  return '\0';
}

std::string normalize_text(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_space = true;
  for (std::size_t i = 0U; i < raw.size(); ++i) {
    const auto uch = static_cast<unsigned char>(raw[i]);
    if (uch == 0xC3U && (i + 1U) < raw.size()) {
      const char folded = fold_latin1_utf8(static_cast<unsigned char>(raw[i + 1U]));
      if (folded != '\0') {
        out.push_back(folded);
        prev_space = false;
        ++i;
        continue;
      }
    }
    if (std::isalnum(uch) != 0) {
      out.push_back(static_cast<char>(std::tolower(uch)));
      prev_space = false;
    } else if (!prev_space) {
      out.push_back(' ');
      prev_space = true;
    }
  }
  if (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return canonicalize_spoken_numbers(out);
}

bool is_clause_pivot_word(std::string_view w) noexcept {
  static constexpr std::array<std::string_view, 10> kPivots = {
      "ma", "pero", "invece", "bensi", "piuttosto", "but", "however", "instead", "rather", "actually",
  };
  for (const std::string_view p : kPivots) {
    if (w == p) {
      return true;
    }
  }
  return false;
}

bool contains_whole_phrase(std::string_view haystack, std::string_view needle) noexcept {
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

std::string join_word_range(const std::vector<std::string>& words, std::size_t begin,
                            std::size_t end) {
  std::string out;
  for (std::size_t i = begin; i < end && i < words.size(); ++i) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out += words[i];
  }
  return out;
}

bool has_pre_negation_or_deferral(std::string_view pre_clause) noexcept {
  if (pre_clause.empty()) {
    return false;
  }
  static constexpr std::array<std::string_view, 77> kPreCues = {
      // Italian negation & deferral
      "non guardate",    "non guardare",     "non guardiamo",    "non focalizzatevi",
      "non focalizziamoci", "non soffermatevi", "non soffermiamoci", "non parliamo",
      "non vediamo",     "non considerate",  "non considerare",  "non ancora",
      "non ora",         "non adesso",       "non subito",       "ignorate",
      "ignora",          "ignoriamo",        "lasciate stare",   "lascia stare",
      "lasciamo stare",  "lasciamo perdere", "lasciate perdere", "tralasciamo",
      "tralasciate",     "saltiamo",         "salta",            "saltate",
      "vedremo dopo",    "vedremo tra poco", "vedremo piu tardi","dopo vediamo",
      "tra poco vediamo","piu tardi vediamo","ci torniamo dopo", "ne parliamo dopo",
      "prima di",        "senza guardare",   "a parte",
      // English negation & deferral
      "don t look",      "dont look",        "do not look",      "don t focus",
      "dont focus",      "do not focus",     "don t worry",      "dont worry",
      "do not worry",    "don t mind",       "dont mind",        "don t read",
      "dont read",       "don t jump",       "dont jump",        "don t go",
      "dont go",         "don t zoom",       "dont zoom",        "not yet",
      "not now",         "not right now",    "ignore",           "ignoring",
      "skip",            "skipping",         "leave aside",      "leave out",
      "forget about",    "set aside",        "hold off",         "aside from",
      "apart from",      "without looking",  "before we look",   "before looking",
      "later",           "come back to",
  };
  for (const std::string_view cue : kPreCues) {
    if (contains_whole_phrase(pre_clause, cue)) {
      return true;
    }
  }
  return false;
}

bool has_post_negation_or_deferral(std::string_view post_clause) noexcept {
  if (post_clause.empty()) {
    return false;
  }
  static constexpr std::array<std::string_view, 18> kPostCues = {
      // Italian
      "dopo", "piu tardi", "tra poco", "fra poco", "non ancora", "non ora", "non adesso",
      "per ora no", "lo saltiamo", "la saltiamo",
      // English
      "later", "not yet", "not now", "in a moment", "in a second", "in a minute", "afterwards",
      "yet",
  };
  for (const std::string_view cue : kPostCues) {
    if (contains_whole_phrase(post_clause, cue)) {
      return true;
    }
  }
  return false;
}

// Clause-aware negation & deferral guard around a matched lexical span [start_word, end_word).
// Respects adversative pivots ("ma", "però", "invece", "but", "instead") so
// "non guardate CoreAudio, ma guardate Metal GPU" blocks CoreAudio while triggering Metal GPU!
bool is_span_negated_or_deferred(const std::vector<std::string>& words, std::size_t start_word,
                                 std::size_t end_word) {
  const std::size_t pre_limit = (start_word > 6U) ? (start_word - 6U) : 0U;
  std::size_t clause_start = start_word;
  while (clause_start > pre_limit) {
    if (is_clause_pivot_word(words[clause_start - 1U])) {
      break;
    }
    --clause_start;
  }
  const std::string pre = join_word_range(words, clause_start, start_word);
  if (has_pre_negation_or_deferral(pre)) {
    return true;
  }

  const std::size_t post_limit = std::min(words.size(), end_word + 4U);
  std::size_t clause_end = end_word;
  while (clause_end < post_limit) {
    if (is_clause_pivot_word(words[clause_end])) {
      break;
    }
    ++clause_end;
  }
  const std::string post = join_word_range(words, end_word, clause_end);
  return has_post_negation_or_deferral(post);
}

bool is_trailing_clause_negated(const std::vector<std::string>& words) {
  if (words.empty()) {
    return false;
  }
  std::size_t clause_start = words.size();
  while (clause_start > 0U) {
    if (is_clause_pivot_word(words[clause_start - 1U])) {
      break;
    }
    --clause_start;
  }
  const std::string tail = join_word_range(words, clause_start, words.size());
  return has_pre_negation_or_deferral(tail) || has_post_negation_or_deferral(tail);
}

std::uint64_t fnv1a_64(std::string_view token) noexcept {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const char c : token) {
    hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
    hash *= 1099511628211ULL;
  }
  return hash;
}

std::string strip_spaces(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    if (c != ' ') {
      out.push_back(c);
    }
  }
  return out;
}

bool is_ascii_vowel(char c) noexcept {
  return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y';
}

// Encodes compact lowercase alphanumeric text into a pronunciation-invariant consonant/digit
// skeleton ("throughput" -> "trpt", "trueput" -> "trpt", "gemm" -> "jm", "jam" -> "jm",
// "nvlink" -> "nvlnk", "envylink" -> "nvlnk", "syncthreads" -> "snktrds", "sinkthreads" -> "snktrds").
std::string build_phonetic_skeleton_compact(std::string_view compact) {
  std::string skel;
  skel.reserve(compact.size());
  auto push_dedup = [&](char sym) {
    if (skel.empty() || skel.back() != sym) {
      skel.push_back(sym);
    }
  };

  for (std::size_t i = 0U; i < compact.size(); ++i) {
    const char c = compact[i];
    const char next = (i + 1U < compact.size()) ? compact[i + 1U] : '\0';

    if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
      skel.push_back(c);
      continue;
    }
    if (is_ascii_vowel(c) || c == 'h') {
      continue;
    }
    if (c == 't' && next == 'h') {
      push_dedup('t');
      ++i;
      continue;
    }
    if (c == 'p' && next == 'h') {
      push_dedup('f');
      ++i;
      continue;
    }
    if (c == 'g' && next == 'h') {
      // Silent 'gh' after vowels ("through", "high", "weight"); initial "ghost" -> 'k'
      if (i == 0U) {
        push_dedup('k');
      }
      ++i;
      continue;
    }
    if (c == 'c' && next == 'k') {
      push_dedup('k');
      ++i;
      continue;
    }
    if (c == 'c') {
      push_dedup((next == 'e' || next == 'i' || next == 'y') ? 's' : 'k');
      continue;
    }
    if (c == 'g') {
      push_dedup((next == 'e' || next == 'i' || next == 'y') ? 'j' : 'k');
      continue;
    }
    if (c == 'q') {
      push_dedup('k');
      continue;
    }
    if (c == 'z') {
      push_dedup('s');
      continue;
    }
    if (c == 'w') {
      push_dedup('v');
      continue;
    }
    if (c == 'x') {
      push_dedup('k');
      push_dedup('s');
      continue;
    }
    push_dedup(c);
  }
  return skel;
}

bool phonetic_trig_matches(std::string_view phonetic_cand, std::string_view phonetic_trig,
                           std::size_t raw_cand_len, std::size_t raw_trig_len, float& best_inout) {
  if (phonetic_cand.empty() || phonetic_trig.empty()) {
    return false;
  }
  if (phonetic_trig.size() >= 4U) {
    if (phonetic_cand == phonetic_trig) {
      best_inout = std::max(best_inout, 0.92F);
      return true;
    }
    const float p_sim = normalized_edit_similarity(phonetic_cand, phonetic_trig);
    if (p_sim >= 0.85F) {
      best_inout = std::max(best_inout, p_sim * 0.92F);
      return true;
    }
    return false;
  }
  // Short 2-3 consonant technical terms ("gemm" -> "jm" == "jam" -> "jm"): require exact phonetic
  // match and raw length within +-1 char to prevent false alarms on unrelated words.
  if (phonetic_trig.size() >= 2U && raw_trig_len >= 3U && phonetic_cand == phonetic_trig) {
    const std::size_t diff =
        (raw_cand_len > raw_trig_len) ? (raw_cand_len - raw_trig_len) : (raw_trig_len - raw_cand_len);
    if (diff <= 1U) {
      best_inout = std::max(best_inout, 0.90F);
      return true;
    }
  }
  return false;
}

// Extracts contiguous digit sequences ("8 threads" -> {"8"}, "l2 cache" -> {"2"}).
// Fuzzy/phonetic matching must NEVER confuse distinct numbers ("8 threads" != "28 threads",
// "16 gpus" != "128 gpus", "l1 cache" != "l2 cache").
std::vector<std::string> extract_digit_runs(std::string_view sv) {
  std::vector<std::string> nums;
  std::string cur;
  for (const char c : sv) {
    if (c >= '0' && c <= '9') {
      cur.push_back(c);
    } else if (!cur.empty()) {
      nums.push_back(std::move(cur));
      cur.clear();
    }
  }
  if (!cur.empty()) {
    nums.push_back(std::move(cur));
  }
  return nums;
}

struct LexicalMatch {
  float score{0.0F};
  std::size_t start_word{0U};
  std::size_t end_word{0U}; // exclusive
};

LexicalMatch best_phrase_lexical_score(std::string_view normalized_window,
                                       const std::vector<std::string>& window_words,
                                       std::string_view normalized_trigger,
                                       std::string_view phonetic_trigger) {
  LexicalMatch best;
  if (normalized_trigger.empty() || normalized_window.empty() || window_words.empty()) {
    return best;
  }

  const std::vector<std::string> trig_words = split_words(normalized_trigger);
  const std::size_t span_len = trig_words.size();
  if (span_len == 0U) {
    return best;
  }

  const std::string compact_trigger = strip_spaces(normalized_trigger);
  const std::vector<std::string> trig_nums = extract_digit_runs(normalized_trigger);

  auto record = [&](float score, std::size_t start_w, std::size_t end_w) {
    if (score > best.score + 1e-4F ||
        (std::fabs(score - best.score) <= 1e-4F && end_w > best.end_word)) {
      best.score = score;
      best.start_word = start_w;
      best.end_word = end_w;
    }
  };

  // Check spans from max(1, span_len - 1) up to (span_len + 2) so both split words ("true put"
  // for "throughput") and merged words ("allreduce" for "all reduce") match orthographically and
  // phonetically, while recording the most recent matching word span [start_word, end_word).
  const std::size_t min_k =
      std::min((span_len > 1U) ? (span_len - 1U) : 1U, window_words.size());
  const std::size_t max_k = std::min(span_len + 2U, window_words.size());

  for (std::size_t k = min_k; k <= max_k; ++k) {
    if (k == 0U) {
      continue;
    }
    for (std::size_t i = 0U; i + k <= window_words.size(); ++i) {
      std::string candidate;
      std::string compact_candidate;
      for (std::size_t j = 0U; j < k; ++j) {
        if (j > 0U) {
          candidate.push_back(' ');
        }
        candidate += window_words[i + j];
        compact_candidate += window_words[i + j];
      }

      // Strict numeric integrity guard: if the trigger contains numbers (or candidate does),
      // never allow fuzzy edit distance or phonetic matching to confuse different numbers
      // (e.g. "8 threads" vs "28 threads", "l1 cache" vs "l2 cache", "16 gpus" vs "64 gpus").
      const std::vector<std::string> cand_nums = extract_digit_runs(candidate);
      if ((!trig_nums.empty() || !cand_nums.empty()) && cand_nums != trig_nums) {
        continue;
      }

      float span_score = 0.0F;
      if (k == span_len) {
        if (candidate == normalized_trigger) {
          span_score = 1.0F;
        } else {
          span_score = std::max(span_score, normalized_edit_similarity(candidate, normalized_trigger));
        }
      }
      if (span_score < 1.0F && compact_trigger.size() >= 3U) {
        if (compact_candidate == compact_trigger) {
          span_score = 1.0F;
        } else {
          span_score =
              std::max(span_score, normalized_edit_similarity(compact_candidate, compact_trigger));
          // Phonetic accent-invariant matching ("true put" == "throughput", "jam" == "gemm",
          // "envy link" == "nvlink", "infinite band" ~= "infiniband").
          if (!phonetic_trigger.empty()) {
            const std::string phonetic_cand = build_phonetic_skeleton_compact(compact_candidate);
            (void)phonetic_trig_matches(phonetic_cand, phonetic_trigger, compact_candidate.size(),
                                        compact_trigger.size(), span_score);
          }
        }
      }
      if (span_score > 0.0F) {
        record(span_score, i, i + k);
      }
    }
  }

  return best;
}

} // namespace

float normalized_edit_similarity(std::string_view a, std::string_view b) {
  if (a.empty() && b.empty()) {
    return 1.0F;
  }
  if (a.empty() || b.empty()) {
    return 0.0F;
  }

  const std::size_t m = a.size();
  const std::size_t n = b.size();
  std::vector<std::size_t> prev(n + 1U);
  std::vector<std::size_t> curr(n + 1U);
  std::vector<std::size_t> prev_prev(n + 1U);

  for (std::size_t j = 0U; j <= n; ++j) {
    prev[j] = j;
  }

  for (std::size_t i = 1U; i <= m; ++i) {
    curr[0] = i;
    for (std::size_t j = 1U; j <= n; ++j) {
      const std::size_t cost = (a[i - 1U] == b[j - 1U]) ? 0U : 1U;
      std::size_t best = std::min({prev[j] + 1U, curr[j - 1U] + 1U, prev[j - 1U] + cost});
      if (i > 1U && j > 1U && a[i - 1U] == b[j - 2U] && a[i - 2U] == b[j - 1U]) {
        best = std::min(best, prev_prev[j - 2U] + 1U);
      }
      curr[j] = best;
    }
    prev_prev = prev;
    prev = curr;
  }

  const std::size_t max_len = std::max(m, n);
  const float dist = static_cast<float>(prev[n]);
  return std::max(0.0F, 1.0F - (dist / static_cast<float>(max_len)));
}

std::string encode_technical_phonetic(std::string_view text) {
  const std::string norm = normalize_text(text);
  return build_phonetic_skeleton_compact(strip_spaces(norm));
}

float cosine_similarity_unit(std::span<const float> u, std::span<const float> v) noexcept {
  if (u.empty() || u.size() != v.size()) {
    return 0.0F;
  }
  float acc = 0.0F;
  for (std::size_t i = 0U; i < u.size(); ++i) {
    acc += u[i] * v[i];
  }
  return acc;
}

std::vector<float> HashedNgramEmbedder::embed(std::string_view text) const {
  std::vector<float> vec(dim_, 0.0F);
  const std::string norm = normalize_text(text);
  if (norm.empty() || dim_ == 0U) {
    return vec;
  }

  const auto accumulate_feature = [&](std::string_view feat, float weight) {
    const std::uint64_t h = fnv1a_64(feat);
    const std::size_t idx = static_cast<std::size_t>(h % dim_);
    const float sign = ((h >> 63U) == 0ULL) ? 1.0F : -1.0F;
    vec[idx] += sign * weight;
  };

  // Word unigrams (strong semantic anchor) + character 3-grams (morphological robustness).
  const std::vector<std::string> words = split_words(norm);
  for (const std::string& w : words) {
    const bool is_num = !w.empty() && std::isdigit(static_cast<unsigned char>(w[0])) != 0;
    if (w.size() >= 3U || is_num) {
      accumulate_feature(w, 2.0F);
    }
  }
  const std::string padded = " " + norm + " ";
  for (std::size_t i = 0U; i + 3U <= padded.size(); ++i) {
    accumulate_feature(std::string_view(padded).substr(i, 3U), 0.65F);
  }

  float norm_sq = 0.0F;
  for (const float x : vec) {
    norm_sq += x * x;
  }
  if (norm_sq > 1e-12F) {
    const float inv_norm = 1.0F / std::sqrt(norm_sq);
    for (float& x : vec) {
      x *= inv_norm;
    }
  }
  return vec;
}

HybridSlideMatcher::HybridSlideMatcher(const IEmbedder& embedder, MatcherConfig config)
    : embedder_(embedder), config_(config) {}

void HybridSlideMatcher::index_slide(std::span<const SlideTargetSpec> targets) {
  indexed_.clear();
  indexed_.reserve(targets.size());

  for (const SlideTargetSpec& spec : targets) {
    IndexedTarget item;
    item.id = spec.id;

    for (const std::string& trig : spec.triggers) {
      const std::string norm = normalize_text(trig);
      if (!norm.empty()) {
        item.normalized_triggers.push_back(norm);
        item.phonetic_triggers.push_back(build_phonetic_skeleton_compact(strip_spaces(norm)));
        item.positive_prototypes.push_back(embedder_.embed(norm));
      }
    }
    if (!spec.label.empty()) {
      item.positive_prototypes.push_back(embedder_.embed(spec.label));
    }
    for (const std::string& para : spec.paraphrases) {
      item.positive_prototypes.push_back(embedder_.embed(para));
    }
    for (const std::string& neg : spec.negative_triggers) {
      item.negative_prototypes.push_back(embedder_.embed(neg));
    }

    indexed_.push_back(std::move(item));
  }
}

MatchDecision HybridSlideMatcher::evaluate(std::string_view short_window,
                                           std::string_view medium_window) const {
  if (indexed_.empty()) {
    return {};
  }

  const std::string norm_short = normalize_text(short_window);
  const std::vector<std::string> short_words = split_words(norm_short);

  // Level 1: Lexical & fuzzy fast path (< 0.5 ms), recency-aware & negation-guarded.
  std::vector<LexicalMatch> lex_matches(indexed_.size());
  std::vector<bool> lex_negated(indexed_.size(), false);
  std::size_t latest_strong_start = 0U;
  bool any_strong = false;
  bool any_negated_strong = false;

  for (std::size_t idx = 0U; idx < indexed_.size(); ++idx) {
    LexicalMatch best_for_target;
    const auto& trigs = indexed_[idx].normalized_triggers;
    const auto& ptrigs = indexed_[idx].phonetic_triggers;
    for (std::size_t ti = 0U; ti < trigs.size(); ++ti) {
      const std::string_view pt =
          (ti < ptrigs.size()) ? std::string_view(ptrigs[ti]) : std::string_view{};
      const LexicalMatch m = best_phrase_lexical_score(norm_short, short_words, trigs[ti], pt);
      if (m.score > best_for_target.score + 1e-4F ||
          (std::fabs(m.score - best_for_target.score) <= 1e-4F &&
           m.end_word > best_for_target.end_word)) {
        best_for_target = m;
      }
    }
    lex_matches[idx] = best_for_target;
    if (best_for_target.score >= config_.lexical_min_score) {
      if (is_span_negated_or_deferred(short_words, best_for_target.start_word,
                                      best_for_target.end_word)) {
        lex_negated[idx] = true;
        any_negated_strong = true;
        continue;
      }
      if (!any_strong || best_for_target.start_word > latest_strong_start) {
        latest_strong_start = best_for_target.start_word;
      }
      any_strong = true;
    }
  }

  if (any_strong) {
    // Disjoint earlier cues in the same rolling window (e.g. "coreaudio metal gpu") are superseded
    // by the most recent spoken cue, while overlapping triggers still compete for margin.
    float best_lex = 0.0F;
    std::size_t best_lex_idx = 0U;
    std::size_t best_lex_end = 0U;
    for (std::size_t idx = 0U; idx < lex_matches.size(); ++idx) {
      const LexicalMatch& m = lex_matches[idx];
      if (lex_negated[idx] || m.score < config_.lexical_min_score) {
        continue;
      }
      if (m.end_word <= latest_strong_start) {
        continue;
      }
      if (m.score > best_lex + 1e-4F ||
          (std::fabs(m.score - best_lex) <= 1e-4F && m.end_word > best_lex_end)) {
        best_lex = m.score;
        best_lex_idx = idx;
        best_lex_end = m.end_word;
      }
    }

    float second_lex = 0.0F;
    const std::size_t win_start = lex_matches[best_lex_idx].start_word;
    for (std::size_t idx = 0U; idx < lex_matches.size(); ++idx) {
      if (idx == best_lex_idx || lex_negated[idx]) {
        continue;
      }
      // Ignore strictly earlier, non-overlapping cues so moving from Cue 1 -> Cue 2 never ties.
      if (lex_matches[idx].end_word > 0U && lex_matches[idx].end_word <= win_start) {
        continue;
      }
      second_lex = std::max(second_lex, lex_matches[idx].score);
    }

    const float lex_margin = best_lex - second_lex;
    if (best_lex >= config_.lexical_min_score &&
        (indexed_.size() == 1U || lex_margin >= config_.min_separation_margin)) {
      return MatchDecision{
          .target_id = indexed_[best_lex_idx].id,
          .confidence = best_lex,
          .margin_over_runner_up = lex_margin,
          .source = MatchSource::kLexical,
          .negated = false,
      };
    }
  } else if (any_negated_strong) {
    // Speaker explicitly negated/deferred the matched cue: suppress without semantic fallthrough.
    return MatchDecision{.negated = true};
  }

  // Guard Level 2 semantic matching as well when the active trailing clause is explicitly negated.
  if (is_trailing_clause_negated(short_words)) {
    return MatchDecision{.negated = true};
  }

  // Level 2: Multi-prototype semantic matching + Hard Negative penalty + Open-Set rejection.
  // Evaluate BOTH short_window and medium_window embeddings so concise spoken paraphrases are not
  // diluted by 12+ older words from a previous sentence in medium_window.
  std::vector<std::vector<float>> query_vecs;
  if (!short_window.empty()) {
    query_vecs.push_back(embedder_.embed(short_window));
  }
  if (!medium_window.empty() && medium_window != short_window) {
    query_vecs.push_back(embedder_.embed(medium_window));
  }
  if (query_vecs.empty()) {
    return {};
  }

  float best_sem = -1.0F;
  float second_sem = -1.0F;
  std::size_t best_sem_idx = 0U;

  for (std::size_t idx = 0U; idx < indexed_.size(); ++idx) {
    float target_best = 0.0F;
    for (const std::vector<float>& q_vec : query_vecs) {
      float max_pos = 0.0F;
      for (const std::vector<float>& proto : indexed_[idx].positive_prototypes) {
        max_pos = std::max(max_pos, cosine_similarity_unit(q_vec, proto));
      }

      float max_neg = 0.0F;
      for (const std::vector<float>& neg_proto : indexed_[idx].negative_prototypes) {
        max_neg = std::max(max_neg, cosine_similarity_unit(q_vec, neg_proto));
      }

      const float net_score = std::max(0.0F, max_pos - config_.negative_penalty_weight * max_neg);
      target_best = std::max(target_best, net_score);
    }

    if (target_best > best_sem) {
      second_sem = best_sem;
      best_sem = target_best;
      best_sem_idx = idx;
    } else if (target_best > second_sem) {
      second_sem = target_best;
    }
  }

  const float effective_second = std::max(0.0F, second_sem);
  const float sem_margin = best_sem - effective_second;

  if (best_sem >= config_.semantic_min_score &&
      (indexed_.size() == 1U || sem_margin >= config_.min_separation_margin)) {
    return MatchDecision{
        .target_id = indexed_[best_sem_idx].id,
        .confidence = std::min(1.0F, best_sem),
        .margin_over_runner_up = sem_margin,
        .source = MatchSource::kSemantic,
    };
  }

  // Open-set rejection: classified as BACKGROUND speech.
  return {};
}

void HybridSlideMatcher::record_rehearsal_positive(std::string_view target_id,
                                                   std::string_view spoken_phrase) {
  if (spoken_phrase.empty()) {
    return;
  }
  const std::string norm = normalize_text(spoken_phrase);
  if (norm.empty()) {
    return;
  }
  for (IndexedTarget& item : indexed_) {
    if (item.id == target_id) {
      item.normalized_triggers.push_back(norm);
      item.phonetic_triggers.push_back(build_phonetic_skeleton_compact(strip_spaces(norm)));
      item.positive_prototypes.push_back(embedder_.embed(spoken_phrase));
      return;
    }
  }
}

void HybridSlideMatcher::record_rehearsal_negative(std::string_view target_id,
                                                   std::string_view false_alarm_phrase) {
  if (false_alarm_phrase.empty()) {
    return;
  }
  for (IndexedTarget& item : indexed_) {
    if (item.id == target_id) {
      item.negative_prototypes.push_back(embedder_.embed(false_alarm_phrase));
      return;
    }
  }
}

} // namespace deckavox::nlp
