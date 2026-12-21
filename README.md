# Cueframe

Local-first, ultra-low-latency (`< 150 ms`) voice-directed presentation and technical demo engine for engineering talks (code, dynamic charts, architecture diagrams, PDF slides).

## Quick Start (macOS Apple Silicon)

### 1. Build & Run Tests with AddressSanitizer + UndefinedBehaviorSanitizer
```bash
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan --output-on-failure
```

### 2. Run Concurrency Verification with ThreadSanitizer
```bash
cmake --preset debug-tsan
cmake --build --preset debug-tsan
ctest --preset debug-tsan --output-on-failure
```

### 3. Build Optimized Apple M2 Release & Run CLI
```bash
cmake --preset release-m2
cmake --build --preset release-m2
./build/release-m2/cueframe_cli --preflight examples/gpu_bottleneck.deck.json
./build/release-m2/cueframe_cli --simulate examples/canva_architecture_pdf.deck.json
./build/release-m2/cueframe_cli --interactive examples/gpu_bottleneck.deck.json
./build/release-m2/cueframe_cli --live examples/hpc_strong_scaling.deck.json --asr whisper --lang en
./build/release-m2/cueframe_cli --live examples/hpc_strong_scaling.deck.json --asr apple --lang en-US
```

*(Optional first-time Whisper Metal GPU setup on Apple Silicon: run `./scripts/setup_whisper_m2.sh` to install `whisper.cpp` and download the MIT-licensed multilingual `models/ggml-base.bin` checkpoint, then rebuild.)*

### 4. Live Voice + Browser Stage & Presenter Surfaces
Running `--live` (or `--interactive`) starts the authenticated `127.0.0.1` HTTP + WebSocket bridge and prints an `OPEN UI http://127.0.0.1:9070/?token=...` link. Open that URL in one or two browser windows (`PRESENTER` on laptop, `STAGE` on external display) to watch code blocks, CSV charts, and PDF hotspots react live to your voice. You can also open `ui/preview.html` directly offline to inspect the standalone design system preview.
