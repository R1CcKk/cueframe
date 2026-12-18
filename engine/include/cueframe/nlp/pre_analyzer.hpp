#pragma once

#include "cueframe/nlp/matcher.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace cueframe::nlp {

enum class DiagnosticSeverity {
  kWarning,
  kCritical
};

enum class DiagnosticCode {
  kSemanticCollision,
  kTriggerTooShort,
  kGenericStopwordTrigger,
  kTargetOverload
};

struct PreFlightDiagnostic {
  DiagnosticSeverity severity{DiagnosticSeverity::kWarning};
  DiagnosticCode code{DiagnosticCode::kSemanticCollision};
  std::string target_a;
  std::string target_b;
  float similarity{0.0F};
  std::string message;
};

struct PreFlightReport {
  int readiness_score{100};
  std::vector<PreFlightDiagnostic> diagnostics;
};

struct PreAnalyzerConfig {
  float collision_threshold{0.72F};
  std::size_t min_trigger_chars{3U};
  std::size_t max_recommended_targets{7U};
};

class SlidePreAnalyzer {
public:
  explicit SlidePreAnalyzer(const IEmbedder& embedder, PreAnalyzerConfig config = {});

  [[nodiscard]] PreFlightReport analyze(std::span<const SlideTargetSpec> targets) const;

private:
  const IEmbedder& embedder_;
  PreAnalyzerConfig config_;
};

} // namespace cueframe::nlp
