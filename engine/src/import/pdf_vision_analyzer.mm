#include "cueframe/import/pdf_vision_analyzer.hpp"

#include <CoreGraphics/CoreGraphics.h>
#include <Foundation/Foundation.h>
#include <ImageIO/ImageIO.h>
#include <PDFKit/PDFKit.h>
#include <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <Vision/Vision.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace cueframe::import {

namespace {

std::string ascii_lower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

bool is_stopword(std::string_view w) {
  static const std::unordered_set<std::string_view> kStop = {
      "the",  "and", "for", "with", "from", "this", "that", "into", "over",
      "page", "fig", "via", "per",  "del",  "della", "con", "che",
  };
  return kStop.find(w) != kStop.end();
}

std::vector<std::string> extract_triggers_from_text(std::string_view text) {
  std::vector<std::string> words;
  std::string cur;
  for (const char c : text) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0) {
      cur.push_back(static_cast<char>(std::tolower(uc)));
    } else if (!cur.empty()) {
      words.push_back(cur);
      cur.clear();
    }
  }
  if (!cur.empty()) {
    words.push_back(cur);
  }

  std::vector<std::string> out;
  // Prefer crisp 2-word technical phrases first, then strong single keywords >= 4 chars.
  for (std::size_t i = 0U; i + 1U < words.size() && out.size() < 2U; ++i) {
    if (words[i].size() >= 3U && words[i + 1U].size() >= 3U && !is_stopword(words[i]) &&
        !is_stopword(words[i + 1U])) {
      out.push_back(words[i] + " " + words[i + 1U]);
    }
  }
  for (const std::string& w : words) {
    if (out.size() >= 4U) {
      break;
    }
    if (w.size() >= 4U && !is_stopword(w) &&
        std::find(out.begin(), out.end(), w) == out.end()) {
      out.push_back(w);
    }
  }
  return out;
}

bool text_looks_like_chart(std::string_view text) {
  const std::string low = ascii_lower(text);
  static constexpr std::string_view kChartHints[] = {
      "latency", "throughput", "scaling", "tflops", "speedup", "efficiency",
      "benchmark", "bandwidth", "p99", "chart", "plot", "gpus", "nodes", "ms", "%",
  };
  int hits = 0;
  for (const auto h : kChartHints) {
    if (low.find(h) != std::string::npos) {
      ++hits;
    }
  }
  return hits >= 1;
}

struct OcrBox {
  float x{0.0F};
  float y{0.0F};
  float w{0.0F};
  float h{0.0F};
  std::string text;
};

float intersection_ratio_of_small(const OcrBox& txt, float rx, float ry, float rw, float rh) {
  const float x0 = std::max(txt.x, rx);
  const float y0 = std::max(txt.y, ry);
  const float x1 = std::min(txt.x + txt.w, rx + rw);
  const float y1 = std::min(txt.y + txt.h, ry + rh);
  if (x1 <= x0 || y1 <= y0) {
    return 0.0F;
  }
  const float inter = (x1 - x0) * (y1 - y0);
  const float area = std::max(1e-6F, txt.w * txt.h);
  return inter / area;
}

} // namespace

int get_pdf_page_count(const std::filesystem::path& pdf_path) {
  @autoreleasepool {
    NSString* path_ns = [NSString stringWithUTF8String:pdf_path.c_str()];
    if (path_ns == nil) {
      return 0;
    }
    NSURL* url = [NSURL fileURLWithPath:path_ns];
    PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
    if (doc == nil) {
      return 0;
    }
    return static_cast<int>(doc.pageCount);
  }
}

