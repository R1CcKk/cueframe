#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::nlp {

// Persistent user-level voice profile stored in ~/Library/Application Support/Deckavox/voice_profile.json.
// Persists:
//   1. Cross-deck personal pronunciation mappings (canonical trigger -> speaker's learned phrases)
//      so calibrated technical terms (C++, NCCL, AllReduce, Gini, names) work on ALL future decks!
//   2. Enrolled acoustic voiceprint vector (41 floats) + Speaker Lock preference & threshold.
class VoiceProfile {
public:
  static std::filesystem::path default_profile_path();

  bool load(const std::filesystem::path& path);
  bool save(const std::filesystem::path& path) const;

  void add_pronunciation(std::string_view canonical_phrase, std::string_view heard_alias);
  bool remove_pronunciation(std::string_view canonical_phrase, std::string_view heard_alias);
  void clear_pronunciations();

  // Returns all learned pronunciation aliases for a given trigger phrase (case/punct normalized).
  [[nodiscard]] std::vector<std::string> aliases_for(std::string_view canonical_phrase) const;

  [[nodiscard]] const std::map<std::string, std::vector<std::string>>& pronunciations()
      const noexcept {
    return pronunciations_;
  }

  void set_voiceprint(std::vector<float> vec);
  void clear_voiceprint() noexcept;
  [[nodiscard]] bool has_voiceprint() const noexcept { return !voiceprint_.empty(); }
  [[nodiscard]] const std::vector<float>& voiceprint() const noexcept { return voiceprint_; }

  void set_speaker_lock_enabled(bool enabled) noexcept { speaker_lock_enabled_ = enabled; }
  [[nodiscard]] bool speaker_lock_enabled() const noexcept { return speaker_lock_enabled_; }

  void set_speaker_threshold(float threshold) noexcept { speaker_threshold_ = threshold; }
  [[nodiscard]] float speaker_threshold() const noexcept { return speaker_threshold_; }

  void set_onboarding_completed(bool done) noexcept { onboarding_completed_ = done; }
  [[nodiscard]] bool onboarding_completed() const noexcept { return onboarding_completed_; }

  void set_preferred_language(std::string_view lang);
  [[nodiscard]] const std::string& preferred_language() const noexcept {
    return preferred_language_;
  }

  [[nodiscard]] std::string to_json(bool as_ws_event = false, bool is_enrolling = false,
                                    float enroll_progress = 0.0F, float last_similarity = 1.0F) const;

private:
  [[nodiscard]] static std::string normalize_key(std::string_view raw);

  std::map<std::string, std::vector<std::string>> pronunciations_;
  std::vector<float> voiceprint_;
  bool speaker_lock_enabled_{false};
  float speaker_threshold_{0.78F};
  bool onboarding_completed_{false};
  std::string preferred_language_{"en"};
};

} // namespace deckavox::nlp
