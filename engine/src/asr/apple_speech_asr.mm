#include "deckavox/asr/apple_speech_asr.hpp"

#ifdef __APPLE__

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <Speech/Speech.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace deckavox::asr {

struct AppleSpeechAsr::Impl {
  std::string locale_id;
  bool require_on_device;
  std::atomic<bool> on_device_active{false};
  std::atomic<bool> running{false};
  std::atomic<bool> needs_session_restart{false};

  SFSpeechRecognizer* recognizer{nil};
  NSOperationQueue* callback_queue{nil};
  AVAudioFormat* audio_format{nil};
  SFSpeechAudioBufferRecognitionRequest* active_request{nil};
  SFSpeechRecognitionTask* active_task{nil};

  std::mutex mtx;
  std::vector<std::string> hotwords;
  std::vector<StreamingToken> pending_tokens;
  std::string last_emitted_text;

  Impl(std::string loc, bool on_dev)
      : locale_id(std::move(loc)), require_on_device(on_dev) {}

  void begin_recognition_session_locked() {
    teardown_session_locked();
    if (recognizer == nil || !recognizer.isAvailable) {
      return;
    }

    SFSpeechAudioBufferRecognitionRequest* req =
        [[SFSpeechAudioBufferRecognitionRequest alloc] init];
    req.shouldReportPartialResults = YES;

    if (recognizer.supportsOnDeviceRecognition) {
      req.requiresOnDeviceRecognition = require_on_device ? YES : NO;
      on_device_active.store(require_on_device, std::memory_order_release);
    } else {
      on_device_active.store(false, std::memory_order_release);
      if (require_on_device) {
        return;
      }
    }

    if (@available(macOS 13.0, *)) {
      req.addsPunctuation = NO;
    }

    if (!hotwords.empty()) {
      NSMutableArray<NSString*>* ctx =
          [NSMutableArray arrayWithCapacity:static_cast<NSUInteger>(hotwords.size())];
      for (const std::string& hw : hotwords) {
        NSString* ns = [NSString stringWithUTF8String:hw.c_str()];
        if (ns != nil) {
          [ctx addObject:ns];
        }
      }
      req.contextualStrings = ctx;
    }

    active_request = req;
    last_emitted_text.clear();

    Impl* raw_self = this;
    active_task = [recognizer
        recognitionTaskWithRequest:req
                     resultHandler:^(SFSpeechRecognitionResult* _Nullable result,
                                     NSError* _Nullable error) {
                       if (!raw_self->running.load(std::memory_order_acquire)) {
                         return;
                       }

                       if (result != nil) {
                         NSString* ns_txt = result.bestTranscription.formattedString;
                         const char* c_str = (ns_txt != nil) ? [ns_txt UTF8String] : "";
                         std::string text = (c_str != nullptr) ? std::string(c_str) : std::string();
                         const bool is_final = (result.isFinal == YES);

                         float avg_conf = 0.9F;
                         NSArray<SFTranscriptionSegment*>* segs = result.bestTranscription.segments;
                         std::vector<std::string> alt_phrases;

                         // 1. Collect N-best whole-utterance alternative transcriptions from Apple ASR.
                         NSArray<SFTranscription*>* all_trans = result.transcriptions;
                         if (all_trans != nil && all_trans.count > 1U) {
                           const NSUInteger max_t = std::min<NSUInteger>(all_trans.count, 4U);
                           for (NSUInteger ti = 1U; ti < max_t; ++ti) {
                             NSString* alt_ns = all_trans[ti].formattedString;
                             const char* alt_c = (alt_ns != nil) ? [alt_ns UTF8String] : nullptr;
                             if (alt_c != nullptr && alt_c[0] != '\0') {
                               alt_phrases.emplace_back(alt_c);
                             }
                           }
                         }

                         // 2. Reconstruct acoustic segment-level alternativeSubstrings over recent words
                         //    (often holds the true technical term before Siri's LM substituted it).
                         if (segs != nil && segs.count > 0U) {
                           SFTranscriptionSegment* last_seg = segs.lastObject;
                           if (last_seg.confidence > 0.0F) {
                             avg_conf = last_seg.confidence;
                           }
                           const NSUInteger n_segs = segs.count;
                           const NSUInteger start_s = (n_segs > 6U) ? (n_segs - 6U) : 0U;
                           bool has_seg_alt = false;
                           std::string seg_alt_window;
                           for (NSUInteger si = start_s; si < n_segs; ++si) {
                             SFTranscriptionSegment* s = segs[si];
                             NSString* chosen = s.substring;
                             if (s.alternativeSubstrings != nil &&
                                 s.alternativeSubstrings.count > 0U) {
                               chosen = s.alternativeSubstrings.firstObject;
                               has_seg_alt = true;
                             }
                             const char* sc = (chosen != nil) ? [chosen UTF8String] : nullptr;
                             if (sc != nullptr && sc[0] != '\0') {
                               if (!seg_alt_window.empty()) {
                                 seg_alt_window.push_back(' ');
                               }
                               seg_alt_window.append(sc);
                             }
                           }
                           if (has_seg_alt && !seg_alt_window.empty()) {
                             alt_phrases.push_back(std::move(seg_alt_window));
                           }
                         }

                         {
                           std::lock_guard<std::mutex> lock(raw_self->mtx);
                           if (text != raw_self->last_emitted_text || is_final) {
                             raw_self->last_emitted_text = text;
                             raw_self->pending_tokens.push_back(StreamingToken{
                                 .text = std::move(text),
                                 .alternatives = std::move(alt_phrases),
                                 .timestamp_ms = 0,
                                 .acoustic_confidence = avg_conf,
                                 .is_stable = is_final,
                                 .is_full_utterance_snapshot = true,
                             });
                           }
                         }

                         if (is_final) {
                           raw_self->needs_session_restart.store(true, std::memory_order_release);
                         }
                       }

                       if (error != nil) {
                         raw_self->needs_session_restart.store(true, std::memory_order_release);
                       }
                     }];
  }

  void teardown_session_locked() {
    if (active_request != nil) {
      [active_request endAudio];
      active_request = nil;
    }
    if (active_task != nil) {
      [active_task cancel];
      active_task = nil;
    }
  }
};

AppleSpeechAsr::AppleSpeechAsr(std::string locale_id, bool require_on_device)
    : impl_(std::make_unique<Impl>(std::move(locale_id), require_on_device)) {}

AppleSpeechAsr::~AppleSpeechAsr() { stop(); }

std::string AppleSpeechAsr::start() {
  @autoreleasepool {
    SFSpeechRecognizerAuthorizationStatus auth = [SFSpeechRecognizer authorizationStatus];
    if (auth == SFSpeechRecognizerAuthorizationStatusNotDetermined) {
      dispatch_semaphore_t sem = dispatch_semaphore_create(0);
      __block SFSpeechRecognizerAuthorizationStatus resolved = auth;
      [SFSpeechRecognizer requestAuthorization:^(SFSpeechRecognizerAuthorizationStatus st) {
        resolved = st;
        dispatch_semaphore_signal(sem);
      }];
      (void)dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 15LL * NSEC_PER_SEC));
      auth = resolved;
    }

    if (auth != SFSpeechRecognizerAuthorizationStatusAuthorized) {
      return "Speech Recognition permission not granted. Allow Speech Recognition for Terminal in "
             "macOS System Settings -> Privacy & Security.";
    }

    NSString* ns_loc = [NSString stringWithUTF8String:impl_->locale_id.c_str()];
    NSLocale* locale = [[NSLocale alloc] initWithLocaleIdentifier:ns_loc];
    impl_->recognizer = [[SFSpeechRecognizer alloc] initWithLocale:locale];

    if (impl_->recognizer == nil || !impl_->recognizer.isAvailable) {
      return "SFSpeechRecognizer unavailable for locale '" + impl_->locale_id + "'.";
    }

    // Critical for CLI processes without NSApplication main RunLoop:
    // SFSpeechRecognizer defaults to [NSOperationQueue mainQueue], which never drains in a pure
    // C++ main() loop. Assign a dedicated background serial NSOperationQueue so partial word
    // callbacks fire immediately.
    impl_->callback_queue = [[NSOperationQueue alloc] init];
    impl_->callback_queue.name = @"dev.deckavox.speech.callbacks";
    impl_->callback_queue.maxConcurrentOperationCount = 1;
    impl_->callback_queue.qualityOfService = NSQualityOfServiceUserInteractive;
    impl_->recognizer.queue = impl_->callback_queue;

    if (impl_->require_on_device && !impl_->recognizer.supportsOnDeviceRecognition) {
      return "On-device offline speech model for '" + impl_->locale_id +
             "' is not downloaded yet in macOS Settings -> Keyboard -> Dictation Languages.";
    }

    impl_->audio_format = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatFloat32
                                                           sampleRate:16000.0
                                                             channels:1
                                                          interleaved:NO];
    if (impl_->audio_format == nil) {
      return "Failed to initialize 16 kHz mono float32 AVAudioFormat.";
    }

    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->running.store(true, std::memory_order_release);
    impl_->needs_session_restart.store(false, std::memory_order_release);
    impl_->begin_recognition_session_locked();
    return {};
  }
}

