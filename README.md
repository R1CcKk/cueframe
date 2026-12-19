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
./build/release-m2/cueframe_cli --live examples/gpu_bottleneck.deck.json --lang en-US
```

### 4. Inspect Minimal UI & Design System Preview
Open `ui/preview.html` directly in a browser to inspect the 3 minimal surfaces (`EDIT`, `PRESENTER`, `STAGE`), color tokens, typography, and interactive focus transitions.
