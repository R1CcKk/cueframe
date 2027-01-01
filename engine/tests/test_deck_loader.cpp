#include "deckavox/deck/dvox_archive.hpp"
#include "deckavox/deck/deck_loader.hpp"
#include "deckavox/nlp/matcher.hpp"
#include "deckavox/nlp/pre_analyzer.hpp"
#include "test_harness.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#ifndef DECKAVOX_SOURCE_DIR
#define DECKAVOX_SOURCE_DIR "."
#endif

DECKAVOX_TEST(deck_loader_loads_real_gpu_bottleneck_deck_and_matches) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  const auto res = deckavox::deck::load_deck_from_file(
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
  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);
  const auto preflight = analyzer.analyze(specs);
  CF_REQUIRE_EQ(preflight.readiness_score, 100);

  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(specs);
  const auto match = matcher.evaluate("look at syncthreads", "");
  CF_REQUIRE_EQ(match.target_id, std::string("code-sync-barrier"));
}

DECKAVOX_TEST(deck_loader_loads_canva_exported_pdf_hotspot_deck) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  const auto res = deckavox::deck::load_deck_from_file(
      repo_root / "examples" / "canva_architecture_pdf.deck.json", /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& slide = res.deck->slides.front();
  CF_REQUIRE_EQ(slide.elements.size(), 1U);
  CF_REQUIRE(slide.elements.front().type == deckavox::deck::ElementType::kPdfHotspot);
  CF_REQUIRE(slide.elements.front().resolved_asset_path.has_value());

  const auto* dma = slide.find_target("hotspot-dma-engine");
  CF_REQUIRE(dma != nullptr);
  CF_REQUIRE(dma->transition.region.has_value());
  CF_REQUIRE_NEAR(dma->transition.region->x, 0.08F, 1e-5);
  CF_REQUIRE_NEAR(dma->transition.zoom, 1.65F, 1e-5);

  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(slide.collect_target_specs());
  const auto m = matcher.evaluate(
      "without waking cpu",
      "moves packets directly from network interface to memory without waking the cpu");
  CF_REQUIRE_EQ(m.target_id, std::string("hotspot-dma-engine"));
}

DECKAVOX_TEST(deck_loader_blocks_path_traversal_and_invalid_schemas) {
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
  const auto evil_res = deckavox::deck::load_deck_from_string(malicious_json, root, false);
  CF_REQUIRE(!evil_res.ok());
  CF_REQUIRE(evil_res.error_code == deckavox::deck::DeckErrorCode::kSecurityPathViolation);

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
  const auto reg_res = deckavox::deck::load_deck_from_string(bad_region_json, root, false);
  CF_REQUIRE(!reg_res.ok());
  CF_REQUIRE(reg_res.error_code == deckavox::deck::DeckErrorCode::kInvalidField);

  // 3. Unsupported schema_version.
  const std::string bad_ver = R"({"schema_version": "9.9"})";
  const auto ver_res = deckavox::deck::load_deck_from_string(bad_ver, root, false);
  CF_REQUIRE(!ver_res.ok());
  CF_REQUIRE(ver_res.error_code == deckavox::deck::DeckErrorCode::kUnsupportedSchemaVersion);
}


DECKAVOX_TEST(deck_loader_loads_hpc_scaling_deck_linked_targets_and_flow_waypoints) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  const auto res = deckavox::deck::load_deck_from_file(
      repo_root / "examples" / "hpc_strong_scaling.deck.json", /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& deck = *res.deck;
  CF_REQUIRE_EQ(deck.slides.size(), 2U);

  // Slide 1: Line scaling chart + linked code-chart cross-highlighting + 100% Readiness
  const auto& s1 = deck.slides[0];
  CF_REQUIRE_EQ(s1.elements.size(), 2U);
  CF_REQUIRE(s1.elements[1].chart_kind == deckavox::deck::ChartKind::kLineScaling);
  CF_REQUIRE_EQ(s1.elements[1].ideal_column, std::string("ideal_tflops"));
  CF_REQUIRE_EQ(s1.elements[1].series_columns.size(), 2U);

  const auto* knee = s1.find_target("chart-ib-knee");
  CF_REQUIRE(knee != nullptr);
  CF_REQUIRE(knee->transition.action == deckavox::deck::TransitionAction::kCalloutDelta);
  CF_REQUIRE(knee->transition.x_range.has_value());
  CF_REQUIRE_EQ(knee->transition.x_range->start_x, std::string("16"));
  CF_REQUIRE_EQ(knee->transition.x_range->end_x, std::string("128"));
  CF_REQUIRE_EQ(knee->transition.callout_x, std::string("64"));
  CF_REQUIRE_EQ(knee->transition.linked_targets.size(), 1U);
  CF_REQUIRE_EQ(knee->transition.linked_targets[0], std::string("code-blocking-barrier"));

  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);
  const auto r1 = analyzer.analyze(s1.collect_target_specs());
  CF_REQUIRE_EQ(r1.readiness_score, 100);

  // Slide 2: Camera zoom + animated hardware dataflow waypoints + 100% Readiness
  const auto& s2 = deck.slides[1];
  const auto* flow = s2.find_target("arch-zerocopy-flow");
  CF_REQUIRE(flow != nullptr);
  CF_REQUIRE(flow->transition.action == deckavox::deck::TransitionAction::kFlowPath);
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
      deckavox::deck::load_deck_from_string(broken_link_json, std::filesystem::temp_directory_path(), false);
  CF_REQUIRE(!bad_link.ok());
  CF_REQUIRE(bad_link.error_code == deckavox::deck::DeckErrorCode::kInvalidField);
}

