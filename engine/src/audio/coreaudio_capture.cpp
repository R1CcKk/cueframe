#include "cueframe/audio/audio_capture.hpp"

#ifdef __APPLE__

#include "cueframe/audio/spsc_ring_buffer.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <array>
#include <atomic>
#include <cstdlib>
#include <string>
#include <vector>

namespace cueframe::audio {

namespace {

std::string cfstring_to_utf8(CFStringRef cf) {
  if (cf == nullptr) {
    return {};
  }
  std::array<char, 256> buf{};
  if (CFStringGetCString(cf, buf.data(), static_cast<CFIndex>(buf.size()), kCFStringEncodingUTF8) !=
      0) {
    return std::string(buf.data());
  }
  return {};
}

std::string query_device_string_prop(AudioDeviceID dev_id, AudioObjectPropertySelector sel) {
  CFStringRef cf_val = nullptr;
  UInt32 prop_size = sizeof(cf_val);
  AudioObjectPropertyAddress addr{
      sel,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  if (AudioObjectGetPropertyData(dev_id, &addr, 0U, nullptr, &prop_size, &cf_val) != noErr ||
      cf_val == nullptr) {
    return {};
  }
  std::string out = cfstring_to_utf8(cf_val);
  CFRelease(cf_val);
  return out;
}

bool device_has_input_channels(AudioDeviceID dev_id) {
  AudioObjectPropertyAddress addr{
      kAudioDevicePropertyStreamConfiguration,
      kAudioDevicePropertyScopeInput,
      kAudioObjectPropertyElementMain,
  };
  UInt32 prop_size = 0U;
  if (AudioObjectGetPropertyDataSize(dev_id, &addr, 0U, nullptr, &prop_size) != noErr ||
      prop_size < sizeof(AudioBufferList)) {
    return false;
  }
  std::vector<std::uint8_t> raw(prop_size, 0U);
  auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(dev_id, &addr, 0U, nullptr, &prop_size, abl) != noErr) {
    return false;
  }
  UInt32 total_ch = 0U;
  for (UInt32 i = 0U; i < abl->mNumberBuffers; ++i) {
    total_ch += abl->mBuffers[i].mNumberChannels;
  }
  return total_ch > 0U;
}

AudioDeviceID query_default_input_device_id() {
  AudioDeviceID dev_id = kAudioObjectUnknown;
  UInt32 prop_size = sizeof(dev_id);
  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDefaultInputDevice,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0U, nullptr, &prop_size,
                                 &dev_id) != noErr) {
    return kAudioObjectUnknown;
  }
  return dev_id;
}

