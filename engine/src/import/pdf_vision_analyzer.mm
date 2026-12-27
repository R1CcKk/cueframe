#include "deckavox/import/pdf_vision_analyzer.hpp"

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

namespace deckavox::import {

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
      "a",   "an",  "the", "and", "or",  "of",  "to",  "in",  "on",  "at",  "by",  "is",
      "it",  "as",  "be",  "for", "with", "from", "this", "that", "into", "over", "you",
      "can", "are", "how", "who", "what", "when", "then", "than", "page", "fig", "via",
      "per", "del", "della", "con", "che", "una", "uno", "gli", "dei", "delle",
  };
  return kStop.find(w) != kStop.end();
}

std::string clean_pdf_line(std::string_view raw) {
  std::string out(raw);
  // Strip Unicode Object Replacement Character (U+FFFC) emitted by PDFKit for inline images.
  for (std::size_t pos = 0U; (pos = out.find("\xEF\xBF\xBC", pos)) != std::string::npos;) {
    out.erase(pos, 3U);
  }
  while (!out.empty() &&
         (out.front() == ' ' || out.front() == '\t' || out.front() == '\r' || out.front() == '\n')) {
    out.erase(out.begin());
  }
  while (!out.empty() &&
         (out.back() == ' ' || out.back() == '\t' || out.back() == '\r' || out.back() == '\n')) {
    out.pop_back();
  }
  return out;
}

bool is_digits_only(std::string_view s) {
  if (s.empty()) return false;
  for (const char c : s) {
    if (std::isdigit(static_cast<unsigned char>(c)) == 0) return false;
  }
  return true;
}

std::vector<std::string> tokenize_heading_words(std::string_view text) {
  std::vector<std::string> words;
  std::string cur;
  for (const char c : text) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '+' || c == '#' || c == '-') {
      cur.push_back(static_cast<char>(std::tolower(uc)));
    } else if (!cur.empty()) {
      while (!cur.empty() && cur.front() == '-') cur.erase(cur.begin());
      while (!cur.empty() && cur.back() == '-') cur.pop_back();
      if (!cur.empty()) words.push_back(cur);
      cur.clear();
    }
  }
  if (!cur.empty()) {
    while (!cur.empty() && cur.front() == '-') cur.erase(cur.begin());
    while (!cur.empty() && cur.back() == '-') cur.pop_back();
    if (!cur.empty()) words.push_back(cur);
  }
  return words;
}

std::vector<std::string> extract_triggers_from_heading(std::string_view heading,
                                                       std::string_view body = {}) {
  std::vector<std::string> out;
  auto push_unique = [&](const std::string& trig) {
    if (trig.size() < 2U || out.size() >= 4U) return;
    if (trig.size() < 3U && trig != "c++" && trig != "c#") return;
    if (std::find(out.begin(), out.end(), trig) == out.end()) {
      out.push_back(trig);
    }
  };

  const auto h_words = tokenize_heading_words(heading);
  // 1. Primary trigger: the full concise heading / person name itself (e.g. "riccardo mattia",
  //    "python and c++", "describe the project", "emerging profiles").
  if (!h_words.empty() && h_words.size() <= 5U) {
    std::string full;
    for (std::size_t i = 0U; i < h_words.size(); ++i) {
      if (i > 0U) full.push_back(' ');
      full += h_words[i];
    }
    push_unique(full);
  }

  // 2. Concise 2-word non-stopword phrases from heading (skip standalone '+'/'#' tokens).
  auto is_real_word = [](std::string_view w) {
    return w.size() >= 2U && w != "+" && w != "#" && !is_stopword(w);
  };
  for (std::size_t i = 0U; i + 1U < h_words.size() && out.size() < 3U; ++i) {
    if (is_real_word(h_words[i]) && is_real_word(h_words[i + 1U])) {
      push_unique(h_words[i] + " " + h_words[i + 1U]);
    }
  }

  // 3. Distinctive individual tokens from heading (names like "riccardo", "melissa", or "c++", "gemini").
  for (const std::string& w : h_words) {
    if (out.size() >= 4U) break;
    if ((w.size() >= 4U || w == "c++" || w == "c#" || w == "gpu" || w == "cpu" || w == "mpi") &&
        is_real_word(w)) {
      push_unique(w);
    }
  }

  // 4. Fallback to body keywords only if heading yielded fewer than 2 triggers.
  if (out.size() < 2U && !body.empty()) {
    const auto b_words = tokenize_heading_words(body);
    for (std::size_t i = 0U; i + 1U < b_words.size() && out.size() < 3U; ++i) {
      if (b_words[i].size() >= 4U && b_words[i + 1U].size() >= 4U &&
          !is_stopword(b_words[i]) && !is_stopword(b_words[i + 1U])) {
        push_unique(b_words[i] + " " + b_words[i + 1U]);
      }
    }
  }
  return out;
}

