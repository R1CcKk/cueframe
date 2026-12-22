#include "cueframe/common/zip_reader.hpp"

#include <zlib.h>

namespace cueframe::common {

namespace {

std::uint16_t read_le16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

bool is_safe_entry_name(std::string_view name) noexcept {
  return !name.empty() && name.front() != '/' && name.front() != '\\' &&
         name.find("..") == std::string_view::npos && name.find('\\') == std::string_view::npos;
}

bool inflate_raw_entry(const std::uint8_t* src, std::size_t src_len, std::size_t expected_len,
                       bool require_exact_len, std::vector<std::uint8_t>& dst) {
  z_stream zs{};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    return false;
  }
  dst.assign(expected_len, 0U);
  zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
  zs.avail_in = static_cast<uInt>(src_len);
  zs.next_out = reinterpret_cast<Bytef*>(dst.data());
  zs.avail_out = static_cast<uInt>(dst.size());

  const int rc = inflate(&zs, Z_FINISH);
  const std::size_t produced = static_cast<std::size_t>(zs.total_out);
  inflateEnd(&zs);
  if (require_exact_len) {
    return rc == Z_STREAM_END && produced == expected_len;
  }
  if (rc != Z_STREAM_END && rc != Z_OK) {
    return false;
  }
  dst.resize(produced);
  return true;
}

} // namespace

bool read_zip_entries(std::span<const std::uint8_t> zip_bytes, const ZipReadOptions& options,
                      std::vector<ZipEntry>& out_entries, std::string& err_out) {
  out_entries.clear();
  if (zip_bytes.size() < 22U) {
    err_out = "Archive is too small to be a valid ZIP file";
    return false;
  }

  // Locate End of Central Directory (EOCD) signature 0x06054b50 from the tail.
  std::size_t eocd_pos = std::string::npos;
  const std::size_t min_pos = (zip_bytes.size() > 65557U) ? (zip_bytes.size() - 65557U) : 0U;
  for (std::size_t p = zip_bytes.size() - 22U;; --p) {
    if (read_le32(zip_bytes.data() + p) == 0x06054B50U) {
      eocd_pos = p;
      break;
    }
    if (p == min_pos) {
      break;
    }
  }
  if (eocd_pos == std::string::npos) {
    err_out = "Invalid ZIP archive (missing EOCD header)";
    return false;
  }

  const std::uint16_t entry_count = read_le16(zip_bytes.data() + eocd_pos + 10U);
  const std::uint32_t cd_size = read_le32(zip_bytes.data() + eocd_pos + 12U);
  const std::uint32_t cd_offset = read_le32(zip_bytes.data() + eocd_pos + 16U);

  if (entry_count > options.max_entries ||
      static_cast<std::size_t>(cd_offset) + static_cast<std::size_t>(cd_size) > zip_bytes.size()) {
    err_out = "ZIP archive exceeds safety limits or has invalid central directory bounds";
    return false;
  }

  std::size_t cursor = cd_offset;
  std::size_t total_uncompressed = 0U;
  for (std::uint16_t i = 0U; i < entry_count; ++i) {
    if (cursor + 46U > zip_bytes.size() || read_le32(zip_bytes.data() + cursor) != 0x02014B50U) {
      if (options.fail_on_bad_entry) {
        err_out = "Corrupt ZIP central directory entry";
        return false;
      }
      break;
    }

    const std::uint16_t method = read_le16(zip_bytes.data() + cursor + 10U);
    const std::uint32_t expected_crc = read_le32(zip_bytes.data() + cursor + 16U);
    const std::uint32_t comp_size = read_le32(zip_bytes.data() + cursor + 20U);
    const std::uint32_t uncomp_size = read_le32(zip_bytes.data() + cursor + 24U);
    const std::uint16_t name_len = read_le16(zip_bytes.data() + cursor + 28U);
    const std::uint16_t extra_len = read_le16(zip_bytes.data() + cursor + 30U);
    const std::uint16_t comment_len = read_le16(zip_bytes.data() + cursor + 32U);
    const std::uint32_t local_off = read_le32(zip_bytes.data() + cursor + 42U);

    if (cursor + 46U + name_len + extra_len + comment_len > zip_bytes.size()) {
      if (options.fail_on_bad_entry) {
        err_out = "Truncated ZIP entry metadata";
        return false;
      }
      break;
    }
    const std::string name(reinterpret_cast<const char*>(zip_bytes.data() + cursor + 46U),
                           name_len);
    cursor += static_cast<std::size_t>(46U + name_len + extra_len + comment_len);

    if (name.empty() || name.back() == '/') {
      continue;
    }
    if (!is_safe_entry_name(name)) {
      if (options.fail_on_unsafe_name) {
        err_out = "Unsafe path inside archive: " + name;
        return false;
      }
      continue;
    }
    if (options.filter && !options.filter(name)) {
      continue;
    }
    if (uncomp_size > options.max_entry_bytes ||
        (total_uncompressed + uncomp_size) > options.max_total_bytes) {
      if (options.fail_on_bad_entry) {
        err_out = "Archive exceeds safety size cap";
        return false;
      }
      continue;
    }
    if (static_cast<std::size_t>(local_off) + 30U > zip_bytes.size() ||
        read_le32(zip_bytes.data() + local_off) != 0x04034B50U) {
      if (options.fail_on_bad_entry) {
        err_out = "Corrupt ZIP local file header";
        return false;
      }
      continue;
    }

    const std::uint16_t l_name_len = read_le16(zip_bytes.data() + local_off + 26U);
    const std::uint16_t l_extra_len = read_le16(zip_bytes.data() + local_off + 28U);
    const std::size_t data_off =
        static_cast<std::size_t>(local_off) + 30U + l_name_len + l_extra_len;
    if (data_off + comp_size > zip_bytes.size()) {
      if (options.fail_on_bad_entry) {
        err_out = "Truncated ZIP entry payload";
        return false;
      }
      continue;
    }

    std::vector<std::uint8_t> plain;
    if (method == 0U) {
      if (options.fail_on_bad_entry && comp_size != uncomp_size) {
        err_out = "Invalid STORE size in archive";
        return false;
      }
      plain.assign(zip_bytes.data() + data_off, zip_bytes.data() + data_off + comp_size);
    } else if (method == 8U) {
      if (!inflate_raw_entry(zip_bytes.data() + data_off, comp_size, uncomp_size,
                             options.fail_on_bad_entry, plain)) {
        if (options.fail_on_bad_entry) {
          err_out = "Failed to decompress entry: " + name;
          return false;
        }
        continue;
      }
    } else {
      if (options.fail_on_bad_entry) {
        err_out = "Unsupported compression method in archive";
        return false;
      }
      continue;
    }

    if (options.verify_crc32) {
      const uLong actual_crc = crc32(0UL, plain.empty() ? Z_NULL : plain.data(),
                                     static_cast<uInt>(plain.size()));
      if (static_cast<std::uint32_t>(actual_crc) != expected_crc) {
        err_out = "CRC mismatch in archive entry: " + name;
        return false;
      }
    }

    total_uncompressed += plain.size();
    out_entries.push_back(ZipEntry{.name = name, .data = std::move(plain)});
    if (options.stop_after_first_match) {
      return true;
    }
  }
  return true;
}

} // namespace cueframe::common
