#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::deck {

struct DvoxLoadResult {
  bool ok{false};
  bool is_portable_archive{false};
  std::string raw_deck_json;
  std::filesystem::path asset_root_dir;
  std::string error;
};

// Returns true if `file_path` starts with standard ZIP magic bytes (`PK\x03\x04`).
[[nodiscard]] bool is_dvox_zip_archive(const std::filesystem::path& file_path);

// Fast (< 1 ms) metadata reader: returns the raw `deck.json` text whether `file_path` is a
// portable self-contained `.dvox` ZIP archive OR a legacy plain-JSON `.dvox` / `.deck.json` file.
[[nodiscard]] DvoxLoadResult read_dvox_deck_json_only(const std::filesystem::path& file_path);

// Loads a `.dvox` / `.deck.json` project. If it is a portable ZIP archive (`PK\x03\x04`), safely
// extracts its bundled assets (`imports/...`, `slides/...`, `benchmarks/...`) into
// `extract_root_dir` using path confinement and anti-zip-bomb limits.
[[nodiscard]] DvoxLoadResult open_dvox_or_json_deck(const std::filesystem::path& file_path,
                                                  const std::filesystem::path& extract_root_dir);

// Writes a single self-contained, portable `.dvox` ZIP archive atomically (`.tmp` -> `rename`)
// containing `deck.json` (DEFLATE) plus every referenced relative asset (STORE for already-
// compressed PDF/PNG/JPG, DEFLATE for CSV/text). Returns empty string on success.
[[nodiscard]] std::string write_portable_dvox_archive(
    const std::filesystem::path& out_path, std::string_view raw_deck_json,
    const std::filesystem::path& asset_root_dir,
    const std::vector<std::string>& relative_asset_paths);

} // namespace deckavox::deck