DECKAVOX_TEST(dvox_archive_portable_roundtrip_and_asset_extraction) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  const std::filesystem::path examples_dir = repo_root / "examples";
  const std::filesystem::path src_deck = examples_dir / "hpc_strong_scaling.deck.json";

  std::ifstream in(src_deck, std::ios::in | std::ios::binary);
  CF_REQUIRE(in.is_open());
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string raw_json = ss.str();

  const std::filesystem::path tmp_root =
      std::filesystem::temp_directory_path() / "deckavox_dvox_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_root, ec);
  std::filesystem::create_directories(tmp_root, ec);

  const std::filesystem::path dvox_path = tmp_root / "portable_talk.dvox";
  const std::vector<std::string> assets = {
      "benchmarks/allreduce_scaling.csv",
      "slides/canva_system_arch.pdf",
  };

  // Write portable single-file .dvox archive (DEFLATE deck.json + CSV, STORE PDF)
  const std::string write_err =
      deckavox::deck::write_portable_dvox_archive(dvox_path, raw_json, examples_dir, assets);
  CF_REQUIRE(write_err.empty());
  CF_REQUIRE(deckavox::deck::is_dvox_zip_archive(dvox_path));

  // Fast metadata read (< 1 ms) without extracting assets
  const auto meta = deckavox::deck::read_dvox_deck_json_only(dvox_path);
  CF_REQUIRE(meta.ok);
  CF_REQUIRE(meta.is_portable_archive);
  CF_REQUIRE_EQ(meta.raw_deck_json, raw_json);

  // Extract into a brand-new empty directory (simulating another Mac!) and load with assets check
  const std::filesystem::path other_mac_dir = tmp_root / "other_mac_workspace";
  const auto opened = deckavox::deck::open_dvox_or_json_deck(dvox_path, other_mac_dir);
  CF_REQUIRE(opened.ok);
  CF_REQUIRE(opened.is_portable_archive);
  CF_REQUIRE(std::filesystem::exists(other_mac_dir / "benchmarks" / "allreduce_scaling.csv"));
  CF_REQUIRE(std::filesystem::exists(other_mac_dir / "slides" / "canva_system_arch.pdf"));

  const auto loaded = deckavox::deck::load_deck_from_string(
      opened.raw_deck_json, opened.asset_root_dir, /*require_assets_exist=*/true);
  CF_REQUIRE(loaded.ok());
  CF_REQUIRE_EQ(loaded.deck->slides.size(), std::size_t{2U});

  // Path-traversal assets must be rejected when packaging
  const std::string bad_err = deckavox::deck::write_portable_dvox_archive(
      tmp_root / "bad.dvox", raw_json, examples_dir, {"../CMakeLists.txt"});
  CF_REQUIRE(!bad_err.empty());

  std::filesystem::remove_all(tmp_root, ec);
}

DECKAVOX_TEST(deck_loader_loads_italian_showcase_demo_with_100_readiness) {
  const std::filesystem::path repo_root(DECKAVOX_SOURCE_DIR);
  const auto res = deckavox::deck::load_deck_from_file(
      repo_root / "examples" / "deckavox_showcase_demo_it.deck.json",
      /*require_assets_exist=*/true);

  CF_REQUIRE(res.ok());
  const auto& deck = *res.deck;
  CF_REQUIRE_EQ(deck.id, std::string("deckavox-showcase-demo-it"));
  CF_REQUIRE(deck.language == deckavox::deck::DeckLanguage::kItalian);
  CF_REQUIRE_EQ(deck.slides.size(), std::size_t{6U});

  const deckavox::nlp::HashedNgramEmbedder embedder(256U);
  const deckavox::nlp::SlidePreAnalyzer analyzer(embedder);
  for (const auto& slide : deck.slides) {
    const auto specs = slide.collect_target_specs();
    CF_REQUIRE(!specs.empty());
    CF_REQUIRE(!slide.notes.empty());
    const auto preflight = analyzer.analyze(specs);
    CF_REQUIRE_EQ(preflight.readiness_score, 100);
  }

  // Verify Italian diacritic folding + lexical trigger matching on Slide 4 (Roofline IT)
  deckavox::nlp::HybridSlideMatcher matcher(embedder);
  matcher.index_slide(deck.slides[3].collect_target_specs());
  const auto m = matcher.evaluate("qui vediamo intensità aritmetica", "");
  CF_REQUIRE_EQ(m.target_id, std::string("roof-term-bw-it"));
}
