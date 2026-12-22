# Cueframe

**Local-first, sub-150 ms voice-directed presentation engine for technical talks, research papers, and engineering demos.**

Cueframe adapts your existing PowerPoint (`.pptx`) and PDF decks non-destructively so your voice directs zooms, chart builds, diagram callouts, code spotlights, and hands-free slide navigation — **100% offline on Apple Silicon** with zero cloud APIs, zero telemetry, and zero accounts.

## Download (macOS Apple Silicon)

Download the latest universal Apple Silicon disk image (`M1–M5+`, `macOS 13.0+`) from **[GitHub Releases](https://github.com/R1CcKk/cueframe/releases/latest)**:

1. Open `Cueframe-arm64.dmg` and drag **Cueframe.app** into **Applications**.
2. Because this open-source build is currently unsigned/unnotarized by Apple, macOS Gatekeeper may show an unverified developer warning on first launch. To open it:
   - Either go to **System Settings -> Privacy & Security** and click **Open Anyway**,
   - Or run once in Terminal:
     ```bash
     xattr -cr /Applications/Cueframe.app
     ```
3. Grant microphone access when prompted. No Homebrew packages or external models are required — `whisper.cpp` (Metal GPU) and `ggml-base.bin` are bundled inside the app.

## What Cueframe Does

- **Non-destructive slide adaptation**: Import `.pptx` or `.pdf` decks keeping 100% of your original layout and typography, then layer voice-triggered focus effects on top.
- **In-place animated PowerPoint charts**: Automatically extracts embedded OOXML charts from `.pptx` files with exact colors and geometry so bars build progressively, highlight peaks, draw threshold lines, or show speedup brackets directly on the slide.
- **Technical presentation filters**: Spotlight zoom, multi-focus comparison, reveal curtains, animated flow connectors, node pulses, equation/table highlights, and slide pixel eyedropper — all hidden cleanly in Presenter/Stage mode.
- **Hands-free voice slide navigation**: Digression-safe end-of-slide arming, time-crunch bypass (`next slide`), voice undo (`go back`), and Q&A jumps (`go to slide 10` / `vai a pagina 4`), plus `G + number + Enter` keyboard jump.
- **Dual-Monitor Presenter & Stage**: Dedicated Presenter view with live telemetry, active cue status, and **Next Slide Preview**, synchronized over a lightweight local WebSocket to a clean Stage output on an external display.
- **Portable `.cfm` archives**: Projects are saved in `~/Documents/Cueframe/` as self-contained ZIP-based `.cfm` files bundling slide metadata, cues, PDFs, and CSVs.
- **Live microphone & noise calibration**: Switch CoreAudio input devices live and run a 2-second room noise floor calibration to tune the VAD gate to any lecture hall or conference room.

## Systems & Performance Architecture

- **Real-time C++20 engine (`-Wall -Wextra -Wpedantic -Werror`)**: Lock-free single-producer/single-consumer (`SpscRingBuffer`) audio pipeline between CoreAudio capture and streaming ASR inference.
- **On-device GPU speech recognition**: Statically linked `whisper.cpp` + `ggml` with embedded Metal shaders (`GGML_METAL_EMBED_LIBRARY=ON`) targeting universal Apple Silicon (`-mcpu=apple-m1`), plus optional Apple `Speech.framework` backend.
- **Deterministic cue matching & FSM**: Hybrid lexical + hashed n-gram embedding matcher with strict numeric integrity (preventing false triggers like `8` vs `28`), hysteresis, anti-double-skip cooldowns, and live acoustic calibration.
- **Zero-dependency packaging**: Pure C++20 + `zlib` portable `.cfm` archive and OOXML parser, `simdjson` strict schema validation, authenticated loopback-only (`127.0.0.1`) HTTP/WebSocket bridge, and strict CSP (`script-src 'self'; style-src 'self'`).

## Build from Source (macOS Apple Silicon)

### 1. Run Unit Tests with Sanitizers (ASan+UBSan and TSan)
```bash
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan --output-on-failure

cmake --preset debug-tsan
cmake --build --preset debug-tsan
ctest --preset debug-tsan --output-on-failure
```

### 2. Build the Standalone Universal `.app` and `.dmg`
First download the MIT-licensed Whisper checkpoint (`models/ggml-base.bin`) via `./scripts/setup_whisper_m2.sh`, then run:
```bash
bash scripts/package_macos_app.sh
```
This compiles `simdjson` and `whisper.cpp` + `ggml` statically with zero Homebrew runtime dependencies, verifies linkage with `otool -L`, and outputs `dist/Cueframe.app` and `dist/Cueframe-arm64.dmg`.

### 3. CLI / Developer Mode
```bash
cmake --preset release-m2
cmake --build --preset release-m2
./build/release-m2/cueframe_cli --preflight examples/gpu_bottleneck.deck.json
./build/release-m2/cueframe_cli --live examples/hpc_strong_scaling.deck.json --asr whisper --lang en
```

## Security & Licensing

- **Privacy & Security**: All audio stays in RAM and all inference runs locally on-device. See [SECURITY.md](SECURITY.md).
- **Third-Party Notices**: All bundled dependencies use permissive commercial-safe licenses (`MIT`, `Apache-2.0`, `zlib`). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- **License**: Licensed under the **Apache License 2.0** — see [LICENSE](LICENSE).
