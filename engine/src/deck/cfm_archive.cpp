#include "cueframe/deck/cfm_archive.hpp"

#include "cueframe/security/security.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>
#include <zlib.h>

namespace cueframe::deck {

namespace {

constexpr std::size_t kMaxArchiveEntries = 256U;
constexpr std::size_t kMaxEntryBytes = 64U * 1024U * 1024U;    // 64 MB per embedded PDF/asset
constexpr std::size_t kMaxTotalBytes = 128U * 1024U * 1024U;   // 128 MB total archive cap

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

std::uint16_t read_u16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t read_u32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

bool read_file_bytes(const std::filesystem::path& p, std::vector<std::uint8_t>& out) {
  std::ifstream in(p, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return false;
  }
  in.seekg(0, std::ios::end);
  const std::streamoff sz = in.tellg();
  if (sz < 0 || static_cast<std::size_t>(sz) > kMaxTotalBytes) {
    return false;
  }
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<std::size_t>(sz));
  if (sz > 0) {
    in.read(reinterpret_cast<char*>(out.data()), sz);
  }
  return in.good() || in.eof();
}

bool is_already_compressed_ext(std::string_view rel_path) {
  const std::size_t dot = rel_path.rfind('.');
  if (dot == std::string_view::npos) {
    return false;
  }
  std::string ext(rel_path.substr(dot));
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == ".pdf" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
         ext == ".zip" || ext == ".pptx";
}

bool deflate_raw(const std::uint8_t* src, std::size_t src_len, std::vector<std::uint8_t>& dst) {
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) !=
      Z_OK) {
    return false;
  }
  dst.clear();
  dst.resize(compressBound(static_cast<uLong>(src_len)) + 64U);
  zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
  zs.avail_in = static_cast<uInt>(src_len);
  zs.next_out = reinterpret_cast<Bytef*>(dst.data());
  zs.avail_out = static_cast<uInt>(dst.size());

  const int rc = deflate(&zs, Z_FINISH);
  const std::size_t produced = static_cast<std::size_t>(zs.total_out);
  deflateEnd(&zs);
  if (rc != Z_STREAM_END) {
    return false;
  }
  dst.resize(produced);
  return true;
}

bool inflate_raw(const std::uint8_t* src, std::size_t src_len, std::size_t expected_len,
                 std::vector<std::uint8_t>& dst) {
  if (expected_len > kMaxEntryBytes) {
    return false;
  }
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
  if (rc != Z_STREAM_END || produced != expected_len) {
    return false;
  }
  return true;
}

bool is_safe_archive_entry_name(std::string_view name) {
  if (name.empty() || name.front() == '/' || name.front() == '\\' ||
      name.find("..") != std::string_view::npos || name.find('\\') != std::string_view::npos) {
    return false;
  }
  return true;
}

struct ZipParsedEntry {
  std::string name;
  std::vector<std::uint8_t> data;
};

