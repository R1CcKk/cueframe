#pragma once

#include "deckavox/asr/streaming_asr.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace deckavox::asr {

// On-device streaming Whisper ASR (whisper.cpp + Apple Silicon Metal GPU / Flash Attention).
// Excels on non-native accented technical English, Italian, and EN/IT code-switching, using
// slide-specific hotword prompt conditioning (`initial_prompt`) on a dedicated worker thread.
class WhisperStreamingAsr final : public IStreamingAsr {
public:
  // language: "en", "it", or "auto" (multilingual auto-detect).
  WhisperStreamingAsr(std::filesystem::path model_path, std::string language = "en",
                      bool use_gpu = true);
  ~WhisperStreamingAsr() override;

  WhisperStreamingAsr(const WhisperStreamingAsr&) = delete;
  WhisperStreamingAsr& operator=(const WhisperStreamingAsr&) = delete;

  // Loads the GGML model onto Metal GPU and spawns the background inference worker.
  // Returns empty string on success, or an error description on failure.
  [[nodiscard]] std::string start();
  void stop() noexcept;

  // Builds a technical `initial_prompt` from the active slide's hotwords & triggers.
  void set_slide_hotwords(std::span<const std::string> hotwords) override;

  // Non-blocking: appends 16 kHz mono float32 PCM samples to the rolling speech window.
  void push_audio(std::span<const float> pcm_16khz, std::int64_t now_ms) override;

  // Drains newly decoded partial/stable transcription snapshots from the worker thread.
  [[nodiscard]] std::vector<StreamingToken> poll_tokens() override;

  void reset() override;

  // Updates the dynamic room-noise voice onset threshold (clamped to [0.004, 0.06]).
  void set_voice_rms_threshold(float rms_threshold) noexcept;
  [[nodiscard]] float voice_rms_threshold() const noexcept;

  // Switches Whisper decoding language live ("en", "it") without restarting the model.
  void set_language(std::string_view lang_or_locale);
  [[nodiscard]] std::string language() const;

  // Cleanly unloads the active GGML model from RAM/Metal GPU (whisper_free) before loading
  // new_model_path with new_language, guaranteeing at most one model resident in memory.
  // Returns empty string on success, or an error description on failure.
  [[nodiscard]] std::string reload_model(std::filesystem::path new_model_path,
                                         std::string_view new_language);

  // Synchronous offline decode helper used in unit/replay verification suites.
  [[nodiscard]] std::string transcribe_buffer_sync(std::span<const float> pcm_16khz);

  // Returns true if text matches a known EN/IT Whisper silence hallucination.
  [[nodiscard]] static bool is_silence_hallucination(std::string_view text);

  [[nodiscard]] static bool is_backend_compiled() noexcept;
  [[nodiscard]] bool is_running() const noexcept;
  [[nodiscard]] const std::filesystem::path& model_path() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace deckavox::asr
