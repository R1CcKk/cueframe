# Cueframe

Local-first, ultra-low-latency (`< 150 ms`) voice-directed presentation and technical demo engine for engineering talks (code, dynamic charts, architecture diagrams, PDF slides).

## Repository Layout

```text
cueframe/
├── CMakeLists.txt            # C++20 build definition & strict warning/sanitizer flags
├── CMakePresets.json         # debug-asan, debug-tsan, release-m2 presets
├── SECURITY.md               # Security invariants & threat model
├── THIRD_PARTY_NOTICES.md    # Permissive-only license governance
├── schemas/                  # Single source of truth contracts
│   ├── deck.v1.schema.json
│   └── ipc.v1.schema.json
├── examples/
│   └── gpu_bottleneck.deck.json
├── engine/                   # Pure C++20 real-time engine (zero UI dependency)
│   ├── include/cueframe/
│   │   ├── audio/            # Lock-free SPSC ring buffer (cache-line aligned)
│   │   ├── asr/              # Streaming ASR interface & deterministic replay adapter
│   │   ├── nlp/              # 3-level hybrid matcher & Pre-Flight slide analyzer
│   │   ├── security/         # CSPRNG token, loopback/Origin guard, path confinement, SHA-256
│   │   └── state/            # Hysteresis (Schmitt trigger), cooldown & freeze state machine
│   ├── src/                  # Core implementations & cueframe_cli entry point
│   └── tests/                # Unit, concurrency & deterministic replay tests
└── ui/                       # Minimalist Precision Engineering UI (TypeScript strict + preview)
```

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

### 3. Build Optimized Apple M2 Release & Run CLI Demo
```bash
cmake --preset release-m2
cmake --build --preset release-m2
./build/release-m2/cueframe_cli --preflight
./build/release-m2/cueframe_cli --simulate
```

### 4. Inspect Minimal UI & Design System Preview
Open `ui/preview.html` directly in a browser to inspect the 3 minimal surfaces (`EDIT`, `PRESENTER`, `STAGE`), color tokens, typography, and interactive focus transitions.
