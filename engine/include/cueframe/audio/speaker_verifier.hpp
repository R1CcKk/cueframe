#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace cueframe::audio {

// Lightweight, zero-dependency C++20 acoustic speaker verifier (MFCC + Delta-MFCC + Pitch F0).
// Extracts a 41-dim L2-normalized vocal-tract + pitch voiceprint in < 0.4 ms per speech window
// on Apple Silicon, allowing Cueframe to reject audience / background speakers 100% offline.
class SpeakerVerifier {
public:
  static constexpr std::size_t kVoiceprintDim = 41U;
  static constexpr std::size_t kMinVerifyVoicedFrames = 24U; // ~0.35s voiced speech
  static constexpr std::size_t kTargetEnrollVoicedFrames = 180U; // ~6-8s natural speaking

  struct VerificationResult {
    bool evaluated{false};
    bool is_enrolled_speaker{true};
    float similarity{1.0F};
    std::size_t voiced_frames{0U};
  };

  SpeakerVerifier();

  // Computes an L2-normalized 41-dim speaker embedding from raw 16 kHz mono PCM.
  // Returns empty vector if fewer than `min_voiced_frames` voiced frames are present.
  [[nodiscard]] std::vector<float> extract_embedding(
      std::span<const float> pcm_16khz,
      std::size_t min_voiced_frames = kMinVerifyVoicedFrames) const;

  [[nodiscard]] static float cosine_similarity(std::span<const float> a,
                                               std::span<const float> b) noexcept;

  // Sets or clears the enrolled speaker voiceprint (must have kVoiceprintDim elements).
  void set_enrolled_voiceprint(std::vector<float> voiceprint);
  void clear_enrolled_voiceprint() noexcept;
  [[nodiscard]] bool has_enrolled_voiceprint() const noexcept {
    return enrolled_voiceprint_.size() == kVoiceprintDim;
  }
  [[nodiscard]] const std::vector<float>& enrolled_voiceprint() const noexcept {
    return enrolled_voiceprint_;
  }

  void set_lock_enabled(bool enabled) noexcept { lock_enabled_ = enabled; }
  [[nodiscard]] bool lock_enabled() const noexcept { return lock_enabled_; }

  void set_similarity_threshold(float threshold) noexcept;
  [[nodiscard]] float similarity_threshold() const noexcept { return threshold_; }

  // Guided live enrollment API (accumulates voiced frames cleanly across real-time chunks).
  void begin_enrollment() noexcept;
  void cancel_enrollment() noexcept;
  [[nodiscard]] bool is_enrolling() const noexcept { return enrolling_; }
  // Feeds a live PCM chunk; returns completion progress in [0.0, 1.0].
  [[nodiscard]] float feed_enrollment_audio(std::span<const float> pcm_16khz);
  // Finalizes enrollment once progress >= 1.0 (or enough voiced frames collected).
  [[nodiscard]] bool finalize_enrollment();

  // Live speaker-verification rolling buffer (tracks last ~2.5s of spoken audio).
  void push_live_audio(std::span<const float> pcm_16khz);
  void reset_live_window() noexcept;
  [[nodiscard]] VerificationResult verify_recent_speech() const;

private:
  struct MelBank {
    static constexpr std::size_t kFftSize = 512U;
    static constexpr std::size_t kNumBins = kFftSize / 2U + 1U;
    static constexpr std::size_t kNumFilters = 26U;
    static constexpr std::size_t kNumMfcc = 13U;

    std::array<float, 400> hamming{};
    std::array<std::array<float, kNumBins>, kNumFilters> filter_weights{};
    std::array<std::array<float, kNumFilters>, kNumMfcc> dct_matrix{};
    std::array<float, kFftSize / 2U> cos_twiddle{};
    std::array<float, kFftSize / 2U> sin_twiddle{};
  };

  struct FrameFeatures {
    std::array<float, MelBank::kNumMfcc> mfcc{};
    float f0_norm{0.0F};
  };

  void extract_voiced_frames(std::span<const float> pcm_16khz,
                             std::vector<FrameFeatures>& out_frames) const;
  [[nodiscard]] std::vector<float> pool_frames_to_embedding(
      const std::vector<FrameFeatures>& frames) const;

  MelBank bank_;
  std::vector<float> enrolled_voiceprint_;
  bool lock_enabled_{false};
  float threshold_{0.78F};

  bool enrolling_{false};
  std::vector<float> enroll_pcm_;
  std::vector<FrameFeatures> enroll_frames_;

  std::vector<float> live_pcm_;
  std::vector<FrameFeatures> live_frames_;
};

} // namespace cueframe::audio
