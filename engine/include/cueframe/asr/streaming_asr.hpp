#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cueframe::asr {

struct StreamingToken {
  std::string text;
  std::vector<std::string> alternatives; // N-best acoustic hypotheses for accent robustness
  std::int64_t timestamp_ms{0};
  float acoustic_confidence{1.0F};
  bool is_stable{true};
  bool is_full_utterance_snapshot{false};
};

class IStreamingAsr {
public:
  virtual ~IStreamingAsr() = default;

  // Updates active slide hotwords for contextual beam-search biasing.
  virtual void set_slide_hotwords(std::span<const std::string> hotwords) = 0;

  // Feeds 16 kHz mono float32 PCM samples.
  virtual void push_audio(std::span<const float> pcm_16khz, std::int64_t now_ms) = 0;

  // Drains newly decoded partial/stable tokens.
  [[nodiscard]] virtual std::vector<StreamingToken> poll_tokens() = 0;

  virtual void reset() = 0;
};

} // namespace cueframe::asr
