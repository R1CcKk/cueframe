# Third-Party License Policy & Notices

To preserve full commercial distribution and due-diligence readiness, **Deckavox strictly prohibits GPL, AGPL, LGPL (statically linked), and Non-Commercial (`CC-BY-NC`) dependencies or model checkpoints** inside distributable binaries.

## Active Dependency Matrix

| Component | Active Library / Implementation | License | Commercial & Proprietary Safe |
| :--- | :--- | :--- | :--- |
| Audio Capture & Device Switching | Apple `CoreAudio` / `AudioToolbox` (`AudioQueue`) | Apple System SDK | Yes |
| Lock-Free Audio Pipeline | Native `deckavox::audio::SpscRingBuffer` | Apache-2.0 | Yes |
| Streaming ASR & VAD | `whisper.cpp` (v1.9.6, static) + `ggml` (static Metal/CPU) + Apple `Speech.framework` | MIT / Apple System SDK | Yes |
| On-Device Whisper Model | OpenAI Whisper `ggml-base.bin` (downloaded locally, git-ignored, bundled in `.app`) | MIT | Yes |
| Cue Matching & Slide Navigation | Native C++20 `HybridMatcher`, `HashedNgramEmbedder`, `SlideNavigator` | Apache-2.0 | Yes |
| JSON Parsing & Schema Validation | `simdjson` (v4.6.11, static) | Apache-2.0 | Yes |
| `.dvox` Portable Archives & OOXML PPTX Parser | `zlib` (macOS System SDK) + native C++20 ZIP/XML implementation | zlib / Apache-2.0 | Yes |
| PDF Rendering & Vision Region Detection | Apple `PDFKit` + `Vision.framework` + `CoreGraphics` | Apple System SDK | Yes |
| Native macOS Desktop Shell | Apple `AppKit` + `WebKit` (`WKWebView`) | Apple System SDK | Yes |
| Dynamic Charts, Camera & UI Motion | Native SVG2, Canvas, CSS GPU Compositor & Web Animations API | Apache-2.0 | Yes |

> **Checklist rule before adding any dependency or model checkpoint:** verify license text, confirm absence of copyleft/non-commercial clauses, pin exact version + SHA-256 hash, and record attribution notice in this file.
