#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::common {

struct ZipEntry {
  std::string name;
  std::vector<std::uint8_t> data;
};

struct ZipReadOptions {
  std::size_t max_entries{256U};
  std::size_t max_entry_bytes{64U * 1024U * 1024U};
  std::size_t max_total_bytes{128U * 1024U * 1024U};
  bool verify_crc32{true};
  bool fail_on_unsafe_name{true};
  bool fail_on_bad_entry{true};
  bool stop_after_first_match{false};
  std::function<bool(std::string_view)> filter;
};

// Zero-subprocess PKZIP reader supporting STORE (0) and DEFLATE (8) via system zlib,
// with path-traversal guards, anti-zip-bomb caps, and optional CRC-32 verification.
[[nodiscard]] bool read_zip_entries(std::span<const std::uint8_t> zip_bytes,
                                    const ZipReadOptions& options,
                                    std::vector<ZipEntry>& out_entries, std::string& err_out);

} // namespace deckavox::common
