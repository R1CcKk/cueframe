#include "deckavox/nlp/voice_profile.hpp"

#include "deckavox/ipc/local_bridge_server.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <simdjson.h>
#include <sstream>

namespace deckavox::nlp {

std::filesystem::path VoiceProfile::default_profile_path() {
  if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    return std::filesystem::path(home) /
           "Library/Application Support/Deckavox/voice_profile.json";
  }
  return std::filesystem::temp_directory_path() / "deckavox_voice_profile.json";
}

std::string VoiceProfile::normalize_key(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_space = true;
  for (const char c : raw) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '+' || c == '#') {
      out.push_back(static_cast<char>(std::tolower(uc)));
      prev_space = false;
    } else if (!prev_space) {
      out.push_back(' ');
      prev_space = true;
    }
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

bool VoiceProfile::load(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return false;
  }
  std::ifstream in(path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string raw = ss.str();
  if (raw.empty()) {
    return false;
  }

  simdjson::dom::parser parser;
  simdjson::dom::object root;
  const simdjson::padded_string padded(raw);
  if (parser.parse(padded).get(root) != simdjson::SUCCESS) {
    return false;
  }

  pronunciations_.clear();
  voiceprint_.clear();
  speaker_lock_enabled_ = false;
  speaker_threshold_ = 0.78F;
  onboarding_completed_ = false;
  preferred_language_ = "en";

  bool lock_b = false;
  if (root["speaker_lock_enabled"].get(lock_b) == simdjson::SUCCESS) {
    speaker_lock_enabled_ = lock_b;
  }
  bool onb_b = false;
  if (root["onboarding_completed"].get(onb_b) == simdjson::SUCCESS) {
    onboarding_completed_ = onb_b;
  }
  std::string_view pref_lang_sv;
  if (root["preferred_language"].get(pref_lang_sv) == simdjson::SUCCESS) {
    set_preferred_language(pref_lang_sv);
  }
  double thr_d = 0.78;
  if (root["speaker_threshold"].get(thr_d) == simdjson::SUCCESS) {
    speaker_threshold_ = std::clamp(static_cast<float>(thr_d), 0.55F, 0.94F);
  }

  simdjson::dom::array vp_arr;
  if (root["voiceprint"].get(vp_arr) == simdjson::SUCCESS) {
    for (simdjson::dom::element el : vp_arr) {
      double v = 0.0;
      if (el.get(v) == simdjson::SUCCESS) {
        voiceprint_.push_back(static_cast<float>(v));
      }
    }
  }

  simdjson::dom::object prons_obj;
  if (root["pronunciations"].get(prons_obj) == simdjson::SUCCESS) {
    for (auto field : prons_obj) {
      const std::string key = normalize_key(field.key);
      if (key.empty()) {
        continue;
      }
      simdjson::dom::array arr;
      if (field.value.get(arr) != simdjson::SUCCESS) {
        continue;
      }
      for (simdjson::dom::element item : arr) {
        std::string_view sv;
        if (item.get(sv) == simdjson::SUCCESS && !sv.empty()) {
          add_pronunciation(key, sv);
        }
      }
    }
  }
  return true;
}