std::string extract_pdf_page_title(const std::filesystem::path& pdf_path, int page_number_1based) {
  @autoreleasepool {
    NSString* path_ns = [NSString stringWithUTF8String:pdf_path.c_str()];
    if (path_ns == nil) {
      return {};
    }
    NSURL* url = [NSURL fileURLWithPath:path_ns];
    PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
    if (doc == nil || doc.pageCount == 0U) {
      return {};
    }
    const int total = static_cast<int>(doc.pageCount);
    const NSUInteger page_idx =
        static_cast<NSUInteger>(std::clamp(page_number_1based - 1, 0, total - 1));
    PDFPage* page = [doc pageAtIndex:page_idx];
    if (page == nil) {
      return {};
    }
    const CGRect bounds = [page boundsForBox:kPDFDisplayBoxMediaBox];
    const double page_h = std::max(1.0, static_cast<double>(bounds.size.height));
    PDFSelection* full_sel = [page selectionForRect:bounds];
    if (full_sel == nil) {
      return {};
    }
    std::string best_title;
    float best_y = 0.25F;
    for (PDFSelection* ls in [full_sel selectionsByLine]) {
      NSString* s = ls.string;
      if (s == nil || s.length == 0U) {
        continue;
      }
      const char* utf8 = [s UTF8String];
      if (utf8 == nullptr || utf8[0] == '\0') {
        continue;
      }
      std::string line(utf8);
      // Strip Unicode Object Replacement Character (U+FFFC, "￼") emitted by PDFKit for inline images.
      for (std::size_t pos = 0U; (pos = line.find("\xEF\xBF\xBC", pos)) != std::string::npos;) {
        line.erase(pos, 3U);
      }
      while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r' ||
                               line.front() == '\n')) {
        line.erase(line.begin());
      }
      while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r' ||
                               line.back() == '\n')) {
        line.pop_back();
      }
      if (line.size() < 3U) {
        continue;
      }
      const CGRect lb = [ls boundsForPage:page];
      const float h = static_cast<float>(lb.size.height / page_h);
      const float y =
          std::clamp(1.0F - static_cast<float>((lb.origin.y - bounds.origin.y) / page_h) - h,
                     0.0F, 1.0F);
      if (y < best_y) {
        best_y = y;
        best_title = (line.size() > 64U) ? line.substr(0U, 64U) : line;
      }
    }
    return best_title;
  }
}

std::vector<std::uint8_t> render_pdf_page_to_png(const std::filesystem::path& pdf_path,
                                                 int page_number_1based, int max_width) {
  std::vector<std::uint8_t> png_out;
  @autoreleasepool {
    NSString* path_ns = [NSString stringWithUTF8String:pdf_path.c_str()];
    if (path_ns == nil) {
      return png_out;
    }
    NSURL* url = [NSURL fileURLWithPath:path_ns];
    PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
    if (doc == nil || doc.pageCount == 0U) {
      return png_out;
    }

    const int total = static_cast<int>(doc.pageCount);
    const NSUInteger page_idx =
        static_cast<NSUInteger>(std::clamp(page_number_1based - 1, 0, total - 1));
    PDFPage* page = [doc pageAtIndex:page_idx];
    if (page == nil) {
      return png_out;
    }

    const CGRect bounds = [page boundsForBox:kPDFDisplayBoxMediaBox];
    const double page_w = std::max(1.0, static_cast<double>(bounds.size.width));
    const double page_h = std::max(1.0, static_cast<double>(bounds.size.height));
    const std::size_t img_w = static_cast<std::size_t>(std::clamp(max_width, 320, 2560));
    const std::size_t img_h = static_cast<std::size_t>(
        std::clamp(static_cast<double>(img_w) * (page_h / page_w), 180.0, 2560.0));

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(nullptr, img_w, img_h, 8U, img_w * 4U, cs,
                                             kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
      return png_out;
    }

    // Fill crisp neutral background in case PDF page has transparent canvas.
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
    CGContextFillRect(ctx, CGRectMake(0.0, 0.0, static_cast<CGFloat>(img_w),
                                      static_cast<CGFloat>(img_h)));
    CGContextScaleCTM(ctx, static_cast<CGFloat>(img_w) / static_cast<CGFloat>(page_w),
                      static_cast<CGFloat>(img_h) / static_cast<CGFloat>(page_h));
    CGContextTranslateCTM(ctx, -bounds.origin.x, -bounds.origin.y);
    [page drawWithBox:kPDFDisplayBoxMediaBox toContext:ctx];

    CGImageRef cg_img = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    if (cg_img == nullptr) {
      return png_out;
    }

    NSMutableData* data = [NSMutableData data];
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(
        (__bridge CFMutableDataRef)data, (__bridge CFStringRef)UTTypePNG.identifier, 1U, nullptr);
    if (dest != nullptr) {
      CGImageDestinationAddImage(dest, cg_img, nullptr);
      if (CGImageDestinationFinalize(dest) && data.length > 0U) {
        const auto* ptr = static_cast<const std::uint8_t*>(data.bytes);
        png_out.assign(ptr, ptr + data.length);
      }
      CFRelease(dest);
    }
    CGImageRelease(cg_img);
  }
  return png_out;
}