std::string query_default_input_device_name() {
  const AudioDeviceID dev_id = query_default_input_device_id();
  if (dev_id == kAudioObjectUnknown) {
    return "macOS Default Input";
  }
  const std::string name = query_device_string_prop(dev_id, kAudioObjectPropertyName);
  return name.empty() ? std::string("macOS Default Input") : name;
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
  std::atomic<std::uint64_t> callback_count{0U};
  std::uint64_t last_seen_callbacks{0U};
  std::int64_t last_progress_ms{0};
  std::int64_t last_recover_ms{0};
  std::string requested_device_uid;
  std::string active_device_uid;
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
    self->callback_count.fetch_add(1U, std::memory_order_relaxed);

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

std::vector<AudioInputDeviceInfo> CoreAudioCapture::list_input_devices() {
  std::vector<AudioInputDeviceInfo> out;
  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDevices,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  UInt32 prop_size = 0U;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0U, nullptr, &prop_size) !=
          noErr ||
      prop_size < sizeof(AudioDeviceID)) {
    return out;
  }

  const std::size_t count = prop_size / sizeof(AudioDeviceID);
  std::vector<AudioDeviceID> dev_ids(count, kAudioObjectUnknown);
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0U, nullptr, &prop_size,
                                 dev_ids.data()) != noErr) {
    return out;
  }

  const AudioDeviceID def_id = query_default_input_device_id();
  for (const AudioDeviceID id : dev_ids) {
    if (id == kAudioObjectUnknown || !device_has_input_channels(id)) {
      continue;
    }
    const std::string uid = query_device_string_prop(id, kAudioDevicePropertyDeviceUID);
    const std::string name = query_device_string_prop(id, kAudioObjectPropertyName);
    if (uid.empty() || name.empty()) {
      continue;
    }
    out.push_back(AudioInputDeviceInfo{
        .uid = uid,
        .name = name,
        .is_default = (id == def_id),
    });
  }
  return out;
}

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

  std::string chosen_name = query_default_input_device_name();
  std::string chosen_uid;
  const AudioDeviceID def_id = query_default_input_device_id();
  if (def_id != kAudioObjectUnknown) {
    chosen_uid = query_device_string_prop(def_id, kAudioDevicePropertyDeviceUID);
  }

  if (!impl_->requested_device_uid.empty()) {
    CFStringRef cf_uid = CFStringCreateWithCString(
        kCFAllocatorDefault, impl_->requested_device_uid.c_str(), kCFStringEncodingUTF8);
    if (cf_uid != nullptr) {
      const OSStatus set_st = AudioQueueSetProperty(impl_->queue, kAudioQueueProperty_CurrentDevice,
                                                    &cf_uid, sizeof(cf_uid));
      CFRelease(cf_uid);
      if (set_st == noErr) {
        chosen_uid = impl_->requested_device_uid;
        for (const auto& d : list_input_devices()) {
          if (d.uid == chosen_uid) {
            chosen_name = d.name;
            break;
          }
        }
      }
    }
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

  impl_->active_device_name = std::move(chosen_name);
  impl_->active_device_uid = std::move(chosen_uid);
  impl_->callback_count.store(0U, std::memory_order_relaxed);
  impl_->last_seen_callbacks = 0U;
  impl_->last_progress_ms = 0;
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

std::string CoreAudioCapture::set_input_device_uid(std::string_view device_uid) {
  const bool was_running = is_running();
  const std::string prev_uid = impl_->requested_device_uid;
  if (was_running) {
    stop();
  }
  impl_->requested_device_uid = std::string(device_uid);
  if (!was_running) {
    return {};
  }
  std::string err = start();
  if (!err.empty() && !impl_->requested_device_uid.empty()) {
    // Fallback cleanly to previous/default device if requested device failed to open.
    impl_->requested_device_uid = prev_uid;
    (void)start();
  }
  return err;
}

bool CoreAudioCapture::check_and_recover_if_stalled(std::int64_t now_ms) {
  if (!is_running() || impl_->queue == nullptr) {
    return false;
  }
  const std::uint64_t cb = impl_->callback_count.load(std::memory_order_relaxed);
  if (impl_->last_progress_ms == 0 || cb != impl_->last_seen_callbacks) {
    impl_->last_seen_callbacks = cb;
    impl_->last_progress_ms = now_ms;
    return false;
  }

  UInt32 aq_running = 1U;
  UInt32 prop_size = sizeof(aq_running);
  (void)AudioQueueGetProperty(impl_->queue, kAudioQueueProperty_IsRunning, &aq_running, &prop_size);
  const bool stalled = (aq_running == 0U) || ((now_ms - impl_->last_progress_ms) >= 2200);
  if (!stalled || (now_ms - impl_->last_recover_ms) < 3000) {
    return false;
  }

  impl_->last_recover_ms = now_ms;
  stop();
  const std::string err = start();
  impl_->last_progress_ms = now_ms;
  impl_->last_seen_callbacks = impl_->callback_count.load(std::memory_order_relaxed);
  return err.empty();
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

std::string CoreAudioCapture::active_device_uid() const { return impl_->active_device_uid; }

} // namespace cueframe::audio

#endif // __APPLE__
