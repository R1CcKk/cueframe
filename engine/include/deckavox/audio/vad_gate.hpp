#pragma once

#include <span>

namespace deckavox::audio {

struct VadConfig {
  float rms_threshold{0.008F}; // ~ -42 dBFS floor for desktop/laptop mic
  int hangover_chunks{6};      // Keep gate open ~240 ms (6 x 40 ms) after speech energy drops
};

// Zero-allocation time-domain Voice Activity Detector (RMS energy + hangover hold).
// Acts as fast gatekeeper (< 0.01 ms) to prevent feeding room silence into streaming ASR.
class EnergyVadGate {
public:
  explicit EnergyVadGate(VadConfig config = {}) noexcept : config_(config) {}

  // Evaluates a PCM float32 chunk in [-1.0, +1.0] and returns true if voice/hangover is active.
  [[nodiscard]] bool process_chunk(std::span<const float> pcm_chunk) noexcept;

  [[nodiscard]] float last_rms() const noexcept { return last_rms_; }
  [[nodiscard]] float rms_threshold() const noexcept { return config_.rms_threshold; }
  void set_rms_threshold(float threshold) noexcept { config_.rms_threshold = threshold; }

  void reset() noexcept {
    remaining_hangover_ = 0;
    last_rms_ = 0.0F;
  }

private:
  VadConfig config_;
  int remaining_hangover_{0};
  float last_rms_{0.0F};
};

} // namespace deckavox::audio