float rect_iou(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh) {
  const float x0 = std::max(ax, bx);
  const float y0 = std::max(ay, by);
  const float x1 = std::min(ax + aw, bx + bw);
  const float y1 = std::min(ay + ah, by + bh);
  if (x1 <= x0 || y1 <= y0) return 0.0F;
  const float inter = (x1 - x0) * (y1 - y0);
  const float uni = std::max(1e-6F, aw * ah + bw * bh - inter);
  return inter / uni;
}

bool text_looks_like_chart(std::string_view text) {
  const std::string low = ascii_lower(text);
  static constexpr std::string_view kChartHints[] = {
      "latency", "throughput", "scaling", "tflops", "speedup", "efficiency",
      "benchmark", "bandwidth", "p99", "chart", "plot", "gpus", "nodes", " ms", "%",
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
    const std::size_t img_w = static_cast<std::size_t>(std::clamp(max_width, 320, 3840));
    const std::size_t img_h = static_cast<std::size_t>(
        std::clamp(static_cast<double>(img_w) * (page_h / page_w), 180.0, 3840.0));

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(nullptr, img_w, img_h, 8U, img_w * 4U, cs,
                                             kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
      return png_out;
    }

    // Maximum vector & typography fidelity for razor-sharp 2.5x Retina zooms.
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldSmoothFonts(ctx, true);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);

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
        const std::string cleaned = clean_pdf_line(utf8);
        if (cleaned.empty()) {
          continue;
        }
        const CGRect lb = [ls boundsForPage:page];
        const float x = std::clamp(
            static_cast<float>((lb.origin.x - bounds.origin.x) / page_w), 0.0F, 1.0F);
        const float w = std::clamp(static_cast<float>(lb.size.width / page_w), 0.005F, 1.0F - x);
        const float h = std::clamp(static_cast<float>(lb.size.height / page_h), 0.005F, 1.0F);
        const float y = std::clamp(
            1.0F - static_cast<float>((lb.origin.y - bounds.origin.y) / page_h) - h, 0.0F,
            1.0F - h);
        // Ignore footer page numbers (e.g. "2", "10" in bottom-right corner).
        if (y > 0.88F && (is_digits_only(cleaned) || w < 0.06F)) {
          continue;
        }
        ocr_boxes.push_back(OcrBox{.x = x, .y = y, .w = w, .h = h, .text = cleaned});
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
        const std::string cleaned = clean_pdf_line(utf8);
        if (cleaned.empty()) {
          continue;
        }
        const CGRect bb = obs.boundingBox;
        const float x = std::clamp(static_cast<float>(bb.origin.x), 0.0F, 1.0F);
        const float w = std::clamp(static_cast<float>(bb.size.width), 0.01F, 1.0F - x);
        const float h = std::clamp(static_cast<float>(bb.size.height), 0.01F, 1.0F);
        const float y = std::clamp(1.0F - static_cast<float>(bb.origin.y) - h, 0.0F, 1.0F - h);
        if (y > 0.88F && (is_digits_only(cleaned) || w < 0.06F)) {
          continue;
        }
        ocr_boxes.push_back(OcrBox{.x = x, .y = y, .w = w, .h = h, .text = cleaned});
      }
    }

    // Identify slide title (largest/topmost line in top 18% band) and exclude it from focus cues.
    int title_idx = -1;
    float best_title_score = -1.0F;
    for (std::size_t i = 0U; i < ocr_boxes.size(); ++i) {
      const OcrBox& ob = ocr_boxes[i];
      if (ob.y < 0.17F && ob.text.size() >= 3U) {
        const float score = ob.h * 2.0F - ob.y;
        if (score > best_title_score) {
          best_title_score = score;
          title_idx = static_cast<int>(i);
          res.page_title = ob.text;
        }
      }
    }
    if (res.page_title.empty()) {
      res.page_title =
          pdf_path.stem().string() + " — Page " + std::to_string(res.page_number);
    }

    // Collect visual rectangle candidates from Apple Vision (filtered for valid slide cards/diagrams).
    struct VisualRect {
      float x;
      float y;
      float w;
      float h;
    };
    std::vector<VisualRect> visual_rects;
    for (VNRectangleObservation* rob in rect_req.results) {
      const CGRect bb = rob.boundingBox;
      const float x = std::clamp(static_cast<float>(bb.origin.x), 0.0F, 0.98F);
      const float w = std::clamp(static_cast<float>(bb.size.width), 0.04F, 1.0F - x);
      const float h = std::clamp(static_cast<float>(bb.size.height), 0.04F, 1.0F);
      const float y = std::clamp(1.0F - static_cast<float>(bb.origin.y) - h, 0.0F, 1.0F - h);
      const float area = w * h;
      if (area < 0.015F || area > 0.65F) {
        continue;
      }
      visual_rects.push_back(VisualRect{.x = x, .y = y, .w = w, .h = h});
    }

    // Step 2: Semantic Heading-Anchored Block Clustering!
    // Detects real presentation structure: team member cards (names + roles), column cards
    // (headings + descriptions), stacked bullet cards, and key callouts.
    std::vector<float> content_heights;
    for (std::size_t i = 0U; i < ocr_boxes.size(); ++i) {
      if (static_cast<int>(i) == title_idx) continue;
      if (ocr_boxes[i].y >= 0.16F && ocr_boxes[i].y <= 0.86F) {
        content_heights.push_back(ocr_boxes[i].h);
      }
    }
    float median_h = 0.034F;
    if (!content_heights.empty()) {
      std::sort(content_heights.begin(), content_heights.end());
      median_h = content_heights[content_heights.size() / 2U];
    }

    auto is_heading_candidate = [&](std::size_t i) -> bool {
      if (static_cast<int>(i) == title_idx) return false;
      const OcrBox& ob = ocr_boxes[i];
      if (ob.y < 0.16F || ob.y > 0.80F) return false;
      if (ob.text.size() < 2U || ob.text.size() > 54U) return false;
      if (is_digits_only(ob.text)) return false;
      // Skip sentence-like body lines, lowercase continuations, or quoted paragraphs.
      const char last_ch = ob.text.back();
      if (last_ch == '.' || last_ch == ',' || last_ch == ';' || last_ch == '"') return false;
      if (ob.text.size() >= 3U && ob.text.compare(ob.text.size() - 3U, 3U, "\xE2\x80\x9D") == 0) {
        return false; // Ends with UTF-8 closing curly quote (”)
      }
      if (std::islower(static_cast<unsigned char>(ob.text.front())) != 0) {
        return false; // Mid-sentence wrapped line continuation
      }
      if (ob.w > 0.56F) return false;
      const auto words = tokenize_heading_words(ob.text);
      if (words.empty() || words.size() > 7U) return false;
      return ob.h >= std::max(0.039F, median_h * 1.15F);
    };

    std::vector<std::size_t> heading_indices;
    for (std::size_t i = 0U; i < ocr_boxes.size(); ++i) {
      if (is_heading_candidate(i)) {
        heading_indices.push_back(i);
      }
    }
    std::sort(heading_indices.begin(), heading_indices.end(), [&](std::size_t a, std::size_t b) {
      if (std::abs(ocr_boxes[a].y - ocr_boxes[b].y) > 0.06F) {
        return ocr_boxes[a].y < ocr_boxes[b].y;
      }
      return ocr_boxes[a].x < ocr_boxes[b].x;
    });

    std::vector<bool> line_claimed(ocr_boxes.size(), false);
    if (title_idx >= 0) {
      line_claimed[static_cast<std::size_t>(title_idx)] = true;
    }
    for (const std::size_t hi : heading_indices) {
      line_claimed[hi] = true;
    }

    auto add_deduped_region = [&](VisionDetectedRegion cand) {
      for (const auto& existing : res.regions) {
        if (rect_iou(existing.x, existing.y, existing.w, existing.h, cand.x, cand.y, cand.w,
                     cand.h) > 0.45F) {
          return;
        }
      }
      res.regions.push_back(std::move(cand));
    };

    for (const std::size_t hi : heading_indices) {
      const OcrBox& hbox = ocr_boxes[hi];

      // Determine horizontal column ceiling (halfway to nearest right-side sibling heading)
      // and vertical ceiling (next heading stacked below in the same column).
      float col_right_limit = 1.0F;
      float col_bottom_limit = 0.88F;
      for (const std::size_t other : heading_indices) {
        if (other == hi) continue;
        const OcrBox& ob = ocr_boxes[other];
        if (std::abs(ob.y - hbox.y) < 0.08F && ob.x > hbox.x + 0.06F) {
          col_right_limit = std::min(col_right_limit, ob.x - 0.015F);
        }
        if (ob.y > hbox.y + 0.03F && std::abs(ob.x - hbox.x) < 0.14F) {
          col_bottom_limit = std::min(col_bottom_limit, ob.y - 0.015F);
        }
      }

      float min_x = hbox.x;
      float min_y = hbox.y;
      float max_x = hbox.x + hbox.w;
      float max_y = hbox.y + hbox.h;
      std::string body_text;

      // Gather candidate body lines in vertical order and attach contiguous ones under this heading.
      std::vector<std::size_t> body_cands;
      for (std::size_t j = 0U; j < ocr_boxes.size(); ++j) {
        if (line_claimed[j]) continue;
        const OcrBox& b = ocr_boxes[j];
        if (b.y < hbox.y + hbox.h * 0.4F || b.y >= col_bottom_limit) continue;
        if (b.x + b.w > col_right_limit + 0.02F) continue;
        const bool left_aligned = std::abs(b.x - hbox.x) <= 0.055F;
        const float x_ov = std::min(max_x + 0.05F, b.x + b.w) - std::max(min_x - 0.02F, b.x);
        const bool horiz_in_col = left_aligned || (x_ov > 0.03F && b.x >= hbox.x - 0.03F);
        if (horiz_in_col) {
          body_cands.push_back(j);
        }
      }
      std::sort(body_cands.begin(), body_cands.end(),
                [&](std::size_t a, std::size_t b) { return ocr_boxes[a].y < ocr_boxes[b].y; });

      const float max_v_gap = std::max(0.068F, median_h * 2.3F);
      for (const std::size_t bi : body_cands) {
        const OcrBox& b = ocr_boxes[bi];
        if (b.y - max_y > max_v_gap) {
          break; // Reached a separate footer or unrelated block below
        }
        line_claimed[bi] = true;
        min_x = std::min(min_x, b.x);
        max_x = std::max(max_x, b.x + b.w);
        max_y = std::max(max_y, b.y + b.h);
        if (!body_text.empty()) body_text.push_back(' ');
        body_text += b.text;
      }

      // Add clean visual breathing margin around heading + body block.
      float rx = std::max(0.015F, min_x - 0.022F);
      float ry = std::max(0.015F, min_y - 0.022F);
      float rw = std::min(1.0F - rx, (max_x - min_x) + 0.044F);
      float rh = std::min(1.0F - ry, (max_y - min_y) + 0.044F);

      // If Vision found an exact card border enclosing ONLY this heading block, snap cleanly to it!
      for (const auto& vr : visual_rects) {
        if (intersection_ratio_of_small(hbox, vr.x, vr.y, vr.w, vr.h) >= 0.75F &&
            vr.w * vr.h <= 0.38F) {
          bool encloses_other_heading = false;
          for (const std::size_t other : heading_indices) {
            if (other != hi &&
                intersection_ratio_of_small(ocr_boxes[other], vr.x, vr.y, vr.w, vr.h) >= 0.5F) {
              encloses_other_heading = true;
              break;
            }
          }
          if (!encloses_other_heading) {
            rx = vr.x;
            ry = vr.y;
            rw = vr.w;
            rh = vr.h;
            break;
          }
        }
      }

      auto triggers = extract_triggers_from_heading(hbox.text, body_text);
      if (triggers.empty()) {
        continue;
      }

      VisionDetectedRegion reg;
      reg.x = rx;
      reg.y = ry;
      reg.w = rw;
      reg.h = rh;
      reg.kind = text_looks_like_chart(hbox.text + " " + body_text) ? "chart" : "diagram";
      reg.label = (hbox.text.size() > 40U) ? hbox.text.substr(0U, 40U) : hbox.text;
      reg.triggers = std::move(triggers);
      add_deduped_region(std::move(reg));
    }

    // Step 3: Add Vision-detected diagram/architecture rectangles ONLY when they wrap real text
    // not already covered by a semantic heading block (e.g. Canva architecture diagrams).
    for (const auto& vr : visual_rects) {
      std::vector<const OcrBox*> inside;
      for (std::size_t i = 0U; i < ocr_boxes.size(); ++i) {
        if (static_cast<int>(i) == title_idx) continue;
        if (intersection_ratio_of_small(ocr_boxes[i], vr.x, vr.y, vr.w, vr.h) >= 0.50F) {
          inside.push_back(&ocr_boxes[i]);
        }
      }
      if (inside.empty()) {
        continue; // Never propose empty decorative boxes ("Region 1")!
      }
      // Pick topmost/largest line inside the visual box as its semantic label.
      std::sort(inside.begin(), inside.end(), [](const OcrBox* a, const OcrBox* b) {
        if (std::abs(a->y - b->y) > 0.03F) return a->y < b->y;
        return a->h > b->h;
      });
      const std::string& head = inside.front()->text;
      std::string rest;
      for (std::size_t k = 1U; k < inside.size(); ++k) {
        if (!rest.empty()) rest.push_back(' ');
        rest += inside[k]->text;
      }
      auto triggers = extract_triggers_from_heading(head, rest);
      if (triggers.empty()) {
        continue;
      }
      VisionDetectedRegion reg;
      reg.x = vr.x;
      reg.y = vr.y;
      reg.w = vr.w;
      reg.h = vr.h;
      reg.kind = text_looks_like_chart(head + " " + rest) ? "chart" : "diagram";
      reg.label = (head.size() > 40U) ? head.substr(0U, 40U) : head;
      reg.triggers = std::move(triggers);
      add_deduped_region(std::move(reg));
    }

    // Step 4: Clean fallback if slide has uniform-font text blocks (no distinct larger headings
    // and no drawn boxes): cluster remaining lines by spatial proximity into semantic paragraphs.
    if (res.regions.empty()) {
      std::vector<std::size_t> rem;
      for (std::size_t i = 0U; i < ocr_boxes.size(); ++i) {
        if (static_cast<int>(i) == title_idx) continue;
        if (ocr_boxes[i].y >= 0.16F && ocr_boxes[i].y <= 0.86F && ocr_boxes[i].text.size() >= 3U) {
          rem.push_back(i);
        }
      }
      std::sort(rem.begin(), rem.end(), [&](std::size_t a, std::size_t b) {
        if (std::abs(ocr_boxes[a].x - ocr_boxes[b].x) > 0.12F) {
          return ocr_boxes[a].x < ocr_boxes[b].x;
        }
        return ocr_boxes[a].y < ocr_boxes[b].y;
      });
      std::vector<bool> used(rem.size(), false);
      for (std::size_t idx = 0U; idx < rem.size() && res.regions.size() < 6U; ++idx) {
        if (used[idx]) continue;
        used[idx] = true;
        const OcrBox& first = ocr_boxes[rem[idx]];
        float min_x = first.x, min_y = first.y;
        float max_x = first.x + first.w, max_y = first.y + first.h;
        std::string body;
        for (std::size_t j = idx + 1U; j < rem.size(); ++j) {
          if (used[j]) continue;
          const OcrBox& nxt = ocr_boxes[rem[j]];
          if (std::abs(nxt.x - first.x) <= 0.06F && nxt.y >= max_y - 0.01F &&
              (nxt.y - max_y) <= 0.055F) {
            used[j] = true;
            min_x = std::min(min_x, nxt.x);
            max_x = std::max(max_x, nxt.x + nxt.w);
            max_y = std::max(max_y, nxt.y + nxt.h);
            if (!body.empty()) body.push_back(' ');
            body += nxt.text;
          }
        }
        auto triggers = extract_triggers_from_heading(first.text, body);
        if (triggers.empty()) continue;
        VisionDetectedRegion reg;
        reg.x = std::max(0.015F, min_x - 0.02F);
        reg.y = std::max(0.015F, min_y - 0.02F);
        reg.w = std::min(1.0F - reg.x, (max_x - min_x) + 0.04F);
        reg.h = std::min(1.0F - reg.y, (max_y - min_y) + 0.04F);
        reg.kind = text_looks_like_chart(first.text + " " + body) ? "chart" : "diagram";
        reg.label = (first.text.size() > 40U) ? first.text.substr(0U, 40U) : first.text;
        reg.triggers = std::move(triggers);
        add_deduped_region(std::move(reg));
      }
    }

    // Sort regions in natural reading order (top-to-bottom row bands, left-to-right within band)
    // and cap at 7 clean semantic focus areas.
    std::sort(res.regions.begin(), res.regions.end(), [](const auto& a, const auto& b) {
      if (std::abs(a.y - b.y) > 0.14F) {
        return a.y < b.y;
      }
      return a.x < b.x;
    });
    if (res.regions.size() > 7U) {
      res.regions.resize(7U);
    }

    res.ok = true;
    return res;
  }
}

} // namespace deckavox::import
