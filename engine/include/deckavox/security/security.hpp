#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace deckavox::security {

// Generates a 256-bit (64 hex char) cryptographic random session token using OS CSPRNG.
[[nodiscard]] std::string generate_session_token_hex();

// Constant-time string comparison to prevent timing side-channel leaks on IPC auth tokens.
[[nodiscard]] bool verify_token_constant_time(std::string_view expected,
                                              std::string_view provided) noexcept;

// Enforces strict loopback-only IPC binding (127.0.0.1 or ::1). Rejects 0.0.0.0 / external IPs.
[[nodiscard]] bool validate_loopback_bind(std::string_view host) noexcept;

// Validates WebSocket Origin header against explicit local allowlist.
[[nodiscard]] bool validate_origin(std::string_view origin_header,
                                   std::span<const std::string_view> allowed_origins) noexcept;

// Resolves a relative asset path inside a deck directory while preventing directory traversal
// (../) and symlink escapes outside deck_root. Returns std::nullopt on violation.
[[nodiscard]] std::optional<std::filesystem::path>
resolve_confined_path(const std::filesystem::path& deck_root,
                      const std::filesystem::path& relative_asset);

// Pure C++20 RFC 6234 SHA-256 hex digest for verifying downloaded ONNX model integrity.
[[nodiscard]] std::string sha256_hex(std::span<const std::uint8_t> data);
[[nodiscard]] std::string sha256_hex(std::string_view text);

} // namespace deckavox::security
