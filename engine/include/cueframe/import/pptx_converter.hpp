#pragma once

#include <filesystem>
#include <string>

namespace cueframe::import {

struct PptxConversionResult {
  bool ok{false};
  std::string renderer; // "LibreOffice", "Keynote", or "PowerPoint"
  std::string error;
};

// Converts a .pptx file into a pixel-faithful vector .pdf using locally installed
// presentation renderers (LibreOffice headless -> Apple Keynote -> Microsoft PowerPoint).
// Uses posix_spawn directly with argument arrays (never invokes /bin/sh).
[[nodiscard]] PptxConversionResult convert_pptx_to_pdf_native(
    const std::filesystem::path& pptx_abs_path, const std::filesystem::path& pdf_out_abs_path);

} // namespace cueframe::import
