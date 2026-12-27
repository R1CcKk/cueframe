#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::nlp {

struct SlideTargetSpec {
  std::string id;
  std::string label;
  std::vector<std::string> triggers;
  std::vector<std::string> paraphrases;
  std::vector<std::string> negative_triggers;
};

enum class MatchSource {
  kNone,
  kLexical,
  kSemantic
};

struct MatchDecision {
  std::string target_id; // Empty when rejected as BACKGROUND / Open-Set
  float confidence{0.0F};
  float margin_over_runner_up{0.0F};
  MatchSource source{MatchSource::kNone};
  bool negated{false}; // True when a cue was intentionally suppressed by a negation/deferral phrase
};

struct MatcherConfig {
  float lexical_min_score{0.78F};
  float semantic_min_score{0.52F};
  float min_separation_margin{0.07F};
  float negative_penalty_weight{0.45F};
};

class IEmbedder {
public:
  virtual ~IEmbedder() = default;
  [[nodiscard]] virtual std::size_t dimension() const noexcept = 0;
  [[nodiscard]] virtual std::vector<float> embed(std::string_view text) const = 0;
};

// Lightweight deterministic feature-hashing embedder (character 3-grams + word unigrams, L2 norm).
// Zero external model files required for CI unit/replay tests; drop-in replaceable by ONNX MiniLM.
class HashedNgramEmbedder final : public IEmbedder {
public:
  explicit HashedNgramEmbedder(std::size_t dim = 256U) : dim_(dim) {}

  [[nodiscard]] std::size_t dimension() const noexcept override { return dim_; }
  [[nodiscard]] std::vector<float> embed(std::string_view text) const override;

private:
  std::size_t dim_;
};

// Normalized string edit similarity in [0.0, 1.0] (1.0 = exact match).
[[nodiscard]] float normalized_edit_similarity(std::string_view a, std::string_view b);

// Technical phonetic skeleton encoder (Metaphone-inspired) mapping non-native accented homophones
// and ASR substitutions ("throughput" vs "true put", "gemm" vs "jam", "nvlink" vs "envy link")
// to a canonical consonant/digit representation.
[[nodiscard]] std::string encode_technical_phonetic(std::string_view text);

// SIMD-friendly cosine similarity on L2-normalized float32 vectors.
[[nodiscard]] float cosine_similarity_unit(std::span<const float> u,
                                           std::span<const float> v) noexcept;

class HybridSlideMatcher {
public:
  explicit HybridSlideMatcher(const IEmbedder& embedder, MatcherConfig config = {});

  // Pre-indexes lexical triggers, phonetic skeletons, multi-prototype paraphrase embeddings,
  // and negative prototypes.
  void index_slide(std::span<const SlideTargetSpec> targets);

  // Evaluates short window (recent 3-8 words) + medium window (recent 12-20 words) in < 5 ms.
  // Returns empty target_id when utterance is rejected as BACKGROUND.
  [[nodiscard]] MatchDecision evaluate(std::string_view short_window,
                                       std::string_view medium_window) const;

  // Online rehearsal / voice calibration: learns a speaker's actual ASR transcription as both an
  // active lexical/phonetic trigger and a semantic vector prototype.
  void record_rehearsal_positive(std::string_view target_id, std::string_view spoken_phrase);
  void record_rehearsal_negative(std::string_view target_id, std::string_view false_alarm_phrase);

private:
  struct IndexedTarget {
    std::string id;
    std::vector<std::string> normalized_triggers;
    std::vector<std::string> phonetic_triggers;
    std::vector<std::vector<float>> positive_prototypes;
    std::vector<std::vector<float>> negative_prototypes;
  };

  const IEmbedder& embedder_;
  MatcherConfig config_;
  std::vector<IndexedTarget> indexed_;
};

} // namespace deckavox::nlp
