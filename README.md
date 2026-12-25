<div align="center">
  <img src="assets/cueframe-icon.png" alt="Cueframe App Icon" width="96" height="96" />
  <h1>Cueframe</h1>
  <p><strong>Local-first, 100% offline voice-directed presentation engine for technical talks, research papers, and engineering demos.</strong></p>

  <p>
    <a href="https://github.com/R1CcKk/cueframe/actions/workflows/ci.yml"><img src="https://github.com/R1CcKk/cueframe/actions/workflows/ci.yml/badge.svg" alt="CI (macOS Apple Silicon)" /></a>
    <a href="https://github.com/R1CcKk/cueframe/releases"><img src="https://img.shields.io/github/v/release/R1CcKk/cueframe?include_prereleases&label=release&color=3b82f6" alt="Latest Release" /></a>
    <img src="https://img.shields.io/badge/macOS-13%2B%20Apple%20Silicon-18181b?logo=apple&logoColor=white" alt="macOS 13+ Apple Silicon" />
    <img src="https://img.shields.io/badge/C%2B%2B20-Whisper%20Metal%20GPU-1e293b" alt="C++20 Whisper Metal GPU" />
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-059669" alt="Apache-2.0 License" /></a>
  </p>

  <p>
    <a href="https://github.com/R1CcKk/cueframe/releases"><strong>Download Cueframe (macOS Apple Silicon)</strong></a>
    &nbsp;·&nbsp;
    <a href="#what-cueframe-does">Features</a>
    &nbsp;·&nbsp;
    <a href="#build-from-source-macos-apple-silicon">Build from Source</a>
    &nbsp;·&nbsp;
    <a href="SECURITY.md">Security</a>
  </p>
</div>

---

Cueframe adapts your existing PowerPoint (`.pptx`) and PDF decks non-destructively so your voice directs 4K spotlight zooms, chart builds, diagram callouts, code spotlights, and optional hands-free slide navigation — **100% offline on Apple Silicon** with zero cloud APIs, zero telemetry, and zero accounts.

> **Measured Local Latency (Apple Silicon, `whisper.cpp` Metal GPU `ggml-base.bin`):**
> - **End-of-phrase -> first visible Stage frame (60 Hz):** **`~560 ms` median (`p50`)**, **`~700 ms` `p95`** (dominated by Whisper's local streaming/pause window; mid-sentence cues can fire earlier while speaking).
> - **Semantic cue matching + FSM + local IPC:** **`~0.5 ms` (`475 µs` `p50`)**.
> - Reproducible locally via `cueframe_cli --bench-e2e <deck> <wav...>`.

## Download (macOS Apple Silicon)

Download the latest universal Apple Silicon disk image (`M1–M5+`, `macOS 13.0+`) from **[GitHub Releases](https://github.com/R1CcKk/cueframe/releases)**:

1. Open `Cueframe-arm64.dmg` and drag **Cueframe.app** into **Applications**.
2. Because this open-source build is currently unsigned/unnotarized by Apple, macOS Gatekeeper may show an unverified developer warning on first launch. To open it:
   - Either go to **System Settings -> Privacy & Security** and click **Open Anyway**,
   - Or run once in Terminal:
     ```bash
     xattr -cr /Applications/Cueframe.app
     ```
3. Grant microphone access when prompted. No Homebrew packages or external models are required — `whisper.cpp` (Metal GPU) and `ggml-base.bin` are bundled inside the app.

## What Cueframe Does

- **Non-destructive slide adaptation & deck updates**: Import `.pptx` or `.pdf` decks and layer voice-triggered focus effects on top. For `.pptx`, Cueframe renders high-fidelity PDFs via **Apple Keynote -> Microsoft PowerPoint -> LibreOffice** (displaying the converter used in Studio) and explicitly warns if it falls back to `native-cpp` structured reconstruction. Importing never overwrites an existing `.cfm`, and **Update Deck (Keep Cues)** applies revised slides while preserving matched cues with a pre-confirm review screen.
- **In-place animated PowerPoint charts**: Automatically extracts embedded OOXML charts (including **multiple charts on the same slide**) with PowerPoint colors and geometry. **Supported animated types:** 2D vertical column/bar and 2D line charts. Unsupported chart types (pie, doughnut, scatter, radar, 3D, horizontal bar, area, combo) are left static cleanly.
- **Technical presentation filters**: Spotlight zoom, multi-focus comparison, reveal curtains, animated flow connectors, node pulses, equation/table highlights, and slide pixel eyedropper — all hidden cleanly in Presenter/Stage mode.
- **Resilient live control**: Studio, Presenter, keyboard (`1–9`, `0`, `G+N+Enter`, `←/→`, `B` blackout), and clicker controls stay fully usable even if the microphone or speech engine fails to start. Auto-reconnect and native engine recovery restore `Stage` onto the current slide if the local engine is interrupted. Voice auto-advance starts **OFF by default** in beta and can be toggled on whenever desired.
- **60s Live Voice Check & speech language control**: Run a guided 60-second live microphone check showing matched, missed, and ambiguous cues before going on stage, and inspect/switch the active speech engine language (`Auto`, `English`, `Italiano` on Whisper Metal and on-device Apple Speech).
- **Dual-Monitor Presenter & Stage**: Dedicated Presenter view with live telemetry, Talk Timer, active cue status, and **Next Slide Preview**, synchronized over a local WebSocket to a clean Stage output on an external display.
- **Portable `.cfm` archives**: Projects are saved in `~/Documents/Cueframe/` as self-contained ZIP-based `.cfm` files bundling slide metadata, cues, PDFs, and CSVs.
- **Live microphone & noise calibration**: Switch CoreAudio input devices live and run a 2-second room noise floor calibration to tune the VAD gate to any lecture hall or conference room.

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
First download the MIT-licensed Whisper checkpoint (`models/ggml-base.bin`) via `./scripts/setup_whisper_m2.sh`, commit your changes, and run:
```bash
bash scripts/package_macos_app.sh
```
This compiles `simdjson` and `whisper.cpp` + `ggml` statically with zero Homebrew runtime dependencies, verifies linkage with `otool -L`, verifies byte-for-byte UI revision parity against the current git commit, embeds commit metadata, and outputs `dist/Cueframe.app`, `dist/Cueframe-arm64-<commit>.dmg`, `dist/Cueframe-arm64.dmg`, and `dist/BUILD_MANIFEST.txt`.

To sign with an Apple Developer ID certificate and notarize the DMG:
```bash
CUEFRAME_CODESIGN_IDENTITY="Developer ID Application: Your Name (TEAMID)" \
CUEFRAME_NOTARY_PROFILE="cueframe-notary" \
bash scripts/package_macos_app.sh
```

### 3. CLI / Developer Mode
```bash
cmake --preset release-m2
cmake --build --preset release-m2
./build/release-m2/cueframe_cli --preflight examples/gpu_bottleneck.deck.json
./build/release-m2/cueframe_cli --live examples/cueframe_showcase_demo.deck.json --asr whisper --lang en
```

## Security & Licensing

- **Privacy & Security**: All audio stays in RAM and all inference runs locally on-device. See [SECURITY.md](SECURITY.md).
- **Third-Party Notices**: All bundled dependencies use permissive commercial-safe licenses (`MIT`, `Apache-2.0`, `zlib`). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- **License**: Licensed under the **Apache License 2.0** — see [LICENSE](LICENSE).
