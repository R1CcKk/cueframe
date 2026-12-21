#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/nlp/matcher.hpp"
#include "cueframe/nlp/pre_analyzer.hpp"
#include "test_harness.hpp"

#include <filesystem>
#include <string>

#ifndef CUEFRAME_SOURCE_DIR
#define CUEFRAME_SOURCE_DIR "."
#endif

CUEFRAME_TEST(deck_loader_loads_real_gpu_bottleneck_deck_and_matches) {
  const std::filesystem::path repo_root(CUEFRAME_SOURCE_DIR);
  const auto res = cueframe::deck::load_deck_from_file(
      repo_root / "examples" / "gpu_bottleneck.deck.json", /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& deck = *res.deck;
  CF_REQUIRE_EQ(deck.id, std::string("gpu-reduction-kernel"));
  CF_REQUIRE_EQ(deck.slides.size(), 1U);

  const auto& slide = deck.slides.front();
  const auto specs = slide.collect_target_specs();
  CF_REQUIRE_EQ(specs.size(), 4U);
  CF_REQUIRE_EQ(slide.hotwords.size(), 5U);

  const auto* barrier = slide.find_target("code-sync-barrier");
  CF_REQUIRE(barrier != nullptr);
  CF_REQUIRE(barrier->transition.lines.has_value());
  CF_REQUIRE_EQ(barrier->transition.lines->start_line, 6);
  CF_REQUIRE_EQ(barrier->transition.lines->end_line, 6);

  // Verify end-to-end Pre-Analyzer + Matcher integration on loaded JSON specs.
  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  const auto preflight = analyzer.analyze(specs);
  CF_REQUIRE_EQ(preflight.readiness_score, 100);

  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(specs);
  const auto match = matcher.evaluate("look at syncthreads", "");
  CF_REQUIRE_EQ(match.target_id, std::string("code-sync-barrier"));
}

CUEFRAME_TEST(deck_loader_loads_canva_exported_pdf_hotspot_deck) {
  const std::filesystem::path repo_root(CUEFRAME_SOURCE_DIR);
  const auto res = cueframe::deck::load_deck_from_file(
      repo_root / "examples" / "canva_architecture_pdf.deck.json", /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& slide = res.deck->slides.front();
  CF_REQUIRE_EQ(slide.elements.size(), 1U);
  CF_REQUIRE(slide.elements.front().type == cueframe::deck::ElementType::kPdfHotspot);
  CF_REQUIRE(slide.elements.front().resolved_asset_path.has_value());

  const auto* dma = slide.find_target("hotspot-dma-engine");
  CF_REQUIRE(dma != nullptr);
  CF_REQUIRE(dma->transition.region.has_value());
  CF_REQUIRE_NEAR(dma->transition.region->x, 0.08F, 1e-5);
  CF_REQUIRE_NEAR(dma->transition.zoom, 1.65F, 1e-5);

  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  cueframe::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(slide.collect_target_specs());
  const auto m = matcher.evaluate(
      "without waking cpu",
      "moves packets directly from network interface to memory without waking the cpu");
  CF_REQUIRE_EQ(m.target_id, std::string("hotspot-dma-engine"));
}

CUEFRAME_TEST(deck_loader_blocks_path_traversal_and_invalid_schemas) {
  const std::filesystem::path root = std::filesystem::temp_directory_path();

  // 1. Malicious path traversal attempt in asset_path.
  const std::string malicious_json = R"({
    "schema_version": "1.0",
    "id": "evil-deck",
    "title": "Evil",
    "theme": "studio-dark",
    "language": "en",
    "slides": [{
      "id": "s1",
      "title": "Slide 1",
      "layout": "single",
      "elements": [{
        "id": "e1",
        "type": "pdf_hotspot",
        "asset_path": "../../etc/passwd",
        "targets": []
      }]
    }]
  })";
  const auto evil_res = cueframe::deck::load_deck_from_string(malicious_json, root, false);
  CF_REQUIRE(!evil_res.ok());
  CF_REQUIRE(evil_res.error_code == cueframe::deck::DeckErrorCode::kSecurityPathViolation);

  // 2. Out-of-bounds PDF normalized region (w = 1.45 > 1.0).
  const std::string bad_region_json = R"({
    "schema_version": "1.0",
    "id": "bad-reg",
    "title": "Bad Region",
    "theme": "paper-crisp",
    "language": "en",
    "slides": [{
      "id": "s1",
      "title": "Slide 1",
      "layout": "single",
      "elements": [{
        "id": "e1",
        "type": "pdf_hotspot",
        "targets": [{
          "id": "t1",
          "label": "Box",
          "triggers": ["box"],
          "transition": {
            "action": "zoom",
            "region": { "x": 0.1, "y": 0.1, "w": 1.45, "h": 0.5 }
          }
        }]
      }]
    }]
  })";
  const auto reg_res = cueframe::deck::load_deck_from_string(bad_region_json, root, false);
  CF_REQUIRE(!reg_res.ok());
  CF_REQUIRE(reg_res.error_code == cueframe::deck::DeckErrorCode::kInvalidField);

  // 3. Unsupported schema_version.
  const std::string bad_ver = R"({"schema_version": "9.9"})";
  const auto ver_res = cueframe::deck::load_deck_from_string(bad_ver, root, false);
  CF_REQUIRE(!ver_res.ok());
  CF_REQUIRE(ver_res.error_code == cueframe::deck::DeckErrorCode::kUnsupportedSchemaVersion);
}