void AppleSpeechAsr::stop() noexcept {
  if (!impl_) {
    return;
  }
  @autoreleasepool {
    impl_->running.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->teardown_session_locked();
  }
}

std::string AppleSpeechAsr::set_language(std::string_view lang) {
  if (!impl_) {
    return "Apple Speech engine is not initialized.";
  }
  @autoreleasepool {
    std::string target_locale;
    if (lang == "it" || lang == "it-IT" || lang == "it_IT") {
      target_locale = "it-IT";
    } else if (lang == "en" || lang == "en-US" || lang == "en_US") {
      target_locale = "en-US";
    } else if (lang.empty() || lang == "auto") {
      NSString* cur = [[NSLocale currentLocale] localeIdentifier];
      target_locale = (cur != nil && cur.length > 0) ? std::string([cur UTF8String]) : "en-US";
    } else {
      target_locale = std::string(lang);
    }

    NSString* ns_loc = [NSString stringWithUTF8String:target_locale.c_str()];
    NSLocale* locale = [[NSLocale alloc] initWithLocaleIdentifier:ns_loc];
    SFSpeechRecognizer* next_rec = [[SFSpeechRecognizer alloc] initWithLocale:locale];
    if (next_rec == nil || !next_rec.isAvailable) {
      return "Apple Speech recognizer unavailable for locale '" + target_locale + "'.";
    }
    if (impl_->require_on_device && !next_rec.supportsOnDeviceRecognition) {
      return "Offline Apple Speech model for '" + target_locale +
             "' is not installed (System Settings -> Keyboard -> Dictation Languages).";
    }

    std::lock_guard<std::mutex> lock(impl_->mtx);
    if (impl_->callback_queue != nil) {
      next_rec.queue = impl_->callback_queue;
    }
    impl_->teardown_session_locked();
    impl_->locale_id = target_locale;
    impl_->recognizer = next_rec;
    impl_->pending_tokens.clear();
    impl_->last_emitted_text.clear();
    if (impl_->running.load(std::memory_order_acquire)) {
      impl_->begin_recognition_session_locked();
    }
    return {};
  }
}

