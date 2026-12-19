#include "cueframe/audio/audio_capture.hpp"

#ifdef __APPLE__

#include "cueframe/audio/spsc_ring_buffer.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <array>
#include <atomic>
#include <string>

namespace cueframe::audio {

namespace {

std::string query_default_input_device_name() {
  AudioDeviceID dev_id = kAudioObjectUnknown;
  UInt32 prop_size = sizeof(dev_id);
  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDefaultInputDevice,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0U, nullptr, &prop_size,
                                 &dev_id) != noErr ||
      dev_id == kAudioObjectUnknown) {
    return "macOS Default Input";
  }

  CFStringRef cf_name = nullptr;
  prop_size = sizeof(cf_name);
  AudioObjectPropertyAddress name_addr{
      kAudioObjectPropertyName,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  if (AudioObjectGetPropertyData(dev_id, &name_addr, 0U, nullptr, &prop_size, &cf_name) != noErr ||
      cf_name == nullptr) {
    return "macOS Default Input";
  }

  std::array<char, 256> buf{};
  const Boolean ok = CFStringGetCString(cf_name, buf.data(),
                                        static_cast<CFIndex>(buf.size()), kCFStringEncodingUTF8);
  CFRelease(cf_name);
  return (ok != 0) ? std::string(buf.data()) : std::string("macOS Default Input");
}

} // namespace

struct CoreAudioCapture::Impl {
  static constexpr std::size_t kNumBuffers = 3U;

  SpscRingBuffer<float> ring_buffer;
  std::uint32_t chunk_frames;
  AudioQueueRef queue{nullptr};
  std::array<AudioQueueBufferRef, kNumBuffers> buffers{};
  std::atomic<bool> running{false};
  std::atomic<std::size_t> dropped{0U};
  std::string active_device_name{"macOS Default Input"};

  Impl(std::size_t rb_capacity, std::uint32_t frames_per_chunk)
      : ring_buffer(rb_capacity), chunk_frames(frames_per_chunk) {}

  // Real-time CoreAudio callback (Thread 1): strictly noexcept, zero heap allocations, zero locks.
  static void input_callback(void* user_data, AudioQueueRef in_aq, AudioQueueBufferRef in_buf,
                             const AudioTimeStamp* /*start_time*/, UInt32 in_num_packets,
                             const AudioStreamPacketDescription* /*packet_desc*/) noexcept {
    auto* self = static_cast<Impl*>(user_data);
    if (!self->running.load(std::memory_order_acquire)) {
      return;
    }

    const std::size_t count = (in_num_packets > 0U)
                                  ? static_cast<std::size_t>(in_num_packets)
                                  : (static_cast<std::size_t>(in_buf->mAudioDataByteSize) /
                                     sizeof(float));
    if (count > 0U && in_buf->mAudioData != nullptr) {
      const auto* samples = static_cast<const float*>(in_buf->mAudioData);
      const std::size_t written = self->ring_buffer.push(std::span<const float>(samples, count));
      if (written < count) {
        self->dropped.fetch_add(count - written, std::memory_order_relaxed);
      }
    }

    (void)AudioQueueEnqueueBuffer(in_aq, in_buf, 0U, nullptr);
  }
};

CoreAudioCapture::CoreAudioCapture(std::size_t ring_buffer_samples, std::uint32_t chunk_frames)
    : impl_(std::make_unique<Impl>(ring_buffer_samples, chunk_frames)) {}

CoreAudioCapture::~CoreAudioCapture() { stop(); }

std::string CoreAudioCapture::start() {
  if (impl_->running.load(std::memory_order_acquire)) {
    return {};
  }

  AudioStreamBasicDescription fmt{};
  fmt.mSampleRate = 16000.0;
  fmt.mFormatID = kAudioFormatLinearPCM;
  fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  fmt.mFramesPerPacket = 1U;
  fmt.mChannelsPerFrame = 1U;
  fmt.mBitsPerChannel = 32U;
  fmt.mBytesPerPacket = sizeof(float);
  fmt.mBytesPerFrame = sizeof(float);

  OSStatus status = AudioQueueNewInput(&fmt, &Impl::input_callback, impl_.get(), nullptr,
                                       kCFRunLoopCommonModes, 0U, &impl_->queue);
  if (status != noErr || impl_->queue == nullptr) {
    return "AudioQueueNewInput failed (OSStatus=" + std::to_string(status) +
           "). Check macOS Microphone permissions for your Terminal.";
  }

  const UInt32 byte_size = impl_->chunk_frames * static_cast<UInt32>(sizeof(float));
  for (std::size_t i = 0U; i < Impl::kNumBuffers; ++i) {
    status = AudioQueueAllocateBuffer(impl_->queue, byte_size, &impl_->buffers[i]);
    if (status != noErr) {
      AudioQueueDispose(impl_->queue, true);
      impl_->queue = nullptr;
      return "AudioQueueAllocateBuffer failed (OSStatus=" + std::to_string(status) + ")";
    }
    status = AudioQueueEnqueueBuffer(impl_->queue, impl_->buffers[i], 0U, nullptr);
    if (status != noErr) {
      AudioQueueDispose(impl_->queue, true);
      impl_->queue = nullptr;
      return "AudioQueueEnqueueBuffer failed (OSStatus=" + std::to_string(status) + ")";
    }
  }

  impl_->active_device_name = query_default_input_device_name();
  impl_->running.store(true, std::memory_order_release);
  status = AudioQueueStart(impl_->queue, nullptr);
  if (status != noErr) {
    impl_->running.store(false, std::memory_order_release);
    AudioQueueDispose(impl_->queue, true);
    impl_->queue = nullptr;
    return "AudioQueueStart failed (OSStatus=" + std::to_string(status) +
           "). Grant Microphone access in System Settings -> Privacy & Security.";
  }

  return {};
}

void CoreAudioCapture::stop() noexcept {
  if (!impl_) {
    return;
  }
  impl_->running.store(false, std::memory_order_release);
  if (impl_->queue != nullptr) {
    (void)AudioQueueStop(impl_->queue, true);
    (void)AudioQueueDispose(impl_->queue, true);
    impl_->queue = nullptr;
  }
}

std::size_t CoreAudioCapture::read_samples(std::span<float> dest) noexcept {
  return impl_->ring_buffer.pop(dest);
}

std::size_t CoreAudioCapture::dropped_samples() const noexcept {
  return impl_->dropped.load(std::memory_order_relaxed);
}

bool CoreAudioCapture::is_running() const noexcept {
  return impl_->running.load(std::memory_order_acquire);
}

std::string CoreAudioCapture::device_name() const { return impl_->active_device_name; }

} // namespace cueframe::audio

#endif // __APPLE__
