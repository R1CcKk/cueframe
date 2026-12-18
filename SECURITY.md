# Security Policy & Architectural Invariants

Cueframe accesses live microphone audio and local technical presentations (source code, architecture diagrams, benchmarks). The following invariants are enforced in code from Day 1:

## 1. Local-First Audio Privacy
- **RAM-only by default:** Raw microphone audio lives exclusively in a fixed-size lock-free ring buffer (`SpscRingBuffer`) and is continuously overwritten. No audio touches disk unless the user explicitly activates Rehearsal Recording or Studio Export.
- **Zero mandatory cloud calls:** Live inference, matching, and state transitions execute 100% locally.

## 2. Hardened Local IPC (`127.0.0.1`)
- **Loopback-only binding:** The local engine refuses to bind to `0.0.0.0` or external network interfaces (`security::validate_loopback_bind`).
- **Per-session 256-bit CSPRNG token:** Generated at startup via OS CSPRNG (`/dev/urandom` / `SecRandomCopyBytes`) and verified in constant time (`security::verify_token_constant_time`) to prevent Cross-Site WebSocket Hijacking and timing side-channels.
- **Strict `Origin` check:** Connections from unexpected browser origins are rejected before upgrading.

## 3. Untrusted `.deck` File Handling
- **Path traversal confinement:** Every relative asset path (`.csv`, `.pdf`, `.svg`, images) referenced inside a deck is canonicalized via `std::filesystem::weakly_canonical` and verified to remain strictly inside the deck root directory (`security::resolve_confined_path`).
- **Zero arbitrary code execution:** Code blocks inside slides are parsed AST-only / rendered as static tokens; embedded SVGs and HTML are sanitized under a strict Content Security Policy (`script-src 'self'; object-src 'none'`).

## 4. AI Model Supply-Chain Integrity
- Downloaded `.onnx` models are verified against pinned **SHA-256** digests (`security::sha256_hex`) prior to loading into ONNX Runtime. Executable pickle formats (`.pkl`, `.pt`) are never loaded.

## 5. C++20 Memory & Concurrency Safety
- Compiled with `-Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow`.
- Continuous verification under **AddressSanitizer (`ASan`)**, **UndefinedBehaviorSanitizer (`UBSan`)**, and **ThreadSanitizer (`TSan`)**.
- Zero heap allocations, locks, or blocking syscalls inside real-time audio callbacks.