bool parse_zip_archive(const std::vector<std::uint8_t>& zip_bytes, bool deck_json_only,
                       std::vector<ZipParsedEntry>& out_entries, std::string& err_out) {
  out_entries.clear();
  if (zip_bytes.size() < 22U) {
    err_out = "Corrupt .cfm archive (too small)";
    return false;
  }

  // Locate End of Central Directory (EOCD) signature 0x06054b50 from tail.
  std::size_t eocd_pos = std::string::npos;
  const std::size_t min_pos = (zip_bytes.size() > 65557U) ? (zip_bytes.size() - 65557U) : 0U;
  for (std::size_t p = zip_bytes.size() - 22U;; --p) {
    if (read_u32(zip_bytes.data() + p) == 0x06054B50U) {
      eocd_pos = p;
      break;
    }
    if (p == min_pos) {
      break;
    }
  }
  if (eocd_pos == std::string::npos) {
    err_out = "Corrupt .cfm archive (missing EOCD)";
    return false;
  }

  const std::uint16_t entry_count = read_u16(zip_bytes.data() + eocd_pos + 10U);
  const std::uint32_t cd_size = read_u32(zip_bytes.data() + eocd_pos + 12U);
  const std::uint32_t cd_offset = read_u32(zip_bytes.data() + eocd_pos + 16U);

  if (entry_count > kMaxArchiveEntries ||
      static_cast<std::size_t>(cd_offset) + static_cast<std::size_t>(cd_size) > zip_bytes.size()) {
    err_out = "Invalid .cfm central directory bounds";
    return false;
  }

  std::size_t cursor = cd_offset;
  std::size_t total_uncompressed = 0U;
  for (std::uint16_t i = 0U; i < entry_count; ++i) {
    if (cursor + 46U > zip_bytes.size() || read_u32(zip_bytes.data() + cursor) != 0x02014B50U) {
      err_out = "Corrupt .cfm central directory entry";
      return false;
    }
    const std::uint16_t method = read_u16(zip_bytes.data() + cursor + 10U);
    const std::uint32_t expected_crc = read_u32(zip_bytes.data() + cursor + 16U);
    const std::uint32_t comp_size = read_u32(zip_bytes.data() + cursor + 20U);
    const std::uint32_t uncomp_size = read_u32(zip_bytes.data() + cursor + 24U);
    const std::uint16_t name_len = read_u16(zip_bytes.data() + cursor + 28U);
    const std::uint16_t extra_len = read_u16(zip_bytes.data() + cursor + 30U);
    const std::uint16_t comment_len = read_u16(zip_bytes.data() + cursor + 32U);
    const std::uint32_t local_off = read_u32(zip_bytes.data() + cursor + 42U);

    if (cursor + 46U + name_len + extra_len + comment_len > zip_bytes.size()) {
      err_out = "Truncated .cfm entry metadata";
      return false;
    }
    const std::string name(reinterpret_cast<const char*>(zip_bytes.data() + cursor + 46U),
                           name_len);
    cursor += static_cast<std::size_t>(46U + name_len + extra_len + comment_len);

    if (name.empty() || name.back() == '/') {
      continue;
    }
    if (!is_safe_archive_entry_name(name)) {
      err_out = "Unsafe path inside .cfm archive: " + name;
      return false;
    }
    if (deck_json_only && name != "deck.json") {
      continue;
    }
    if (uncomp_size > kMaxEntryBytes || (total_uncompressed + uncomp_size) > kMaxTotalBytes) {
      err_out = "Archive exceeds safety size cap";
      return false;
    }
    if (static_cast<std::size_t>(local_off) + 30U > zip_bytes.size() ||
        read_u32(zip_bytes.data() + local_off) != 0x04034B50U) {
      err_out = "Corrupt .cfm local file header";
      return false;
    }
    const std::uint16_t l_name_len = read_u16(zip_bytes.data() + local_off + 26U);
    const std::uint16_t l_extra_len = read_u16(zip_bytes.data() + local_off + 28U);
    const std::size_t data_off = static_cast<std::size_t>(local_off) + 30U + l_name_len + l_extra_len;
    if (data_off + comp_size > zip_bytes.size()) {
      err_out = "Truncated .cfm entry payload";
      return false;
    }

    std::vector<std::uint8_t> plain;
    if (method == 0U) {
      if (comp_size != uncomp_size) {
        err_out = "Invalid STORE size in .cfm archive";
        return false;
      }
      plain.assign(zip_bytes.data() + data_off, zip_bytes.data() + data_off + comp_size);
    } else if (method == 8U) {
      if (!inflate_raw(zip_bytes.data() + data_off, comp_size, uncomp_size, plain)) {
        err_out = "Failed to decompress entry: " + name;
        return false;
      }
    } else {
      err_out = "Unsupported compression method in .cfm archive";
      return false;
    }

    const uLong actual_crc = crc32(0UL, plain.empty() ? Z_NULL : plain.data(),
                                   static_cast<uInt>(plain.size()));
    if (static_cast<std::uint32_t>(actual_crc) != expected_crc) {
      err_out = "CRC mismatch in .cfm entry: " + name;
      return false;
    }

    total_uncompressed += plain.size();
    out_entries.push_back(ZipParsedEntry{.name = name, .data = std::move(plain)});
    if (deck_json_only) {
      return true;
    }
  }
  return true;
}

} // namespace

bool is_cfm_zip_archive(const std::filesystem::path& file_path) {
  std::ifstream in(file_path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return false;
  }
  std::array<std::uint8_t, 4> magic{};
  in.read(reinterpret_cast<char*>(magic.data()), 4);
  return in.gcount() == 4 && magic[0] == 0x50U && magic[1] == 0x4BU && magic[2] == 0x03U &&
         magic[3] == 0x04U;
}

