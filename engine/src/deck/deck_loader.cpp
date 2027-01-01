#include "deckavox/deck/deck_loader.hpp"

#include "deckavox/security/security.hpp"

#include <fstream>
#include <simdjson.h>
#include <sstream>
#include <unordered_set>

namespace deckavox::deck {

namespace {

DeckLoadResult make_error(DeckErrorCode code, std::string msg) {
  return DeckLoadResult{
      .deck = std::nullopt,
      .error_code = code,
      .error_message = std::move(msg),
  };
}

std::optional<std::string> get_required_string(simdjson::dom::object obj, std::string_view key) {
  std::string_view val;
  if (obj[key].get(val) != simdjson::SUCCESS || val.empty()) {
    return std::nullopt;
  }
  return std::string(val);
}

std::string get_optional_string(simdjson::dom::object obj, std::string_view key) {
  std::string_view val;
  if (obj[key].get(val) == simdjson::SUCCESS) {
    return std::string(val);
  }
  return {};
}

bool read_string_array(simdjson::dom::object obj, std::string_view key,
                       std::vector<std::string>& out, bool required_non_empty) {
  simdjson::dom::element arr_elem;
  const auto err = obj[key].get(arr_elem);
  if (err == simdjson::NO_SUCH_FIELD) {
    return !required_non_empty;
  }
  if (err != simdjson::SUCCESS) {
    return false;
  }
  simdjson::dom::array arr;
  if (arr_elem.get(arr) != simdjson::SUCCESS) {
    return false;
  }
  for (simdjson::dom::element item : arr) {
    std::string_view sv;
    if (item.get(sv) != simdjson::SUCCESS || sv.empty()) {
      return false;
    }
    out.emplace_back(sv);
  }
  return !required_non_empty || !out.empty();
}

std::optional<DeckTheme> parse_theme(std::string_view s) noexcept {
  if (s == "studio-dark") {
    return DeckTheme::kStudioDark;
  }
  if (s == "paper-crisp") {
    return DeckTheme::kPaperCrisp;
  }
  return std::nullopt;
}

std::optional<DeckLanguage> parse_language(std::string_view s) noexcept {
  if (s == "en") {
    return DeckLanguage::kEnglish;
  }
  if (s == "it") {
    return DeckLanguage::kItalian;
  }
  if (s == "mixed") {
    return DeckLanguage::kMixed;
  }
  return std::nullopt;
}

std::optional<SlideLayout> parse_layout(std::string_view s) noexcept {
  if (s == "single") {
    return SlideLayout::kSingle;
  }
  if (s == "split-2") {
    return SlideLayout::kSplit2;
  }
  if (s == "grid") {
    return SlideLayout::kGrid;
  }
  return std::nullopt;
}

std::optional<ElementType> parse_element_type(std::string_view s) noexcept {
  if (s == "code") {
    return ElementType::kCode;
  }
  if (s == "chart") {
    return ElementType::kChart;
  }
  if (s == "people") {
    return ElementType::kPeople;
  }
  if (s == "diagram_hotspot") {
    return ElementType::kDiagramHotspot;
  }
  if (s == "pdf_hotspot") {
    return ElementType::kPdfHotspot;
  }
  return std::nullopt;
}

std::optional<ChartKind> parse_chart_kind(std::string_view s) noexcept {
  if (s == "bar") {
    return ChartKind::kBar;
  }
  if (s == "line_scaling") {
    return ChartKind::kLineScaling;
  }
  return std::nullopt;
}

std::optional<ConfirmMode> parse_confirm_mode(std::string_view s) noexcept {
  if (s == "auto") {
    return ConfirmMode::kAuto;
  }
  if (s == "soft_confirm") {
    return ConfirmMode::kSoftConfirm;
  }
  return std::nullopt;
}

std::optional<TransitionAction> parse_transition_action(std::string_view s) noexcept {
  if (s == "spotlight") {
    return TransitionAction::kSpotlight;
  }
  if (s == "zoom") {
    return TransitionAction::kZoom;
  }
  if (s == "multi_focus") {
    return TransitionAction::kMultiFocus;
  }
  if (s == "reveal_curtain") {
    return TransitionAction::kRevealCurtain;
  }
  if (s == "term_highlight") {
    return TransitionAction::kTermHighlight;
  }
  if (s == "node_pulse") {
    return TransitionAction::kNodePulse;
  }
  if (s == "isolate_series") {
    return TransitionAction::kIsolateSeries;
  }
  if (s == "trace_segment") {
    return TransitionAction::kTraceSegment;
  }
  if (s == "callout_delta") {
    return TransitionAction::kCalloutDelta;
  }
  if (s == "threshold_line") {
    return TransitionAction::kThresholdLine;
  }
  if (s == "delta_bracket") {
    return TransitionAction::kDeltaBracket;
  }
  if (s == "flow_path") {
    return TransitionAction::kFlowPath;
  }
  if (s == "callout") {
    return TransitionAction::kCallout;
  }
  if (s == "next_slide") {
    return TransitionAction::kNextSlide;
  }
  if (s == "reset") {
    return TransitionAction::kReset;
  }
  return std::nullopt;
}

bool parse_transition(simdjson::dom::object trans_obj, TargetTransition& out, std::string& err_msg) {
  const auto action_str = get_required_string(trans_obj, "action");
  if (!action_str.has_value()) {
    err_msg = "Transition missing required 'action'";
    return false;
  }
  const auto action = parse_transition_action(*action_str);
  if (!action.has_value()) {
    err_msg = "Unknown transition action: " + *action_str;
    return false;
  }
  out.action = *action;
  out.series = get_optional_string(trans_obj, "series");
  out.callout_x = get_optional_string(trans_obj, "callout_x");

  if (!read_string_array(trans_obj, "linked_targets", out.linked_targets, false)) {
    err_msg = "Transition 'linked_targets' must be an array of non-empty target id strings";
    return false;
  }
  if (out.linked_targets.size() > 6U) {
    err_msg = "Transition 'linked_targets' exceeds maximum of 6 targets";
    return false;
  }

  simdjson::dom::array xrange_arr;
  if (trans_obj["x_range"].get(xrange_arr) == simdjson::SUCCESS) {
    if (xrange_arr.size() != 2U) {
      err_msg = "Transition 'x_range' must be a 2-element [start_x, end_x] string array";
      return false;
    }
    std::string_view x0;
    std::string_view x1;
    if (xrange_arr.at(0).get(x0) != simdjson::SUCCESS ||
        xrange_arr.at(1).get(x1) != simdjson::SUCCESS || x0.empty() || x1.empty()) {
      err_msg = "Transition 'x_range' entries must be non-empty strings";
      return false;
    }
    out.x_range = DomainRange{.start_x = std::string(x0), .end_x = std::string(x1)};
  }

  simdjson::dom::array wp_arr;
  if (trans_obj["waypoints"].get(wp_arr) == simdjson::SUCCESS) {
    if (wp_arr.size() < 2U || wp_arr.size() > 8U) {
      err_msg = "Transition 'waypoints' must contain between 2 and 8 [x, y] pairs";
      return false;
    }
    for (simdjson::dom::element pt_elem : wp_arr) {
      simdjson::dom::array pt_arr;
      double px = 0.0;
      double py = 0.0;
      if (pt_elem.get(pt_arr) != simdjson::SUCCESS || pt_arr.size() != 2U ||
          pt_arr.at(0).get(px) != simdjson::SUCCESS || pt_arr.at(1).get(py) != simdjson::SUCCESS ||
          px < 0.0 || px > 1.0 || py < 0.0 || py > 1.0) {
        err_msg = "Transition 'waypoints' entries must be normalized [x, y] pairs in [0.0, 1.0]";
        return false;
      }
      out.waypoints.push_back(
          NormalizedPoint{.x = static_cast<float>(px), .y = static_cast<float>(py)});
    }
  }

  double zoom_d = 0.0;
  if (trans_obj["zoom"].get(zoom_d) == simdjson::SUCCESS) {
    if (zoom_d < 1.0 || zoom_d > 3.0) {
      err_msg = "Transition 'zoom' out of bounds [1.0, 3.0]";
      return false;
    }
    out.zoom = static_cast<float>(zoom_d);
  }

  double dim_d = 0.0;
  if (trans_obj["dim_others"].get(dim_d) == simdjson::SUCCESS) {
    if (dim_d < 0.05 || dim_d > 1.0) {
      err_msg = "Transition 'dim_others' out of bounds [0.05, 1.0]";
      return false;
    }
    out.dim_others = static_cast<float>(dim_d);
  }

  std::int64_t dur_i = 0;
  if (trans_obj["duration_ms"].get(dur_i) == simdjson::SUCCESS) {
    if (dur_i < 80 || dur_i > 1200) {
      err_msg = "Transition 'duration_ms' out of bounds [80, 1200]";
      return false;
    }
    out.duration_ms = static_cast<int>(dur_i);
  }

  simdjson::dom::array lines_arr;
  if (trans_obj["lines"].get(lines_arr) == simdjson::SUCCESS) {
    if (lines_arr.size() != 2U) {
      err_msg = "Transition 'lines' must be a 2-element [start, end] array";
      return false;
    }
    std::int64_t l0 = 0;
    std::int64_t l1 = 0;
    if (lines_arr.at(0).get(l0) != simdjson::SUCCESS ||
        lines_arr.at(1).get(l1) != simdjson::SUCCESS || l0 < 1 || l1 < l0) {
      err_msg = "Invalid 'lines' range in transition";
      return false;
    }
    out.lines = LineRange{.start_line = static_cast<int>(l0), .end_line = static_cast<int>(l1)};
  }

  simdjson::dom::object reg_obj;
  if (trans_obj["region"].get(reg_obj) == simdjson::SUCCESS) {
    double rx = 0.0;
    double ry = 0.0;
    double rw = 0.0;
    double rh = 0.0;
    if (reg_obj["x"].get(rx) != simdjson::SUCCESS || reg_obj["y"].get(ry) != simdjson::SUCCESS ||
        reg_obj["w"].get(rw) != simdjson::SUCCESS || reg_obj["h"].get(rh) != simdjson::SUCCESS) {
      err_msg = "Transition 'region' requires numeric x, y, w, h";
      return false;
    }
    if (rx < 0.0 || rx > 1.0 || ry < 0.0 || ry > 1.0 || rw < 0.01 || rw > 1.0 || rh < 0.01 ||
        rh > 1.0) {
      err_msg = "Transition 'region' coordinates out of normalized [0.0, 1.0] bounds";
      return false;
    }
    out.region = NormalizedRegion{
        .x = static_cast<float>(rx),
        .y = static_cast<float>(ry),
        .w = static_cast<float>(rw),
        .h = static_cast<float>(rh),
    };
  }

  return true;
}

} // namespace

std::vector<nlp::SlideTargetSpec> Slide::collect_target_specs() const {
  std::vector<nlp::SlideTargetSpec> out;
  for (const SlideElement& el : elements) {
    for (const DeckTarget& dt : el.targets) {
      out.push_back(dt.spec);
    }
  }
  return out;
}

std::vector<std::string> Slide::collect_ordered_target_ids() const {
  std::vector<std::string> ids;
  for (const SlideElement& el : elements) {
    for (const DeckTarget& dt : el.targets) {
      ids.push_back(dt.spec.id);
    }
  }
  return ids;
}

const DeckTarget* Slide::find_target(std::string_view target_id) const noexcept {
  for (const SlideElement& el : elements) {
    for (const DeckTarget& dt : el.targets) {
      if (dt.spec.id == target_id) {
        return &dt;
      }
    }
  }
  return nullptr;
}

DeckLoadResult load_deck_from_file(const std::filesystem::path& deck_file_path,
                                   bool require_assets_exist) {
  std::ifstream in(deck_file_path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return make_error(DeckErrorCode::kFileNotFound,
                      "Cannot open deck file: " + deck_file_path.string());
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();

  std::filesystem::path root_dir = deck_file_path.parent_path();
  if (root_dir.empty()) {
    root_dir = std::filesystem::current_path();
  }
  return load_deck_from_string(buffer.str(), root_dir, require_assets_exist);
}

DeckLoadResult load_deck_from_string(std::string_view json_payload,
                                     const std::filesystem::path& deck_root_dir,
                                     bool require_assets_exist) {
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  const simdjson::padded_string padded(json_payload.data(), json_payload.size());
  if (parser.parse(padded).get(doc) != simdjson::SUCCESS) {
    return make_error(DeckErrorCode::kJsonParseError, "Malformed JSON syntax in deck payload");
  }

  simdjson::dom::object root_obj;
  if (doc.get(root_obj) != simdjson::SUCCESS) {
    return make_error(DeckErrorCode::kInvalidField, "Deck root must be a JSON object");
  }

  const auto version = get_required_string(root_obj, "schema_version");
  if (!version.has_value() || *version != "1.0") {
    return make_error(DeckErrorCode::kUnsupportedSchemaVersion,
                      "Unsupported or missing schema_version (expected '1.0')");
  }

  const auto deck_id = get_required_string(root_obj, "id");
  const auto deck_title = get_required_string(root_obj, "title");
  const auto theme_str = get_required_string(root_obj, "theme");
  const auto lang_str = get_required_string(root_obj, "language");
  if (!deck_id.has_value() || !deck_title.has_value() || !theme_str.has_value() ||
      !lang_str.has_value()) {
    return make_error(DeckErrorCode::kInvalidField,
                      "Deck missing required top-level field (id, title, theme, or language)");
  }

  const auto theme = parse_theme(*theme_str);
  const auto lang = parse_language(*lang_str);
  if (!theme.has_value() || !lang.has_value()) {
    return make_error(DeckErrorCode::kInvalidField, "Invalid deck theme or language enum value");
  }

  simdjson::dom::array slides_arr;
  if (root_obj["slides"].get(slides_arr) != simdjson::SUCCESS || slides_arr.size() == 0U) {
    return make_error(DeckErrorCode::kInvalidField, "Deck must contain a non-empty 'slides' array");
  }

  Deck out_deck;
  out_deck.schema_version = *version;
  out_deck.id = *deck_id;
  out_deck.title = *deck_title;
  out_deck.theme = *theme;
  out_deck.language = *lang;
  out_deck.root_dir = deck_root_dir;

  std::unordered_set<std::string> slide_ids;

  for (simdjson::dom::element slide_elem : slides_arr) {
    simdjson::dom::object slide_obj;
    if (slide_elem.get(slide_obj) != simdjson::SUCCESS) {
      return make_error(DeckErrorCode::kInvalidField, "Slide entry must be an object");
    }

    const auto sid = get_required_string(slide_obj, "id");
    const auto stitle = get_required_string(slide_obj, "title");
    const auto slayout_str = get_required_string(slide_obj, "layout");
    if (!sid.has_value() || !stitle.has_value() || !slayout_str.has_value()) {
      return make_error(DeckErrorCode::kInvalidField, "Slide missing id, title, or layout");
    }
    if (!slide_ids.insert(*sid).second) {
      return make_error(DeckErrorCode::kDuplicateId, "Duplicate slide id: " + *sid);
    }

    const auto slayout = parse_layout(*slayout_str);
    if (!slayout.has_value()) {
      return make_error(DeckErrorCode::kInvalidField, "Invalid slide layout: " + *slayout_str);
    }

    Slide slide;
    slide.id = *sid;
    slide.title = *stitle;
    slide.layout = *slayout;
    if (!read_string_array(slide_obj, "hotwords", slide.hotwords, false)) {
      return make_error(DeckErrorCode::kInvalidField, "Invalid 'hotwords' array in slide " + *sid);
    }
    slide.notes = get_optional_string(slide_obj, "notes");
    if (slide.notes.size() > 16000U) {
      return make_error(DeckErrorCode::kInvalidField,
                        "Slide '" + *sid + "' speaker notes exceed 16 KB limit");
    }

    simdjson::dom::array elems_arr;
    if (slide_obj["elements"].get(elems_arr) != simdjson::SUCCESS || elems_arr.size() == 0U) {
      return make_error(DeckErrorCode::kInvalidField,
                        "Slide '" + *sid + "' must contain at least one element");
    }

    std::unordered_set<std::string> target_ids_in_slide;

    for (simdjson::dom::element el_item : elems_arr) {
      simdjson::dom::object el_obj;
      if (el_item.get(el_obj) != simdjson::SUCCESS) {
        return make_error(DeckErrorCode::kInvalidField, "Element entry must be an object");
      }

      const auto eid = get_required_string(el_obj, "id");
      const auto etype_str = get_required_string(el_obj, "type");
      if (!eid.has_value() || !etype_str.has_value()) {
        return make_error(DeckErrorCode::kInvalidField, "Element missing id or type");
      }
      const auto etype = parse_element_type(*etype_str);
      if (!etype.has_value()) {
        return make_error(DeckErrorCode::kInvalidField, "Unknown element type: " + *etype_str);
      }

      SlideElement element;
      element.id = *eid;
      element.type = *etype;
      element.lang = get_optional_string(el_obj, "lang");
      element.source = get_optional_string(el_obj, "source");
      element.asset_path = get_optional_string(el_obj, "asset_path");
      element.x_column = get_optional_string(el_obj, "x_column");
      element.x_label = get_optional_string(el_obj, "x_label");
      element.y_label = get_optional_string(el_obj, "y_label");
      element.ideal_column = get_optional_string(el_obj, "ideal_column");

      const std::string ck_str = get_optional_string(el_obj, "chart_kind");
      if (!ck_str.empty()) {
        const auto ck = parse_chart_kind(ck_str);
        if (!ck.has_value()) {
          return make_error(DeckErrorCode::kInvalidField, "Unknown chart_kind: " + ck_str);
        }
        element.chart_kind = *ck;
      }

      simdjson::dom::element scol_elem;
      const auto scol_err = el_obj["series_columns"].get(scol_elem);
      if (scol_err == simdjson::SUCCESS) {
        simdjson::dom::array scol_arr;
        if (scol_elem.get(scol_arr) != simdjson::SUCCESS) {
          return make_error(DeckErrorCode::kInvalidField,
                            "Element 'series_columns' must be an array");
        }
        for (simdjson::dom::element sc_item : scol_arr) {
          simdjson::dom::object sc_obj;
          if (sc_item.get(sc_obj) != simdjson::SUCCESS) {
            return make_error(DeckErrorCode::kInvalidField,
                              "series_columns entry must be an object");
          }
          const auto sc_id = get_required_string(sc_obj, "id");
          const auto sc_lbl = get_required_string(sc_obj, "label");
          if (!sc_id.has_value() || !sc_lbl.has_value()) {
            return make_error(DeckErrorCode::kInvalidField,
                              "series_columns entry requires 'id' and 'label'");
          }
          std::string sc_tone = get_optional_string(sc_obj, "tone");
          if (sc_tone.empty()) {
            sc_tone = "accent";
          } else if (sc_tone != "accent" && sc_tone != "ok" && sc_tone != "warn" &&
                     sc_tone != "muted") {
            return make_error(DeckErrorCode::kInvalidField,
                              "Invalid series_columns tone: " + sc_tone);
          }
          element.series_columns.push_back(ChartSeriesColumn{
              .id = *sc_id,
              .label = *sc_lbl,
              .tone = std::move(sc_tone),
          });
        }
      } else if (scol_err != simdjson::NO_SUCH_FIELD) {
        return make_error(DeckErrorCode::kInvalidField, "Malformed 'series_columns' field");
      }

      bool auto_ast_val = true;
      if (el_obj["auto_ast"].get(auto_ast_val) == simdjson::SUCCESS) {
        element.auto_ast = auto_ast_val;
      }

      std::int64_t page_val = 1;
      if (el_obj["page"].get(page_val) == simdjson::SUCCESS) {
        if (page_val < 1 || page_val > 1000) {
          return make_error(DeckErrorCode::kInvalidField, "Element 'page' out of bounds [1, 1000]");
        }
        element.page = static_cast<int>(page_val);
      }

      // Enforce path-traversal confinement on every external asset (CSV, PDF, SVG, images).
      if (!element.asset_path.empty()) {
        const auto confined =
            security::resolve_confined_path(deck_root_dir, std::filesystem::path(element.asset_path));
        if (!confined.has_value()) {
          return make_error(DeckErrorCode::kSecurityPathViolation,
                            "Blocked unsafe or escaping asset_path: " + element.asset_path);
        }
        if (require_assets_exist && !std::filesystem::exists(*confined)) {
          return make_error(DeckErrorCode::kFileNotFound,
                            "Referenced asset does not exist: " + element.asset_path);
        }
        element.resolved_asset_path = *confined;
      }

      simdjson::dom::array targets_arr;
      if (el_obj["targets"].get(targets_arr) != simdjson::SUCCESS) {
        return make_error(DeckErrorCode::kInvalidField,
                          "Element '" + *eid + "' missing 'targets' array");
      }

      for (simdjson::dom::element t_item : targets_arr) {
        simdjson::dom::object t_obj;
        if (t_item.get(t_obj) != simdjson::SUCCESS) {
          return make_error(DeckErrorCode::kInvalidField, "Target entry must be an object");
        }

        const auto tid = get_required_string(t_obj, "id");
        const auto tlabel = get_required_string(t_obj, "label");
        if (!tid.has_value() || !tlabel.has_value()) {
          return make_error(DeckErrorCode::kInvalidField, "Target missing id or label");
        }
        if (!target_ids_in_slide.insert(*tid).second) {
          return make_error(DeckErrorCode::kDuplicateId,
                            "Duplicate target id '" + *tid + "' in slide '" + *sid + "'");
        }

        DeckTarget dt;
        dt.spec.id = *tid;
        dt.spec.label = *tlabel;

        if (!read_string_array(t_obj, "triggers", dt.spec.triggers, true)) {
          return make_error(DeckErrorCode::kInvalidField,
                            "Target '" + *tid + "' must have a non-empty 'triggers' array");
        }
        if (!read_string_array(t_obj, "paraphrases", dt.spec.paraphrases, false) ||
            !read_string_array(t_obj, "negative_triggers", dt.spec.negative_triggers, false)) {
          return make_error(DeckErrorCode::kInvalidField,
                            "Invalid paraphrases or negative_triggers in target '" + *tid + "'");
        }

        const std::string cm_str = get_optional_string(t_obj, "confirm_mode");
        if (!cm_str.empty()) {
          const auto cm = parse_confirm_mode(cm_str);
          if (!cm.has_value()) {
            return make_error(DeckErrorCode::kInvalidField, "Invalid confirm_mode: " + cm_str);
          }
          dt.confirm_mode = *cm;
        }

        simdjson::dom::object trans_obj;
        if (t_obj["transition"].get(trans_obj) != simdjson::SUCCESS) {
          return make_error(DeckErrorCode::kInvalidField,
                            "Target '" + *tid + "' missing 'transition' object");
        }
        std::string trans_err;
        if (!parse_transition(trans_obj, dt.transition, trans_err)) {
          return make_error(DeckErrorCode::kInvalidField,
                            "Target '" + *tid + "': " + trans_err);
        }

        element.targets.push_back(std::move(dt));
      }

      slide.elements.push_back(std::move(element));
    }

    // Cross-validate linked_targets within the slide so typos fail fast at load time.
    for (const SlideElement& el : slide.elements) {
      for (const DeckTarget& dt : el.targets) {
        for (const std::string& linked_id : dt.transition.linked_targets) {
          if (linked_id == dt.spec.id || target_ids_in_slide.find(linked_id) == target_ids_in_slide.end()) {
            return make_error(DeckErrorCode::kInvalidField,
                              "Target '" + dt.spec.id + "' references invalid linked_target '" +
                                  linked_id + "'");
          }
        }
      }
    }

    out_deck.slides.push_back(std::move(slide));
  }

  return DeckLoadResult{
      .deck = std::move(out_deck),
      .error_code = DeckErrorCode::kOk,
      .error_message = {},
  };
}

std::string_view to_string(TransitionAction action) noexcept {
  switch (action) {
  case TransitionAction::kSpotlight:
    return "spotlight";
  case TransitionAction::kZoom:
    return "zoom";
  case TransitionAction::kMultiFocus:
    return "multi_focus";
  case TransitionAction::kRevealCurtain:
    return "reveal_curtain";
  case TransitionAction::kTermHighlight:
    return "term_highlight";
  case TransitionAction::kNodePulse:
    return "node_pulse";
  case TransitionAction::kIsolateSeries:
    return "isolate_series";
  case TransitionAction::kTraceSegment:
    return "trace_segment";
  case TransitionAction::kCalloutDelta:
    return "callout_delta";
  case TransitionAction::kThresholdLine:
    return "threshold_line";
  case TransitionAction::kDeltaBracket:
    return "delta_bracket";
  case TransitionAction::kFlowPath:
    return "flow_path";
  case TransitionAction::kCallout:
    return "callout";
  case TransitionAction::kNextSlide:
    return "next_slide";
  case TransitionAction::kReset:
    return "reset";
  }
  return "spotlight";
}

std::string_view to_string(ElementType type) noexcept {
  switch (type) {
  case ElementType::kCode:
    return "code";
  case ElementType::kChart:
    return "chart";
  case ElementType::kPeople:
    return "people";
  case ElementType::kDiagramHotspot:
    return "diagram_hotspot";
  case ElementType::kPdfHotspot:
    return "pdf_hotspot";
  }
  return "code";
}

} // namespace deckavox::deck
