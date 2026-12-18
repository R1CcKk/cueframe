#include "cueframe/nlp/pre_analyzer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string_view>

namespace cueframe::nlp {

namespace {

constexpr std::array<std::string_view, 12> kGenericTriggers = {
    "code", "data", "system", "value", "number", "chart",
    "slide", "part", "here", "this", "codice", "dati"};

std::string to_lower_trimmed(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char ch : s) {
    const auto uch = static_cast<unsigned char>(ch);
    if (std::isalnum(uch) != 0 || ch == ' ') {
      out.push_back(static_cast<char>(std::tolower(uch)));
    }
  }
  while (!out.empty() && out.front() == ' ') {
    out.erase(out.begin());
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

bool is_generic_stopword(std::string_view lower_trig) noexcept {
  for (const std::string_view word : kGenericTriggers) {
    if (lower_trig == word) {
      return true;
    }
  }
  return false;
}

std::vector<float> build_centroid(const IEmbedder& embedder, const SlideTargetSpec& spec) {
  std::vector<float> sum(embedder.dimension(), 0.0F);
  auto add_text = [&](std::string_view txt) {
    if (txt.empty()) {
      return;
    }
    const std::vector<float> v = embedder.embed(txt);
    for (std::size_t i = 0U; i < sum.size() && i < v.size(); ++i) {
      sum[i] += v[i];
    }
  };

  add_text(spec.label);
  for (const std::string& t : spec.triggers) {
    add_text(t);
  }
  for (const std::string& p : spec.paraphrases) {
    add_text(p);
  }

  float norm_sq = 0.0F;
  for (const float x : sum) {
    norm_sq += x * x;
  }
  if (norm_sq > 1e-12F) {
    const float inv = 1.0F / std::sqrt(norm_sq);
    for (float& x : sum) {
      x *= inv;
    }
  }
  return sum;
}

} // namespace

SlidePreAnalyzer::SlidePreAnalyzer(const IEmbedder& embedder, PreAnalyzerConfig config)
    : embedder_(embedder), config_(config) {}

PreFlightReport SlidePreAnalyzer::analyze(std::span<const SlideTargetSpec> targets) const {
  PreFlightReport report;
  int penalty = 0;

  if (targets.size() > config_.max_recommended_targets) {
    report.diagnostics.push_back(PreFlightDiagnostic{
        .severity = DiagnosticSeverity::kWarning,
        .code = DiagnosticCode::kTargetOverload,
        .target_a = "",
        .target_b = "",
        .similarity = 0.0F,
        .message = "Slide exceeds recommended target density (> 7); group targets or use soft_confirm.",
    });
    penalty += 12;
  }

  // Per-target trigger hygiene checks.
  for (const SlideTargetSpec& spec : targets) {
    for (const std::string& trig : spec.triggers) {
      const std::string cleaned = to_lower_trimmed(trig);
      if (cleaned.size() < config_.min_trigger_chars) {
        report.diagnostics.push_back(PreFlightDiagnostic{
            .severity = DiagnosticSeverity::kWarning,
            .code = DiagnosticCode::kTriggerTooShort,
            .target_a = spec.id,
            .target_b = "",
            .similarity = 0.0F,
            .message = "Short trigger '" + trig + "' (< 3 chars) risks frequent false positives.",
        });
        penalty += 8;
      } else if (is_generic_stopword(cleaned)) {
        report.diagnostics.push_back(PreFlightDiagnostic{
            .severity = DiagnosticSeverity::kWarning,
            .code = DiagnosticCode::kGenericStopwordTrigger,
            .target_a = spec.id,
            .target_b = "",
            .similarity = 0.0F,
            .message = "Generic trigger '" + trig + "' appears in casual speech; add a qualifier.",
        });
        penalty += 10;
      }
    }
  }

  // Pairwise semantic collision check across all targets on the slide.
  std::vector<std::vector<float>> centroids;
  centroids.reserve(targets.size());
  for (const SlideTargetSpec& spec : targets) {
    centroids.push_back(build_centroid(embedder_, spec));
  }

  for (std::size_t i = 0U; i < targets.size(); ++i) {
    for (std::size_t j = i + 1U; j < targets.size(); ++j) {
      float max_pair_sim = cosine_similarity_unit(centroids[i], centroids[j]);
      for (const std::string& ta : targets[i].triggers) {
        for (const std::string& tb : targets[j].triggers) {
          max_pair_sim = std::max(
              max_pair_sim, normalized_edit_similarity(to_lower_trimmed(ta), to_lower_trimmed(tb)));
        }
      }

      if (max_pair_sim >= config_.collision_threshold) {
        const bool critical = (max_pair_sim >= 0.86F);
        report.diagnostics.push_back(PreFlightDiagnostic{
            .severity = critical ? DiagnosticSeverity::kCritical : DiagnosticSeverity::kWarning,
            .code = DiagnosticCode::kSemanticCollision,
            .target_a = targets[i].id,
            .target_b = targets[j].id,
            .similarity = max_pair_sim,
            .message = "High collision risk between '" + targets[i].id + "' and '" + targets[j].id +
                       "'. Add distinct technical qualifiers.",
        });
        penalty += critical ? 25 : 15;
      }
    }
  }

  report.readiness_score = std::max(0, 100 - penalty);
  return report;
}

} // namespace cueframe::nlp