namespace {

bool parse_hex_rgb(std::string_view hex, int& r, int& g, int& b) {
  if (!hex.empty() && hex.front() == '#') {
    hex.remove_prefix(1U);
  }
  if (hex.size() != 6U) {
    return false;
  }
  auto hex_byte = [](char hi, char lo) -> int {
    auto d = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
      if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
      return -1;
    };
    const int a = d(hi);
    const int c = d(lo);
    return (a >= 0 && c >= 0) ? ((a << 4) | c) : -1;
  };
  r = hex_byte(hex[0], hex[1]);
  g = hex_byte(hex[2], hex[3]);
  b = hex_byte(hex[4], hex[5]);
  return r >= 0 && g >= 0 && b >= 0;
}

} // namespace

ChartPlotAreaNorm detect_pdf_chart_plot_area(const std::filesystem::path& pdf_path,
                                             int page_number_1based, float frame_x, float frame_y,
                                             float frame_w, float frame_h,
                                             std::string_view grid_hex, std::string_view bg_hex) {
  ChartPlotAreaNorm out;
  @autoreleasepool {
    NSString* path_ns = [NSString stringWithUTF8String:pdf_path.c_str()];
    if (path_ns == nil) {
      return out;
    }
    NSURL* url = [NSURL fileURLWithPath:path_ns];
    PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
    if (doc == nil || doc.pageCount == 0U) {
      return out;
    }
    const int total = static_cast<int>(doc.pageCount);
    const NSUInteger page_idx =
        static_cast<NSUInteger>(std::clamp(page_number_1based - 1, 0, total - 1));
    PDFPage* page = [doc pageAtIndex:page_idx];
    if (page == nil) {
      return out;
    }

    const CGRect bounds = [page boundsForBox:kPDFDisplayBoxMediaBox];
    const double page_w = std::max(1.0, static_cast<double>(bounds.size.width));
    const double page_h = std::max(1.0, static_cast<double>(bounds.size.height));
    const std::size_t img_w = 1280U;
    const std::size_t img_h =
        static_cast<std::size_t>(std::clamp(1280.0 * (page_h / page_w), 360.0, 1280.0));

    std::vector<std::uint8_t> rgba(img_w * img_h * 4U, 255U);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba.data(), img_w, img_h, 8U, img_w * 4U, cs,
                                             kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
      return out;
    }
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
    CGContextFillRect(ctx, CGRectMake(0.0, 0.0, static_cast<CGFloat>(img_w),
                                      static_cast<CGFloat>(img_h)));
    CGContextScaleCTM(ctx, static_cast<CGFloat>(img_w) / static_cast<CGFloat>(page_w),
                      static_cast<CGFloat>(img_h) / static_cast<CGFloat>(page_h));
    CGContextTranslateCTM(ctx, -bounds.origin.x, -bounds.origin.y);
    [page drawWithBox:kPDFDisplayBoxMediaBox toContext:ctx];
    CGContextRelease(ctx);

    (void)grid_hex;
    int br = 255, bg = 253, bb = 248;
    (void)parse_hex_rgb(bg_hex, br, bg, bb);

    const int fx0 = std::clamp(static_cast<int>(frame_x * static_cast<float>(img_w)), 0,
                               static_cast<int>(img_w) - 1);
    const int fx1 = std::clamp(static_cast<int>((frame_x + frame_w) * static_cast<float>(img_w)),
                               fx0 + 10, static_cast<int>(img_w) - 1);
    const int fy0 = std::clamp(
        static_cast<int>((frame_y - 0.01F) * static_cast<float>(img_h)), 0,
        static_cast<int>(img_h) - 1);
    const int fy1 = std::clamp(
        static_cast<int>((frame_y + frame_h + 0.02F) * static_cast<float>(img_h)), fy0 + 10,
        static_cast<int>(img_h) - 1);
    const int frame_px_w = std::max(1, fx1 - fx0);

    // Find every row that contains a continuous horizontal line (gridline or 0-axis baseline)
    // spanning >= 55% of the chart frame width without gaps. Using longest contiguous non-bg run
    // automatically excludes Y-axis numbers (separated by background margin) and works on ANY
    // anti-aliased gridline stroke weight or color!
    struct GridRow {
      int y;
      int run_start;
      int run_end;
      int run_len;
    };
    std::vector<GridRow> grid_rows;

    for (int py = fy0; py <= fy1; ++py) {
      int best_start = fx0;
      int best_end = fx0;
      int best_len = 0;

      int cur_start = -1;
      int gap = 0;
      for (int px = fx0; px <= fx1; ++px) {
        const std::size_t off =
            (static_cast<std::size_t>(py) * img_w + static_cast<std::size_t>(px)) * 4U;
        const int bg_dist = std::abs(static_cast<int>(rgba[off]) - br) +
                            std::abs(static_cast<int>(rgba[off + 1U]) - bg) +
                            std::abs(static_cast<int>(rgba[off + 2U]) - bb);
        if (bg_dist > 6) {
          if (cur_start < 0) {
            cur_start = px;
          }
          gap = 0;
          const int cur_len = px - cur_start + 1;
          if (cur_len > best_len) {
            best_len = cur_len;
            best_start = cur_start;
            best_end = px;
          }
        } else if (cur_start >= 0) {
          ++gap;
          if (gap > 2) {
            cur_start = -1;
          }
        }
      }

      if (best_len >= static_cast<int>(0.55 * static_cast<double>(frame_px_w))) {
        grid_rows.push_back(
            GridRow{.y = py, .run_start = best_start, .run_end = best_end, .run_len = best_len});
      }
    }

    if (grid_rows.size() >= 2U) {
      const int top_y = grid_rows.front().y;
      const int bot_y = grid_rows.back().y;

      std::vector<int> lefts;
      std::vector<int> rights;
      lefts.reserve(grid_rows.size());
      rights.reserve(grid_rows.size());
      for (const auto& r : grid_rows) {
        lefts.push_back(r.run_start);
        rights.push_back(r.run_end);
      }
      std::sort(lefts.begin(), lefts.end());
      std::sort(rights.begin(), rights.end());
      const int left_x = lefts[lefts.size() / 2U];
      const int right_x = rights[rights.size() / 2U];

      if ((bot_y - top_y) >= 30 && (right_x - left_x) >= 40) {
        out.detected = true;
        out.x = static_cast<float>(left_x) / static_cast<float>(img_w);
        out.y = static_cast<float>(top_y) / static_cast<float>(img_h);
        out.w = static_cast<float>(right_x - left_x) / static_cast<float>(img_w);
        out.h = static_cast<float>(bot_y - top_y) / static_cast<float>(img_h);
      }
    }
  }
  return out;
}