CfmLoadResult read_cfm_deck_json_only(const std::filesystem::path& file_path) {
  if (!std::filesystem::exists(file_path)) {
    return {.ok = false, .error = "File not found: " + file_path.string()};
  }
  if (!is_cfm_zip_archive(file_path)) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
      return {.ok = false, .error = "Cannot open deck file: " + file_path.string()};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return {
        .ok = true,
        .is_portable_archive = false,
        .raw_deck_json = ss.str(),
        .asset_root_dir = file_path.parent_path(),
    };
  }

  std::vector<std::uint8_t> zip_bytes;
  if (!read_file_bytes(file_path, zip_bytes)) {
    return {.ok = false, .error = "Cannot read .cfm archive: " + file_path.string()};
  }
  std::vector<ZipParsedEntry> entries;
  std::string err;
  if (!parse_zip_archive(zip_bytes, /*deck_json_only=*/true, entries, err) || entries.empty()) {
    return {.ok = false,
            .error = err.empty() ? "Missing deck.json inside .cfm archive" : err};
  }
  const auto& d = entries.front().data;
  return {
      .ok = true,
      .is_portable_archive = true,
      .raw_deck_json = std::string(reinterpret_cast<const char*>(d.data()), d.size()),
      .asset_root_dir = file_path.parent_path(),
  };
}

CfmLoadResult open_cfm_or_json_deck(const std::filesystem::path& file_path,
                                    const std::filesystem::path& extract_root_dir) {
  if (!std::filesystem::exists(file_path)) {
    return {.ok = false, .error = "File not found: " + file_path.string()};
  }
  if (!is_cfm_zip_archive(file_path)) {
    return read_cfm_deck_json_only(file_path);
  }

  std::vector<std::uint8_t> zip_bytes;
  if (!read_file_bytes(file_path, zip_bytes)) {
    return {.ok = false, .error = "Cannot read .cfm archive: " + file_path.string()};
  }
  std::vector<ZipParsedEntry> entries;
  std::string err;
  if (!parse_zip_archive(zip_bytes, /*deck_json_only=*/false, entries, err)) {
    return {.ok = false, .error = err};
  }

  std::error_code ec;
  std::filesystem::create_directories(extract_root_dir, ec);
  if (ec) {
    return {.ok = false, .error = "Cannot create .cfm extraction directory"};
  }

  std::string deck_json;
  for (const ZipParsedEntry& e : entries) {
    if (e.name == "deck.json") {
      deck_json.assign(reinterpret_cast<const char*>(e.data.data()), e.data.size());
      continue;
    }
    const auto confined = security::resolve_confined_path(extract_root_dir, e.name);
    if (!confined.has_value()) {
      return {.ok = false, .error = "Blocked escaping path in .cfm: " + e.name};
    }
    std::filesystem::create_directories(confined->parent_path(), ec);
    std::ofstream out(*confined, std::ios::out | std::ios::binary);
    if (!out.is_open()) {
      return {.ok = false, .error = "Failed to extract embedded asset: " + e.name};
    }
    if (!e.data.empty()) {
      out.write(reinterpret_cast<const char*>(e.data.data()),
                static_cast<std::streamsize>(e.data.size()));
    }
  }

  if (deck_json.empty()) {
    return {.ok = false, .error = "Portable .cfm archive is missing deck.json"};
  }
  return {
      .ok = true,
      .is_portable_archive = true,
      .raw_deck_json = std::move(deck_json),
      .asset_root_dir = extract_root_dir,
  };
}

