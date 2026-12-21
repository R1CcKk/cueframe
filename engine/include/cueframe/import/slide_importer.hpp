#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cueframe::import {

struct ImportedAssetJsonResult {
  bool ok{false};
  std::string error;
  std::string kind;        // "pptx", "csv", "code"
  std::string slides_json; // JSON array of Slide objects (for pptx)
  std::string element_json; // Single SlideElement JSON object (for csv / code)
  std::size_t extracted_charts{0U};
  std::size_t extracted_slides{0U};
};

// Sanitizes a user-supplied filename into a safe ASCII slug (no slashes, no "..").
[[nodiscard]] std::string sanitize_import_filename(std::string_view raw_name);

// Parses a .pptx (OOXML ZIP container) purely in memory using zlib (no subprocesses, zip-bomb
// capped), extracting slides, code blocks, and embedded XML charts converted into real CSV files
// under `imports_abs_dir` ready for Cueframe's dynamic SVG chart engine.
[[nodiscard]] ImportedAssetJsonResult import_pptx_bytes(
    std::span<const std::uint8_t> pptx_bytes, const std::filesystem::path& imports_abs_dir,
    std::string_view imports_rel_prefix, std::string_view stem);

// Analyzes a CSV benchmark file and builds a ready-to-animate Cueframe chart element JSON
// (`line_scaling` with auto-detected X axis, ideal reference curve, series, and voice targets).
[[nodiscard]] ImportedAssetJsonResult build_csv_chart_element_json(std::string_view csv_text,
                                                                   std::string_view rel_asset_path,
                                                                   std::string_view stem);

// Analyzes a source code file (.cpp, .cu, .hpp, .py, .rs, .js, .ts) and builds a Cueframe code
// element JSON with auto-detected logical blocks / HPC barriers as `spotlight` line targets.
[[nodiscard]] ImportedAssetJsonResult build_code_element_json(std::string_view source_text,
                                                              std::string_view ext,
                                                              std::string_view stem);

} // namespace cueframe::import
