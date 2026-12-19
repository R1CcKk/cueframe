#include "cueframe/nlp/matcher.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>

namespace cueframe::nlp {

namespace {

std::string normalize_text(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_space = true;
  for (const char ch : raw) {
    const auto uch = static_cast<unsigned char>(ch);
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
  return out;
}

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

float best_phrase_lexical_score(std::string_view normalized_window,
                                const std::vector<std::string>& window_words,
                                std::string_view normalized_trigger) {
  if (normalized_trigger.empty() || normalized_window.empty()) {
    return 0.0F;
  }

  // Exact substring match on word boundaries.
  const std::size_t pos = normalized_window.find(normalized_trigger);
  if (pos != std::string_view::npos) {
    const bool left_ok = (pos == 0U) || (normalized_window[pos - 1U] == ' ');
    const std::size_t end_pos = pos + normalized_trigger.size();
    const bool right_ok =
        (end_pos == normalized_window.size()) || (normalized_window[end_pos] == ' ');
    if (left_ok && right_ok) {
      return 1.0F;
    }
  }

  const std::vector<std::string> trig_words = split_words(normalized_trigger);
  const std::size_t span_len = trig_words.size();
  if (span_len == 0U || window_words.empty()) {
    return 0.0F;
  }

  const std::string compact_trigger = strip_spaces(normalized_trigger);
  float best = 0.0F;

  // Check spans of length span_len AND (span_len + 1), comparing both spaced and space-collapsed
  // forms so live ASR splits like "sync threads" -> "syncthreads", "a 100" -> "a100",
  // or "s data" -> "sdata" score 1.00 immediately.
  const std::size_t min_k = std::min(span_len, window_words.size());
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

      if (k == span_len) {
        best = std::max(best, normalized_edit_similarity(candidate, normalized_trigger));
      }
      if (compact_trigger.size() >= 3U) {
        if (compact_candidate == compact_trigger) {
          return 1.0F;
        }
        best = std::max(best, normalized_edit_similarity(compact_candidate, compact_trigger));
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
    if (w.size() >= 3U) {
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

  // Level 1: Lexical & fuzzy fast path (< 0.5 ms).
  float best_lex = 0.0F;
  float second_lex = 0.0F;
  std::size_t best_lex_idx = 0U;

  for (std::size_t idx = 0U; idx < indexed_.size(); ++idx) {
    float score = 0.0F;
    for (const std::string& trig : indexed_[idx].normalized_triggers) {
      score = std::max(score, best_phrase_lexical_score(norm_short, short_words, trig));
    }
    if (score > best_lex) {
      second_lex = best_lex;
      best_lex = score;
      best_lex_idx = idx;
    } else if (score > second_lex) {
      second_lex = score;
    }
  }

  const float lex_margin = best_lex - second_lex;
  if (best_lex >= config_.lexical_min_score &&
      (indexed_.size() == 1U || lex_margin >= config_.min_separation_margin)) {
    return MatchDecision{
        .target_id = indexed_[best_lex_idx].id,
        .confidence = best_lex,
        .margin_over_runner_up = lex_margin,
        .source = MatchSource::kLexical,
    };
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
  for (IndexedTarget& item : indexed_) {
    if (item.id == target_id) {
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

} // namespace cueframe::nlp
