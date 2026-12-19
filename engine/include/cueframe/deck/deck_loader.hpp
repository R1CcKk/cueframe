#pragma once

#include "cueframe/nlp/matcher.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cueframe::deck {

enum class DeckTheme {
  kStudioDark,
  kPaperCrisp
};

enum class DeckLanguage {
  kEnglish,
  kItalian,
  kMixed
};

enum class SlideLayout {
  kSingle,
  kSplit2,
  kGrid
};

enum class ElementType {
  kCode,
  kChart,
  kPeople,
  kDiagramHotspot,
  kPdfHotspot
};

enum class ConfirmMode {
  kAuto,
  kSoftConfirm
};

enum class TransitionAction {
  kSpotlight,
  kZoom,
  kIsolateSeries,
  kCallout,
  kNextSlide,
  kReset
};

struct NormalizedRegion {
  float x{0.0F};
  float y{0.0F};
  float w{1.0F};
  float h{1.0F};
};

struct LineRange {
  int start_line{1};
  int end_line{1};
};

struct TargetTransition {
  TransitionAction action{TransitionAction::kSpotlight};
  std::optional<LineRange> lines;
  std::string series;
  float zoom{1.12F};
  float dim_others{0.25F};
  int duration_ms{240};
  std::optional<NormalizedRegion> region;
};

struct DeckTarget {
  nlp::SlideTargetSpec spec;
  ConfirmMode confirm_mode{ConfirmMode::kAuto};
  TargetTransition transition;
};

struct SlideElement {
  std::string id;
  ElementType type{ElementType::kCode};
  std::string lang;
  std::string source;
  std::string asset_path;
  std::optional<std::filesystem::path> resolved_asset_path;
  bool auto_ast{true};
  std::vector<DeckTarget> targets;
};

struct Slide {
  std::string id;
  std::string title;
  SlideLayout layout{SlideLayout::kSingle};
  std::vector<std::string> hotwords;
  std::vector<SlideElement> elements;

  // Extracts flat SlideTargetSpec list ready for SlidePreAnalyzer and HybridSlideMatcher.
  [[nodiscard]] std::vector<nlp::SlideTargetSpec> collect_target_specs() const;

  // Extracts ordered target IDs ready for PresentationStateMachine::load_slide_targets().
  [[nodiscard]] std::vector<std::string> collect_ordered_target_ids() const;

  // Looks up a full DeckTarget (including transition parameters) by ID.
  [[nodiscard]] const DeckTarget* find_target(std::string_view target_id) const noexcept;
};

struct Deck {
  std::string schema_version;
  std::string id;
  std::string title;
  DeckTheme theme{DeckTheme::kStudioDark};
  DeckLanguage language{DeckLanguage::kEnglish};
  std::filesystem::path root_dir;
  std::vector<Slide> slides;
};

enum class DeckErrorCode {
  kOk,
  kFileNotFound,
  kJsonParseError,
  kUnsupportedSchemaVersion,
  kInvalidField,
  kDuplicateId,
  kSecurityPathViolation
};

struct DeckLoadResult {
  std::optional<Deck> deck;
  DeckErrorCode error_code{DeckErrorCode::kOk};
  std::string error_message;

  [[nodiscard]] bool ok() const noexcept {
    return deck.has_value() && error_code == DeckErrorCode::kOk;
  }
};

// Loads, validates (against deck.v1.schema.json rules), and security-checks all relative asset
// paths inside a .deck.json file using ARM NEON-accelerated simdjson.
[[nodiscard]] DeckLoadResult load_deck_from_file(const std::filesystem::path& deck_file_path,
                                                 bool require_assets_exist = false);

// Parses and validates a .deck.json payload from memory confined to deck_root_dir.
[[nodiscard]] DeckLoadResult load_deck_from_string(std::string_view json_payload,
                                                   const std::filesystem::path& deck_root_dir,
                                                   bool require_assets_exist = false);

[[nodiscard]] std::string_view to_string(TransitionAction action) noexcept;
[[nodiscard]] std::string_view to_string(ElementType type) noexcept;

} // namespace cueframe::deck
