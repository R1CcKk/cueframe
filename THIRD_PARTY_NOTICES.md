# Third-Party License Policy & Notices

To preserve full commercial distribution and acquisition due-diligence readiness, **Cueframe strictly prohibits GPL, AGPL, LGPL (statically linked), and Non-Commercial (`CC-BY-NC`) dependencies or model checkpoints** inside distributable binaries.

## Approved Permissive Dependency Matrix

| Component | Planned / Active Library | License | Commercial & Proprietary Safe |
| :--- | :--- | :--- | :--- |
| Audio Capture & Resampling | `miniaudio` | MIT-0 / Public Domain | Yes |
| Lock-Free Ring Buffer | Native `cueframe::audio::SpscRingBuffer` | Proprietary / MIT | Yes |
| Streaming ASR & VAD | `sherpa-onnx` + `Silero VAD` | Apache-2.0 / MIT | Yes |
| On-Device Embeddings & Reranker | `ONNX Runtime` | MIT | Yes |
| AST Code Parsing | `tree-sitter` | MIT | Yes |
| JSON Serialization | `nlohmann/json` / `simdjson` | MIT / Apache-2.0 | Yes |
| Syntax Highlighting | `Shiki` + `shiki-magic-move` | MIT | Yes |
| Dynamic Charts | `Apache ECharts` | Apache-2.0 | Yes |
| UI Motion | `Motion` / Native CSS GPU Compositor | MIT | Yes |

> **Checklist rule before adding any dependency or ONNX checkpoint:** verify license text, confirm absence of non-commercial clauses, pin exact version + SHA-256 hash, and record copyright notice in this file.