std::string AppleSpeechAsr::locale_id() const {
  if (!impl_) {
    return {};
  }
  std::lock_guard<std::mutex> lock(impl_->mtx);
  return impl_->locale_id;
}

void AppleSpeechAsr::set_slide_hotwords(std::span<const std::string> hotwords) {
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->hotwords.assign(hotwords.begin(), hotwords.end());
    if (impl_->running.load(std::memory_order_acquire)) {
      impl_->begin_recognition_session_locked();
    }
  }
}

void AppleSpeechAsr::push_audio(std::span<const float> pcm_16khz, std::int64_t /*now_ms*/) {
  if (pcm_16khz.empty() || !impl_->running.load(std::memory_order_acquire)) {
    return;
  }

  @autoreleasepool {
    SFSpeechAudioBufferRecognitionRequest* req = nil;
    {
      std::lock_guard<std::mutex> lock(impl_->mtx);
      if (impl_->needs_session_restart.exchange(false, std::memory_order_acq_rel)) {
        impl_->begin_recognition_session_locked();
      }
      req = impl_->active_request;
    }

    if (req == nil || impl_->audio_format == nil) {
      return;
    }

    const auto frames = static_cast<AVAudioFrameCount>(pcm_16khz.size());
    AVAudioPCMBuffer* pcm_buf = [[AVAudioPCMBuffer alloc] initWithPCMFormat:impl_->audio_format
                                                              frameCapacity:frames];
    if (pcm_buf == nil || pcm_buf.floatChannelData == nullptr ||
        pcm_buf.floatChannelData[0] == nullptr) {
      return;
    }

    pcm_buf.frameLength = frames;
    std::memcpy(pcm_buf.floatChannelData[0], pcm_16khz.data(),
                pcm_16khz.size() * sizeof(float));
    [req appendAudioPCMBuffer:pcm_buf];
  }
}

std::vector<StreamingToken> AppleSpeechAsr::poll_tokens() {
  std::lock_guard<std::mutex> lock(impl_->mtx);
  std::vector<StreamingToken> out;
  out.swap(impl_->pending_tokens);
  return out;
}

void AppleSpeechAsr::reset() {
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->pending_tokens.clear();
    impl_->last_emitted_text.clear();
    if (impl_->running.load(std::memory_order_acquire)) {
      impl_->begin_recognition_session_locked();
    }
  }
}

bool AppleSpeechAsr::is_on_device_active() const noexcept {
  return impl_->on_device_active.load(std::memory_order_acquire);
}

} // namespace deckavox::asr

#endif // __APPLE__