bool VoiceProfile::save(const std::filesystem::path& path) const {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
  }

  std::ostringstream oss;
  oss << "{\n  \"schema_version\": \"1.0\",\n"
      << "  \"onboarding_completed\": " << (onboarding_completed_ ? "true" : "false") << ",\n"
      << "  \"preferred_language\": \"" << ipc::json_escape(preferred_language_) << "\",\n"
      << "  \"speaker_lock_enabled\": " << (speaker_lock_enabled_ ? "true" : "false") << ",\n"
      << "  \"speaker_threshold\": " << std::fixed << std::setprecision(3) << speaker_threshold_
      << ",\n  \"voiceprint\": [";
  for (std::size_t i = 0U; i < voiceprint_.size(); ++i) {
    if (i > 0U) {
      oss << ",";
    }
    oss << std::fixed << std::setprecision(6) << voiceprint_[i];
  }
  oss << "],\n  \"pronunciations\": {\n";
  bool first_k = true;
  for (const auto& [k, vals] : pronunciations_) {
    if (vals.empty()) {
      continue;
    }
    if (!first_k) {
      oss << ",\n";
    }
    first_k = false;
    oss << "    \"" << ipc::json_escape(k) << "\": [";
    for (std::size_t i = 0U; i < vals.size(); ++i) {
      if (i > 0U) {
        oss << ", ";
      }
      oss << "\"" << ipc::json_escape(vals[i]) << "\"";
    }
    oss << "]";
  }
  oss << "\n  }\n}\n";

  const std::filesystem::path tmp = path.string() + ".tmp";
  {
    std::ofstream out(tmp, std::ios::out | std::ios::binary);
    if (!out.is_open()) {
      return false;
    }
    out << oss.str();
    if (!out.good()) {
      return false;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  return !ec;
}

void VoiceProfile::add_pronunciation(std::string_view canonical_phrase,
                                     std::string_view heard_alias) {
  const std::string key = normalize_key(canonical_phrase);
  const std::string val = normalize_key(heard_alias);
  if (key.empty() || val.empty() || key == val) {
    return;
  }
  auto& list = pronunciations_[key];
  if (std::find(list.begin(), list.end(), val) == list.end() && list.size() < 8U) {
    list.push_back(val);
  }
}

bool VoiceProfile::remove_pronunciation(std::string_view canonical_phrase,
                                        std::string_view heard_alias) {
  const std::string key = normalize_key(canonical_phrase);
  const std::string val = normalize_key(heard_alias);
  auto it = pronunciations_.find(key);
  if (it == pronunciations_.end()) {
    return false;
  }
  auto& list = it->second;
  const auto old_sz = list.size();
  list.erase(std::remove(list.begin(), list.end(), val), list.end());
  const bool removed = (list.size() != old_sz);
  if (list.empty()) {
    pronunciations_.erase(it);
  }
  return removed;
}

void VoiceProfile::clear_pronunciations() { pronunciations_.clear(); }

std::vector<std::string> VoiceProfile::aliases_for(std::string_view canonical_phrase) const {
  const std::string key = normalize_key(canonical_phrase);
  const auto it = pronunciations_.find(key);
  if (it == pronunciations_.end()) {
    return {};
  }
  return it->second;
}

void VoiceProfile::set_voiceprint(std::vector<float> vec) { voiceprint_ = std::move(vec); }

void VoiceProfile::set_preferred_language(std::string_view lang) {
  if (lang.size() >= 2U && (lang[0] == 'i' || lang[0] == 'I') &&
      (lang[1] == 't' || lang[1] == 'T')) {
    preferred_language_ = "it";
  } else {
    preferred_language_ = "en";
  }
}

void VoiceProfile::clear_voiceprint() noexcept {
  voiceprint_.clear();
  speaker_lock_enabled_ = false;
}

std::string VoiceProfile::to_json(bool as_ws_event, bool is_enrolling, float enroll_progress,
                                  float last_similarity) const {
  std::ostringstream oss;
  oss << "{\"v\":1,\"ok\":true";
  if (as_ws_event) {
    oss << ",\"type\":\"voice_profile\"";
  }
  oss << ",\"onboarding_completed\":" << (onboarding_completed_ ? "true" : "false")
      << ",\"preferred_language\":\"" << ipc::json_escape(preferred_language_) << "\""
      << ",\"has_voiceprint\":" << (has_voiceprint() ? "true" : "false")
      << ",\"speaker_lock_enabled\":" << (speaker_lock_enabled_ ? "true" : "false")
      << ",\"speaker_threshold\":" << std::fixed << std::setprecision(3) << speaker_threshold_
      << ",\"is_enrolling\":" << (is_enrolling ? "true" : "false")
      << ",\"enroll_progress\":" << std::fixed << std::setprecision(3) << enroll_progress
      << ",\"last_similarity\":" << std::fixed << std::setprecision(3) << last_similarity
      << ",\"pronunciations\":[";
  bool first = true;
  for (const auto& [k, vals] : pronunciations_) {
    for (const std::string& v : vals) {
      if (!first) {
        oss << ",";
      }
      first = false;
      oss << "{\"canonical\":\"" << ipc::json_escape(k) << "\",\"alias\":\"" << ipc::json_escape(v)
          << "\"}";
    }
  }
  oss << "]}";
  return oss.str();
}

} // namespace deckavox::nlp
