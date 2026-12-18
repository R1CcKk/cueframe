#include "cueframe/nlp/pre_analyzer.hpp"
#include "test_harness.hpp"

#include <vector>

CUEFRAME_TEST(pre_analyzer_clean_slide_scores_100) {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);

  const std::vector<cueframe::nlp::SlideTargetSpec> clean_targets = {
      cueframe::nlp::SlideTargetSpec{
          .id = "code-barrier",
          .label = "CUDA Thread Barrier",
          .triggers = {"syncthreads", "barrier"},
          .paraphrases = {"threads wait at block synchronization point"},
          .negative_triggers = {},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "chart-bandwidth",
          .label = "HBM Memory Throughput",
          .triggers = {"hbm bandwidth", "gigabytes per second"},
          .paraphrases = {"sustained memory throughput curve on hardware"},
          .negative_triggers = {},
      },
  };

  const auto report = analyzer.analyze(clean_targets);
  CF_REQUIRE_EQ(report.readiness_score, 100);
  CF_REQUIRE_EQ(report.diagnostics.size(), 0U);
}

CUEFRAME_TEST(pre_analyzer_flags_collisions_short_triggers_and_stopwords) {
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);

  const std::vector<cueframe::nlp::SlideTargetSpec> problematic = {
      cueframe::nlp::SlideTargetSpec{
          .id = "loop-a",
          .label = "Matrix Inner Loop",
          .triggers = {"inner loop", "L1", "data"},
          .paraphrases = {"iterating over matrix tile"},
          .negative_triggers = {},
      },
      cueframe::nlp::SlideTargetSpec{
          .id = "loop-b",
          .label = "Matrix Inner Loop Copy",
          .triggers = {"inner loops"},
          .paraphrases = {"iterating over matrix tiles"},
          .negative_triggers = {},
      },
  };

  const auto report = analyzer.analyze(problematic);
  CF_REQUIRE(report.readiness_score < 80);
  CF_REQUIRE(report.diagnostics.size() >= 3U);
}
