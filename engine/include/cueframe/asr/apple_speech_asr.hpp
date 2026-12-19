#pragma once

#include "cueframe/asr/streaming_asr.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cueframe::asr {

#ifdef __APPLE__
// Native Apple Silicon Neural Engine streaming Speech-to-Text (Speech.framework).
// Enforces on-device offline recognition when supported, streams partial hypotheses in real time,
// and injects slide-specific hotwords via contextualStrings.
class AppleSpeechAsr final : public IStreamingAsr {
public:
  explicit AppleSpeechAsr(std::string locale_id = "en-US", bool require_on_device = true);
  ~AppleSpeechAsr() override;

  AppleSpeechAsr(const AppleSpeechAsr&) = delete;
  AppleSpeechAsr& operator=(const AppleSpeechAsr&) = delete;

  // Requests macOS Speech Recognition authorization and starts streaming session.
  // Returns empty string on success, or descriptive error message on failure.
  [[nodiscard]] std::string start();
  void stop() noexcept;

  void set_slide_hotwords(std::span<const std::string> hotwords) override;
  void push_audio(std::span<const float> pcm_16khz, std::int64_t now_ms) override;
  [[nodiscard]] std::vector<StreamingToken> poll_tokens() override;
  void reset() override;

  [[nodiscard]] bool is_on_device_active() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
#endif

} // namespace cueframe::asr