std::string write_portable_cfm_archive(const std::filesystem::path& out_path,
                                       std::string_view raw_deck_json,
                                       const std::filesystem::path& asset_root_dir,
                                       const std::vector<std::string>& relative_asset_paths) {
  struct PendingFile {
    std::string name;
    std::vector<std::uint8_t> raw;
  };
  std::vector<PendingFile> files;
  files.push_back(PendingFile{
      .name = "deck.json",
      .raw = std::vector<std::uint8_t>(raw_deck_json.begin(), raw_deck_json.end()),
  });

  std::set<std::string> seen;
  seen.insert("deck.json");
  std::size_t total_raw = raw_deck_json.size();

  for (const std::string& rel : relative_asset_paths) {
    if (rel.empty() || !seen.insert(rel).second) {
      continue;
    }
    if (!is_safe_archive_entry_name(rel)) {
      return "Unsafe asset path cannot be packaged in .cfm: " + rel;
    }
    const auto confined = security::resolve_confined_path(asset_root_dir, rel);
    if (!confined.has_value() || !std::filesystem::exists(*confined)) {
      return "Referenced asset missing on disk: " + rel;
    }
    std::vector<std::uint8_t> bytes;
    if (!read_file_bytes(*confined, bytes)) {
      return "Failed reading asset for .cfm archive: " + rel;
    }
    total_raw += bytes.size();
    if (total_raw > kMaxTotalBytes) {
      return "Project assets exceed 128 MB portable .cfm archive cap";
    }
    files.push_back(PendingFile{.name = rel, .raw = std::move(bytes)});
  }

  struct CentralRec {
    std::string name;
    std::uint16_t method{0U};
    std::uint32_t crc{0U};
    std::uint32_t comp_size{0U};
    std::uint32_t uncomp_size{0U};
    std::uint32_t local_offset{0U};
  };

  std::vector<std::uint8_t> archive;
  archive.reserve(total_raw + 4096U);
  std::vector<CentralRec> records;
  records.reserve(files.size());

  for (const PendingFile& f : files) {
    const uLong crc_val =
        crc32(0UL, f.raw.empty() ? Z_NULL : f.raw.data(), static_cast<uInt>(f.raw.size()));
    std::vector<std::uint8_t> payload;
    std::uint16_t method = 0U;
    if (!is_already_compressed_ext(f.name) && f.raw.size() >= 64U &&
        deflate_raw(f.raw.data(), f.raw.size(), payload) && payload.size() < f.raw.size()) {
      method = 8U;
    } else {
      payload = f.raw;
      method = 0U;
    }

    CentralRec rec;
    rec.name = f.name;
    rec.method = method;
    rec.crc = static_cast<std::uint32_t>(crc_val);
    rec.comp_size = static_cast<std::uint32_t>(payload.size());
    rec.uncomp_size = static_cast<std::uint32_t>(f.raw.size());
    rec.local_offset = static_cast<std::uint32_t>(archive.size());

    // Local file header (30 bytes + filename + payload)
    append_u32(archive, 0x04034B50U);
    append_u16(archive, 20U);
    append_u16(archive, 0U);
    append_u16(archive, rec.method);
    append_u16(archive, 0U);
    append_u16(archive, 0U);
    append_u32(archive, rec.crc);
    append_u32(archive, rec.comp_size);
    append_u32(archive, rec.uncomp_size);
    append_u16(archive, static_cast<std::uint16_t>(rec.name.size()));
    append_u16(archive, 0U);
    archive.insert(archive.end(), rec.name.begin(), rec.name.end());
    archive.insert(archive.end(), payload.begin(), payload.end());
    records.push_back(std::move(rec));
  }

  const std::uint32_t cd_offset = static_cast<std::uint32_t>(archive.size());
  for (const CentralRec& rec : records) {
    append_u32(archive, 0x02014B50U);
    append_u16(archive, 20U);
    append_u16(archive, 20U);
    append_u16(archive, 0U);
    append_u16(archive, rec.method);
    append_u16(archive, 0U);
    append_u16(archive, 0U);
    append_u32(archive, rec.crc);
    append_u32(archive, rec.comp_size);
    append_u32(archive, rec.uncomp_size);
    append_u16(archive, static_cast<std::uint16_t>(rec.name.size()));
    append_u16(archive, 0U);
    append_u16(archive, 0U);
    append_u16(archive, 0U);
    append_u16(archive, 0U);
    append_u32(archive, 0U);
    append_u32(archive, rec.local_offset);
    archive.insert(archive.end(), rec.name.begin(), rec.name.end());
  }
  const std::uint32_t cd_size = static_cast<std::uint32_t>(archive.size()) - cd_offset;

  // End of Central Directory (22 bytes)
  append_u32(archive, 0x06054B50U);
  append_u16(archive, 0U);
  append_u16(archive, 0U);
  append_u16(archive, static_cast<std::uint16_t>(records.size()));
  append_u16(archive, static_cast<std::uint16_t>(records.size()));
  append_u32(archive, cd_size);
  append_u32(archive, cd_offset);
  append_u16(archive, 0U);

  const std::filesystem::path tmp_path = out_path.string() + ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::out | std::ios::binary);
    if (!out.is_open()) {
      return "Cannot open temporary .cfm archive for writing";
    }
    out.write(reinterpret_cast<const char*>(archive.data()),
              static_cast<std::streamsize>(archive.size()));
    if (!out.good()) {
      return "Failed writing portable .cfm archive bytes";
    }
  }
  std::error_code ec;
  std::filesystem::rename(tmp_path, out_path, ec);
  if (ec) {
    return "Atomic rename failed for .cfm archive";
  }
  return {};
}

} // namespace cueframe::deck
