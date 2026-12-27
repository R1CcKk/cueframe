#include "deckavox/security/security.hpp"

#include <array>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace deckavox::security {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
    0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
    0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
    0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
    0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
    0xc67178f2U};

constexpr std::uint32_t rotr(std::uint32_t x, std::uint32_t n) noexcept {
  return (x >> n) | (x << (32U - n));
}

std::string bytes_to_hex(std::span<const std::uint8_t> bytes) {
  std::string out;
  out.reserve(bytes.size() * 2U);
  for (const std::uint8_t b : bytes) {
    out.push_back(kHexDigits[(b >> 4U) & 0x0FU]);
    out.push_back(kHexDigits[b & 0x0FU]);
  }
  return out;
}

} // namespace

std::string generate_session_token_hex() {
  std::array<std::uint8_t, 32> random_bytes{};
  std::ifstream urandom("/dev/urandom", std::ios::in | std::ios::binary);
  if (!urandom.is_open()) {
    throw std::runtime_error("Failed to open /dev/urandom for CSPRNG session token");
  }
  urandom.read(reinterpret_cast<char*>(random_bytes.data()),
               static_cast<std::streamsize>(random_bytes.size()));
  if (urandom.gcount() != static_cast<std::streamsize>(random_bytes.size())) {
    throw std::runtime_error("Insufficient entropy read from /dev/urandom");
  }
  return bytes_to_hex(random_bytes);
}

bool verify_token_constant_time(std::string_view expected, std::string_view provided) noexcept {
  if (expected.empty() || expected.size() != provided.size()) {
    return false;
  }
  unsigned char diff = 0U;
  for (std::size_t i = 0U; i < expected.size(); ++i) {
    diff |= static_cast<unsigned char>(expected[i]) ^ static_cast<unsigned char>(provided[i]);
  }
  return diff == 0U;
}

bool validate_loopback_bind(std::string_view host) noexcept {
  return host == "127.0.0.1" || host == "::1" || host == "localhost";
}

bool validate_origin(std::string_view origin_header,
                     std::span<const std::string_view> allowed_origins) noexcept {
  if (origin_header.empty()) {
    return false;
  }
  for (const std::string_view allowed : allowed_origins) {
    if (origin_header == allowed) {
      return true;
    }
  }
  return false;
}

std::optional<std::filesystem::path>
resolve_confined_path(const std::filesystem::path& deck_root,
                      const std::filesystem::path& relative_asset) {
  if (relative_asset.empty() || relative_asset.is_absolute()) {
    return std::nullopt;
  }

  std::error_code ec;
  const std::filesystem::path canonical_root = std::filesystem::weakly_canonical(deck_root, ec);
  if (ec || canonical_root.empty()) {
    return std::nullopt;
  }

  const std::filesystem::path candidate =
      std::filesystem::weakly_canonical(canonical_root / relative_asset, ec);
  if (ec || candidate.empty()) {
    return std::nullopt;
  }

  auto root_it = canonical_root.begin();
  auto cand_it = candidate.begin();
  for (; root_it != canonical_root.end(); ++root_it, ++cand_it) {
    if (cand_it == candidate.end() || *root_it != *cand_it) {
      return std::nullopt;
    }
  }

  return candidate;
}

std::string sha256_hex(std::span<const std::uint8_t> data) {
  std::array<std::uint32_t, 8> h = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                                    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

  const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
  std::vector<std::uint8_t> padded(data.begin(), data.end());
  padded.push_back(0x80U);
  while ((padded.size() % 64U) != 56U) {
    padded.push_back(0x00U);
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    padded.push_back(static_cast<std::uint8_t>((bit_len >> static_cast<unsigned>(shift)) & 0xFFULL));
  }

  std::array<std::uint32_t, 64> w{};
  for (std::size_t chunk = 0U; chunk < padded.size(); chunk += 64U) {
    for (std::size_t i = 0U; i < 16U; ++i) {
      const std::size_t base = chunk + i * 4U;
      w[i] = (static_cast<std::uint32_t>(padded[base]) << 24U) |
             (static_cast<std::uint32_t>(padded[base + 1U]) << 16U) |
             (static_cast<std::uint32_t>(padded[base + 2U]) << 8U) |
             static_cast<std::uint32_t>(padded[base + 3U]);
    }
    for (std::size_t i = 16U; i < 64U; ++i) {
      const std::uint32_t s0 = rotr(w[i - 15U], 7U) ^ rotr(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
      const std::uint32_t s1 = rotr(w[i - 2U], 17U) ^ rotr(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
      w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }

    std::uint32_t a = h[0];
    std::uint32_t b = h[1];
    std::uint32_t c = h[2];
    std::uint32_t d = h[3];
    std::uint32_t e = h[4];
    std::uint32_t f = h[5];
    std::uint32_t g = h[6];
    std::uint32_t hh = h[7];

    for (std::size_t i = 0U; i < 64U; ++i) {
      const std::uint32_t s1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
      const std::uint32_t ch = (e & f) ^ ((~e) & g);
      const std::uint32_t temp1 = hh + s1 + ch + kSha256K[i] + w[i];
      const std::uint32_t s0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;

      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  std::array<std::uint8_t, 32> digest{};
  for (std::size_t i = 0U; i < 8U; ++i) {
    digest[i * 4U] = static_cast<std::uint8_t>((h[i] >> 24U) & 0xFFU);
    digest[i * 4U + 1U] = static_cast<std::uint8_t>((h[i] >> 16U) & 0xFFU);
    digest[i * 4U + 2U] = static_cast<std::uint8_t>((h[i] >> 8U) & 0xFFU);
    digest[i * 4U + 3U] = static_cast<std::uint8_t>(h[i] & 0xFFU);
  }
  return bytes_to_hex(digest);
}

std::string sha256_hex(std::string_view text) {
  const auto* ptr = reinterpret_cast<const std::uint8_t*>(text.data());
  return sha256_hex(std::span<const std::uint8_t>(ptr, text.size()));
}

} // namespace deckavox::security
