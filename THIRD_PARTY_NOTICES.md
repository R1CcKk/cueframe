# Third-Party License Policy & Notices

To preserve full commercial distribution and acquisition due-diligence readiness, **Cueframe strictly prohibits GPL, AGPL, LGPL (statically linked), and Non-Commercial (`CC-BY-NC`) dependencies or model checkpoints** inside distributable binaries.

## Approved Permissive Dependency Matrix

| Component | Planned / Active Library | License | Commercial & Proprietary Safe |
| :--- | :--- | :--- | :--- |
| Audio Capture & Resampling | `miniaudio` | MIT-0 / Public Domain | Yes |
| Lock-Free Ring Buffer | Native `cueframe::audio::SpscRingBuffer` | Proprietary / MIT | Yes |
| Streaming ASR & VAD | `whisper.cpp` (v1.9.6, active) + `ggml` (v1.3.0, active) + Apple `Speech.framework` | MIT / Apple System SDK | Yes |
| On-Device Whisper Model | OpenAI Whisper `ggml-base.bin` (downloaded locally, git-ignored) | MIT | Yes |
| On-Device Embeddings & Reranker | Native `HashedNgramEmbedder` + `ONNX Runtime` (planned) | MIT | Yes |
| AST Code Parsing | `tree-sitter` | MIT | Yes |
| JSON Serialization | `simdjson` (v4.6.11, active) | Apache-2.0 | Yes |
| PPTX/ZIP Extraction & PDF Vision | `zlib` (macOS System SDK, active) + Apple `PDFKit` / `Vision.framework` | zlib / Apple System SDK | Yes |
| Dynamic Charts & Camera | Native SVG2 (`pathLength`) + Web Animations API (`chart_engine.js`, `camera_engine.js`) | Proprietary / MIT | Yes |
| UI Motion | Native CSS GPU Compositor + WAAPI | MIT | Yes |

> **Checklist rule before adding any dependency or ONNX checkpoint:** verify license text, confirm absence of non-commercial clauses, pin exact version + SHA-256 hash, and record copyright notice in this file.
