#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::import {

struct ImportedAssetJsonResult {
  bool ok{false};
  std::string error;
  std::string kind;        // "pptx", "csv", "code"
  std::string slides_json; // JSON array of Slide objects (for pptx)
  std::string element_json; // Single SlideElement JSON object (for csv / code)
  std::size_t extracted_charts{0U};
  std::size_t extracted_slides{0U};
};

struct ExtractedPptxSlideChart {
  int slide_number{1}; // 1-based slide index in PPTX
  std::string title;
  std::string csv_rel_path;
  std::string element_json;
  std::string inline_chart_json; // Exact in-place overlay spec (box, colors, bars/line, axis)
  std::string inline_targets_json; // Ready-to-attach voice cues for animating bars/curves in-place
  float frame_x{0.06F};
  float frame_y{0.30F};
  float frame_w{0.56F};
  float frame_h{0.44F};
  std::string grid_color{"#DBD3C2"};
  std::string bg_color{"#FFFDF8"};
  std::size_t series_count{0U};
  std::size_t points_count{0U};
  std::size_t regimes_count{0U};
};

// Sanitizes a user-supplied filename into a safe ASCII slug (no slashes, no "..").
[[nodiscard]] std::string sanitize_import_filename(std::string_view raw_name);

// Extracts embedded OOXML charts from a .pptx archive (without touching slide visuals),
// writes each chart's real numeric table to CSV, and auto-analyzes curve regimes/paths.
[[nodiscard]] std::vector<ExtractedPptxSlideChart> extract_pptx_slide_charts(
    std::span<const std::uint8_t> pptx_bytes, const std::filesystem::path& imports_abs_dir,
    std::string_view imports_rel_prefix, std::string_view stem);

// Extracts speaker notes per 1-based slide index from OOXML ppt/notesSlides/*.xml inside a .pptx.
[[nodiscard]] std::map<int, std::string> extract_pptx_slide_notes(
    std::span<const std::uint8_t> pptx_bytes);

// Parses a .pptx (OOXML ZIP container) purely in memory using zlib (no subprocesses, zip-bomb
// capped), extracting slides, code blocks, and embedded XML charts converted into real CSV files
// under `imports_abs_dir` ready for Deckavox's dynamic SVG chart engine.
[[nodiscard]] ImportedAssetJsonResult import_pptx_bytes(
    std::span<const std::uint8_t> pptx_bytes, const std::filesystem::path& imports_abs_dir,
    std::string_view imports_rel_prefix, std::string_view stem);

// Analyzes a CSV benchmark file and builds a ready-to-animate Deckavox chart element JSON
// (`line_scaling` with auto-detected X axis, ideal reference curve, series, and voice targets).
[[nodiscard]] ImportedAssetJsonResult build_csv_chart_element_json(std::string_view csv_text,
                                                                   std::string_view rel_asset_path,
                                                                   std::string_view stem);

// Analyzes a source code file (.cpp, .cu, .hpp, .py, .rs, .js, .ts) and builds a Deckavox code
// element JSON with auto-detected logical blocks / HPC barriers as `spotlight` line targets.
[[nodiscard]] ImportedAssetJsonResult build_code_element_json(std::string_view source_text,
                                                              std::string_view ext,
                                                              std::string_view stem);

} // namespace deckavox::import
