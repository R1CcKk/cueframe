#include "deckavox/deck/dvox_archive.hpp"

#include "deckavox/common/zip_reader.hpp"
#include "deckavox/security/security.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>
#include <zlib.h>

namespace deckavox::deck {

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

bool is_safe_archive_entry_name(std::string_view name) {
  return !name.empty() && name.front() != '/' && name.front() != '\\' &&
         name.find("..") == std::string_view::npos && name.find('\\') == std::string_view::npos;
}

common::ZipReadOptions make_dvox_read_options(bool deck_json_only) {
  common::ZipReadOptions opts;
  opts.max_entries = kMaxArchiveEntries;
  opts.max_entry_bytes = kMaxEntryBytes;
  opts.max_total_bytes = kMaxTotalBytes;
  opts.verify_crc32 = true;
  opts.fail_on_unsafe_name = true;
  opts.fail_on_bad_entry = true;
  opts.stop_after_first_match = deck_json_only;
  if (deck_json_only) {
    opts.filter = [](std::string_view n) { return n == "deck.json"; };
  }
  return opts;
}

} // namespace

bool is_dvox_zip_archive(const std::filesystem::path& file_path) {
  std::ifstream in(file_path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return false;
  }
  std::array<std::uint8_t, 4> magic{};
  in.read(reinterpret_cast<char*>(magic.data()), 4);
  return in.gcount() == 4 && magic[0] == 0x50U && magic[1] == 0x4BU && magic[2] == 0x03U &&
         magic[3] == 0x04U;
}

DvoxLoadResult read_dvox_deck_json_only(const std::filesystem::path& file_path) {
  if (!std::filesystem::exists(file_path)) {
    return {.ok = false, .error = "File not found: " + file_path.string()};
  }
  if (!is_dvox_zip_archive(file_path)) {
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
    return {.ok = false, .error = "Cannot read .dvox archive: " + file_path.string()};
  }
  std::vector<common::ZipEntry> entries;
  std::string err;
  if (!common::read_zip_entries(zip_bytes, make_dvox_read_options(/*deck_json_only=*/true), entries,
                                err) ||
      entries.empty()) {
    return {.ok = false,
            .error = err.empty() ? "Missing deck.json inside .dvox archive" : err};
  }
  const auto& d = entries.front().data;
  return {
      .ok = true,
      .is_portable_archive = true,
      .raw_deck_json = std::string(reinterpret_cast<const char*>(d.data()), d.size()),
      .asset_root_dir = file_path.parent_path(),
  };
}

DvoxLoadResult open_dvox_or_json_deck(const std::filesystem::path& file_path,
                                    const std::filesystem::path& extract_root_dir) {
  if (!std::filesystem::exists(file_path)) {
    return {.ok = false, .error = "File not found: " + file_path.string()};
  }
  if (!is_dvox_zip_archive(file_path)) {
    return read_dvox_deck_json_only(file_path);
  }

  std::vector<std::uint8_t> zip_bytes;
  if (!read_file_bytes(file_path, zip_bytes)) {
    return {.ok = false, .error = "Cannot read .dvox archive: " + file_path.string()};
  }
  std::vector<common::ZipEntry> entries;
  std::string err;
  if (!common::read_zip_entries(zip_bytes, make_dvox_read_options(/*deck_json_only=*/false), entries,
                                err)) {
    return {.ok = false, .error = err};
  }

  std::error_code ec;
  std::filesystem::create_directories(extract_root_dir, ec);
  if (ec) {
    return {.ok = false, .error = "Cannot create .dvox extraction directory"};
  }

  std::string deck_json;
  for (const common::ZipEntry& e : entries) {
    if (e.name == "deck.json") {
      deck_json.assign(reinterpret_cast<const char*>(e.data.data()), e.data.size());
      continue;
    }
    const auto confined = security::resolve_confined_path(extract_root_dir, e.name);
    if (!confined.has_value()) {
      return {.ok = false, .error = "Blocked escaping path in .dvox: " + e.name};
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
    return {.ok = false, .error = "Portable .dvox archive is missing deck.json"};
  }
  return {
      .ok = true,
      .is_portable_archive = true,
      .raw_deck_json = std::move(deck_json),
      .asset_root_dir = extract_root_dir,
  };
}

std::string write_portable_dvox_archive(const std::filesystem::path& out_path,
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
      return "Unsafe asset path cannot be packaged in .dvox: " + rel;
    }
    const auto confined = security::resolve_confined_path(asset_root_dir, rel);
    if (!confined.has_value() || !std::filesystem::exists(*confined)) {
      return "Referenced asset missing on disk: " + rel;
    }
    std::vector<std::uint8_t> bytes;
    if (!read_file_bytes(*confined, bytes)) {
      return "Failed reading asset for .dvox archive: " + rel;
    }
    total_raw += bytes.size();
    if (total_raw > kMaxTotalBytes) {
      return "Project assets exceed 128 MB portable .dvox archive cap";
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
      return "Cannot open temporary .dvox archive for writing";
    }
    out.write(reinterpret_cast<const char*>(archive.data()),
              static_cast<std::streamsize>(archive.size()));
    if (!out.good()) {
      return "Failed writing portable .dvox archive bytes";
    }
  }
  std::error_code ec;
  if (std::filesystem::exists(out_path, ec)) {
    // Keep a rolling previous-revision backup (`.dvox.bak`) so accidental overwrites are recoverable.
    std::error_code bak_ec;
    std::filesystem::copy_file(out_path, out_path.string() + ".bak",
                               std::filesystem::copy_options::overwrite_existing, bak_ec);
  }
  std::filesystem::rename(tmp_path, out_path, ec);
  if (ec) {
    return "Atomic rename failed for .dvox archive";
  }
  return {};
}

} // namespace deckavox::deck
