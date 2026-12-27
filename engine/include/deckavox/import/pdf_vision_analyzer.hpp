#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace deckavox::import {

struct VisionDetectedRegion {
  float x{0.0F};
  float y{0.0F};
  float w{0.2F};
  float h{0.2F};
  std::string label;
  std::string kind; // "chart" or "diagram"
  std::vector<std::string> triggers;
};

struct PdfPageVisionResult {
  bool ok{false};
  std::string error;
  int page_count{0};
  int page_number{1}; // 1-based
  std::string page_title;
  std::vector<VisionDetectedRegion> regions;
};

// Returns total number of pages in a PDF file using macOS PDFKit (0 on failure).
[[nodiscard]] int get_pdf_page_count(const std::filesystem::path& pdf_path);

// Fast (<1 ms) vector title extraction for a single 1-based PDF page without rasterizing.
[[nodiscard]] std::string extract_pdf_page_title(const std::filesystem::path& pdf_path,
                                                 int page_number_1based = 1);

// Renders a single 1-based PDF page into crisp Retina PNG bytes (max_width px) via PDFKit +
// CoreGraphics/ImageIO so the browser renders strictly ONE isolated page as a native GPU <img>
// texture with smooth 120fps pan & zoom and zero continuous-scroll page bleeding.
[[nodiscard]] std::vector<std::uint8_t> render_pdf_page_to_png(
    const std::filesystem::path& pdf_path, int page_number_1based = 1, int max_width = 1920);

struct ChartPlotAreaNorm {
  bool detected{false};
  float x{0.0F};
  float y{0.0F};
  float w{0.0F};
  float h{0.0F};
};

// Measures the exact pixel-accurate inner plot area [x, y, w, h] (strictly between the top
// gridline and the 0-axis baseline, right of Y labels and above X labels) directly from the
// rendered PDF page inside a known OOXML chart frame. Zero hardcoded margins!
[[nodiscard]] ChartPlotAreaNorm detect_pdf_chart_plot_area(
    const std::filesystem::path& pdf_path, int page_number_1based, float frame_x, float frame_y,
    float frame_w, float frame_h, std::string_view grid_hex = "#DBD3C2",
    std::string_view bg_hex = "#FFFDF8");

// Renders a 1-based PDF page via CoreGraphics/PDFKit and runs Apple M2 Neural Engine
// Vision.framework (VNDetectRectanglesRequest + VNRecognizeTextRequest) to auto-detect
// visual chart/diagram boxes and pre-populate OCR labels & voice triggers.
[[nodiscard]] PdfPageVisionResult analyze_pdf_page_vision(const std::filesystem::path& pdf_path,
                                                          int page_number_1based = 1);

} // namespace deckavox::import
