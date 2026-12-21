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

// Deterministic replay ASR used in CI regression suites and offline simulations.
class ReplayAsr final : public IStreamingAsr {
public:
  void enqueue_scripted_token(StreamingToken token) { queue_.push_back(std::move(token)); }

  void set_slide_hotwords(std::span<const std::string> hotwords) override {
    active_hotwords_.assign(hotwords.begin(), hotwords.end());
  }

  void push_audio(std::span<const float> /*pcm_16khz*/, std::int64_t /*now_ms*/) override {}

  [[nodiscard]] std::vector<StreamingToken> poll_tokens() override {
    std::vector<StreamingToken> out;
    out.swap(queue_);
    return out;
  }

  void reset() override { queue_.clear(); }

  [[nodiscard]] const std::vector<std::string>& active_hotwords() const noexcept {
    return active_hotwords_;
  }

private:
  std::vector<StreamingToken> queue_;
  std::vector<std::string> active_hotwords_;
};

} // namespace cueframe::asr
