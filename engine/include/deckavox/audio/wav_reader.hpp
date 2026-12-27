#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace deckavox::audio {

struct WavLoadResult {
  std::vector<float> samples_16khz;
  std::uint32_t sample_rate{0U};
  std::string error_message;

  [[nodiscard]] bool ok() const noexcept { return error_message.empty() && sample_rate == 16000U; }
};

// Loads a 16-bit PCM mono 16 kHz RIFF/WAVE file into normalized [-1.0, +1.0] float32 samples.
[[nodiscard]] WavLoadResult load_wav_mono_16khz(const std::filesystem::path& wav_path);

// Writes normalized [-1.0, +1.0] float32 mono 16 kHz samples as a 16-bit PCM RIFF/WAVE file.
[[nodiscard]] bool write_wav_mono_16khz(const std::filesystem::path& wav_path,
                                        std::span<const float> samples);

} // namespace deckavox::audio
