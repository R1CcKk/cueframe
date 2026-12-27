#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::audio {

struct AudioInputDeviceInfo {
  std::string uid;
  std::string name;
  bool is_default{false};
};

class IAudioCapture {
public:
  virtual ~IAudioCapture() = default;

  // Starts microphone capture into internal lock-free ring buffer. Returns empty string on success,
  // or a descriptive error message if audio hardware cannot be opened.
  [[nodiscard]] virtual std::string start() = 0;

  virtual void stop() noexcept = 0;

  // Non-blocking consumer pop of 16 kHz mono float32 PCM samples.
  [[nodiscard]] virtual std::size_t read_samples(std::span<float> dest) noexcept = 0;

  // Number of audio frames dropped if consumer fell behind ring-buffer capacity.
  [[nodiscard]] virtual std::size_t dropped_samples() const noexcept = 0;

  [[nodiscard]] virtual bool is_running() const noexcept = 0;

  [[nodiscard]] virtual std::string device_name() const { return "default"; }
};

#ifdef __APPLE__
// macOS CoreAudio (AudioToolbox AudioQueueNewInput) capture delivering 16 kHz mono float32
// directly into an SpscRingBuffer<float> with zero allocations/locks in the real-time callback.
class CoreAudioCapture final : public IAudioCapture {
public:
  explicit CoreAudioCapture(std::size_t ring_buffer_samples = 16000U * 5U,
                            std::uint32_t chunk_frames = 640U); // 40 ms chunks @ 16 kHz
  ~CoreAudioCapture() override;

  CoreAudioCapture(const CoreAudioCapture&) = delete;
  CoreAudioCapture& operator=(const CoreAudioCapture&) = delete;

  [[nodiscard]] static std::vector<AudioInputDeviceInfo> list_input_devices();

  [[nodiscard]] std::string start() override;
  void stop() noexcept override;
  // Switches input microphone live (empty UID = macOS system default). Returns empty on success.
  [[nodiscard]] std::string set_input_device_uid(std::string_view device_uid);
  // Consumer-thread watchdog: detects stalled/interrupted AudioQueue (e.g. Zoom/Meet call or
  // headset switch) and automatically re-opens the input stream. Returns true if recovered.
  [[nodiscard]] bool check_and_recover_if_stalled(std::int64_t now_ms);

  [[nodiscard]] std::size_t read_samples(std::span<float> dest) noexcept override;
  [[nodiscard]] std::size_t dropped_samples() const noexcept override;
  [[nodiscard]] bool is_running() const noexcept override;
  [[nodiscard]] std::string device_name() const override;
  [[nodiscard]] std::string active_device_uid() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
#endif

} // namespace deckavox::audio
