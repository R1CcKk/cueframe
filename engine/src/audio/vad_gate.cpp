#include "cueframe/audio/vad_gate.hpp"

#include <cmath>

namespace cueframe::audio {

bool EnergyVadGate::process_chunk(std::span<const float> pcm_chunk) noexcept {
  if (pcm_chunk.empty()) {
    return remaining_hangover_ > 0;
  }

  double sum_sq = 0.0;
  for (const float sample : pcm_chunk) {
    const double s = static_cast<double>(sample);
    sum_sq += s * s;
  }

  const double mean_sq = sum_sq / static_cast<double>(pcm_chunk.size());
  last_rms_ = static_cast<float>(std::sqrt(mean_sq));

  if (last_rms_ >= config_.rms_threshold) {
    remaining_hangover_ = config_.hangover_chunks;
    return true;
  }

  if (remaining_hangover_ > 0) {
    --remaining_hangover_;
    return true;
  }

  return false;
}

} // namespace cueframe::audio