PdfPageVisionResult analyze_pdf_page_vision(const std::filesystem::path& pdf_path,
                                            int page_number_1based) {
  PdfPageVisionResult res;
  res.page_number = std::max(1, page_number_1based);

  @autoreleasepool {
    NSString* path_ns = [NSString stringWithUTF8String:pdf_path.c_str()];
    if (path_ns == nil) {
      res.error = "Invalid UTF-8 PDF path";
      return res;
    }
    NSURL* url = [NSURL fileURLWithPath:path_ns];
    PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
    if (doc == nil || doc.pageCount == 0U) {
      res.error = "Cannot open PDF document via PDFKit: " + pdf_path.string();
      return res;
    }

    res.page_count = static_cast<int>(doc.pageCount);
    const NSUInteger page_idx =
        static_cast<NSUInteger>(std::clamp(res.page_number - 1, 0, res.page_count - 1));
    PDFPage* page = [doc pageAtIndex:page_idx];
    if (page == nil) {
      res.error = "PDF page index out of bounds";
      return res;
    }

    // Render PDF page into an in-memory 1280x720 RGBA CGImage for fast Apple Vision rectangle detection.
    const CGRect bounds = [page boundsForBox:kPDFDisplayBoxMediaBox];
    const double page_w = std::max(1.0, static_cast<double>(bounds.size.width));
    const double page_h = std::max(1.0, static_cast<double>(bounds.size.height));
    const std::size_t img_w = 1280U;
    const std::size_t img_h = static_cast<std::size_t>(
        std::clamp(static_cast<double>(img_w) * (page_h / page_w), 480.0, 1280.0));

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(nullptr, img_w, img_h, 8U, img_w * 4U, cs,
                                             kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
      res.error = "Failed to allocate CoreGraphics bitmap context";
      return res;
    }

    CGContextSetRGBFillColor(ctx, 0.05, 0.06, 0.08, 1.0);
    CGContextFillRect(ctx, CGRectMake(0.0, 0.0, static_cast<CGFloat>(img_w),
                                      static_cast<CGFloat>(img_h)));
    CGContextScaleCTM(ctx, static_cast<CGFloat>(img_w) / static_cast<CGFloat>(page_w),
                      static_cast<CGFloat>(img_h) / static_cast<CGFloat>(page_h));
    [page drawWithBox:kPDFDisplayBoxMediaBox toContext:ctx];

    CGImageRef cg_img = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    if (cg_img == nullptr) {
      res.error = "Failed to rasterize PDF page";
      return res;
    }

    // 1. Extract native vector text lines + exact bounds directly from PDFKit (< 1 ms!).
    std::vector<OcrBox> ocr_boxes;
    PDFSelection* full_sel = [page selectionForRect:bounds];
    if (full_sel != nil) {
      NSArray<PDFSelection*>* line_sels = [full_sel selectionsByLine];
      for (PDFSelection* ls in line_sels) {
        NSString* s = ls.string;
        if (s == nil || s.length == 0U) {
          continue;
        }
        const char* utf8 = [s UTF8String];
        if (utf8 == nullptr || utf8[0] == '\0') {
          continue;
        }
        const CGRect lb = [ls boundsForPage:page];
        const float x = std::clamp(
            static_cast<float>((lb.origin.x - bounds.origin.x) / page_w), 0.0F, 1.0F);
        const float w = std::clamp(static_cast<float>(lb.size.width / page_w), 0.01F, 1.0F - x);
        const float h = std::clamp(static_cast<float>(lb.size.height / page_h), 0.01F, 1.0F);
        const float y = std::clamp(
            1.0F - static_cast<float>((lb.origin.y - bounds.origin.y) / page_h) - h, 0.0F,
            1.0F - h);
        ocr_boxes.push_back(OcrBox{.x = x, .y = y, .w = w, .h = h, .text = std::string(utf8)});
      }
    }

    // 2. Always run VNDetectRectanglesRequest (< 25 ms) to locate visual chart/diagram boxes;
    //    only invoke Vision OCR Fast when the PDF has no embedded vector text (scanned/image PDF).
    VNDetectRectanglesRequest* rect_req = [[VNDetectRectanglesRequest alloc] init];
    rect_req.maximumObservations = 10;
    rect_req.minimumConfidence = 0.50F;
    rect_req.minimumAspectRatio = 0.25F;
    rect_req.maximumAspectRatio = 1.0F;
    rect_req.minimumSize = 0.08F;

    NSMutableArray<VNRequest*>* requests = [NSMutableArray arrayWithObject:rect_req];
    VNRecognizeTextRequest* text_req = nil;
    if (ocr_boxes.size() < 2U) {
      text_req = [[VNRecognizeTextRequest alloc] init];
      text_req.recognitionLevel = VNRequestTextRecognitionLevelFast;
      text_req.usesLanguageCorrection = YES;
      [requests addObject:text_req];
    }

    VNImageRequestHandler* handler =
        [[VNImageRequestHandler alloc] initWithCGImage:cg_img options:@{}];
    NSError* vn_err = nil;
    (void)[handler performRequests:requests error:&vn_err];
    CGImageRelease(cg_img);

    if (text_req != nil) {
      for (VNRecognizedTextObservation* obs in text_req.results) {
        NSArray<VNRecognizedText*>* cands = [obs topCandidates:1];
        if (cands == nil || cands.count == 0U) {
          continue;
        }
        const char* utf8 = [cands.firstObject.string UTF8String];
        if (utf8 == nullptr || utf8[0] == '\0') {
          continue;
        }
        const CGRect bb = obs.boundingBox;
        const float x = std::clamp(static_cast<float>(bb.origin.x), 0.0F, 1.0F);
        const float w = std::clamp(static_cast<float>(bb.size.width), 0.01F, 1.0F - x);
        const float h = std::clamp(static_cast<float>(bb.size.height), 0.01F, 1.0F);
        const float y = std::clamp(1.0F - static_cast<float>(bb.origin.y) - h, 0.0F, 1.0F - h);
        ocr_boxes.push_back(OcrBox{.x = x, .y = y, .w = w, .h = h, .text = std::string(utf8)});
      }
    }

    // Pick topmost text line (y < 0.16) as inferred slide title.
    float best_title_y = 0.18F;
    for (const OcrBox& ob : ocr_boxes) {
      if (ob.y < best_title_y && ob.text.size() >= 4U) {
        best_title_y = ob.y;
        res.page_title = ob.text;
      }
    }
    if (res.page_title.empty()) {
      res.page_title =
          pdf_path.stem().string() + " — Page " + std::to_string(res.page_number);
    }

    // 2. Pair detected visual rectangles with OCR text inside them.
    int reg_idx = 0;
    for (VNRectangleObservation* rob in rect_req.results) {
      const CGRect bb = rob.boundingBox;
      const float x = std::clamp(static_cast<float>(bb.origin.x), 0.0F, 0.98F);
      const float w = std::clamp(static_cast<float>(bb.size.width), 0.04F, 1.0F - x);
      const float h = std::clamp(static_cast<float>(bb.size.height), 0.04F, 1.0F);
      const float y = std::clamp(1.0F - static_cast<float>(bb.origin.y) - h, 0.0F, 1.0F - h);

      // Ignore full-page outer frame border (> 88% of slide area).
      if (w * h > 0.85F) {
        continue;
      }

      std::string inner_text;
      for (const OcrBox& ob : ocr_boxes) {
        if (intersection_ratio_of_small(ob, x, y, w, h) >= 0.45F) {
          if (!inner_text.empty()) {
            inner_text.push_back(' ');
          }
          inner_text += ob.text;
        }
      }

      ++reg_idx;
      VisionDetectedRegion reg;
      reg.x = x;
      reg.y = y;
      reg.w = w;
      reg.h = h;
      reg.kind = text_looks_like_chart(inner_text) ? "chart" : "diagram";
      if (!inner_text.empty()) {
        reg.label = (inner_text.size() > 36U) ? inner_text.substr(0U, 36U) : inner_text;
        reg.triggers = extract_triggers_from_text(inner_text);
      }
      if (reg.label.empty()) {
        reg.label = "Region " + std::to_string(reg_idx);
      }
      if (reg.triggers.empty()) {
        reg.triggers.push_back("region " + std::to_string(reg_idx));
      }
      res.regions.push_back(std::move(reg));
    }

    // 3. Fallback for borderless slides (no drawn rectangle outlines): build regions from OCR clusters.
    if (res.regions.empty()) {
      int fallback_idx = 0;
      for (const OcrBox& ob : ocr_boxes) {
        if (ob.y < 0.14F || ob.text.size() < 5U || fallback_idx >= 5) {
          continue;
        }
        ++fallback_idx;
        VisionDetectedRegion reg;
        reg.x = std::max(0.02F, ob.x - 0.03F);
        reg.y = std::max(0.02F, ob.y - 0.03F);
        reg.w = std::min(1.0F - reg.x, ob.w + 0.06F);
        reg.h = std::min(1.0F - reg.y, std::max(0.14F, ob.h + 0.08F));
        reg.kind = text_looks_like_chart(ob.text) ? "chart" : "diagram";
        reg.label = (ob.text.size() > 36U) ? ob.text.substr(0U, 36U) : ob.text;
        reg.triggers = extract_triggers_from_text(ob.text);
        if (reg.triggers.empty()) {
          reg.triggers.push_back("section " + std::to_string(fallback_idx));
        }
        res.regions.push_back(std::move(reg));
      }
    }

    // Sort regions left-to-right, top-to-bottom for natural reading order.
    std::sort(res.regions.begin(), res.regions.end(), [](const auto& a, const auto& b) {
      if (std::abs(a.y - b.y) > 0.15F) {
        return a.y < b.y;
      }
      return a.x < b.x;
    });

    res.ok = true;
    return res;
  }
}

} // namespace cueframe::import