CUEFRAME_TEST(deck_loader_loads_hpc_scaling_deck_linked_targets_and_flow_waypoints) {
  const std::filesystem::path repo_root(CUEFRAME_SOURCE_DIR);
  const auto res = cueframe::deck::load_deck_from_file(
      repo_root / "examples" / "hpc_strong_scaling.deck.json", /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& deck = *res.deck;
  CF_REQUIRE_EQ(deck.slides.size(), 2U);

  // Slide 1: Line scaling chart + linked code-chart cross-highlighting + 100% Readiness
  const auto& s1 = deck.slides[0];
  CF_REQUIRE_EQ(s1.elements.size(), 2U);
  CF_REQUIRE(s1.elements[1].chart_kind == cueframe::deck::ChartKind::kLineScaling);
  CF_REQUIRE_EQ(s1.elements[1].ideal_column, std::string("ideal_tflops"));
  CF_REQUIRE_EQ(s1.elements[1].series_columns.size(), 2U);

  const auto* knee = s1.find_target("chart-ib-knee");
  CF_REQUIRE(knee != nullptr);
  CF_REQUIRE(knee->transition.action == cueframe::deck::TransitionAction::kCalloutDelta);
  CF_REQUIRE(knee->transition.x_range.has_value());
  CF_REQUIRE_EQ(knee->transition.x_range->start_x, std::string("16"));
  CF_REQUIRE_EQ(knee->transition.x_range->end_x, std::string("128"));
  CF_REQUIRE_EQ(knee->transition.callout_x, std::string("64"));
  CF_REQUIRE_EQ(knee->transition.linked_targets.size(), 1U);
  CF_REQUIRE_EQ(knee->transition.linked_targets[0], std::string("code-blocking-barrier"));

  const cueframe::nlp::HashedNgramEmbedder embedder(256U);
  const cueframe::nlp::SlidePreAnalyzer analyzer(embedder);
  const auto r1 = analyzer.analyze(s1.collect_target_specs());
  CF_REQUIRE_EQ(r1.readiness_score, 100);

  // Slide 2: Camera zoom + animated hardware dataflow waypoints + 100% Readiness
  const auto& s2 = deck.slides[1];
  const auto* flow = s2.find_target("arch-zerocopy-flow");
  CF_REQUIRE(flow != nullptr);
  CF_REQUIRE(flow->transition.action == cueframe::deck::TransitionAction::kFlowPath);
  CF_REQUIRE_EQ(flow->transition.waypoints.size(), 4U);
  const auto r2 = analyzer.analyze(s2.collect_target_specs());
  CF_REQUIRE_EQ(r2.readiness_score, 100);

  // Broken linked_targets typo is rejected at load time.
  const std::string broken_link_json = R"({
    "schema_version": "1.0",
    "id": "broken-link",
    "title": "Broken",
    "theme": "studio-dark",
    "language": "en",
    "slides": [{
      "id": "s1",
      "title": "S1",
      "layout": "single",
      "elements": [{
        "id": "e1",
        "type": "chart",
        "chart_kind": "line_scaling",
        "targets": [{
          "id": "t1",
          "label": "Trace",
          "triggers": ["linear scaling"],
          "transition": {
            "action": "trace_segment",
            "x_range": ["1", "16"],
            "linked_targets": ["non-existent-id"]
          }
        }]
      }]
    }]
  })";
  const auto bad_link =
      cueframe::deck::load_deck_from_string(broken_link_json, std::filesystem::temp_directory_path(), false);
  CF_REQUIRE(!bad_link.ok());
  CF_REQUIRE(bad_link.error_code == cueframe::deck::DeckErrorCode::kInvalidField);
}
