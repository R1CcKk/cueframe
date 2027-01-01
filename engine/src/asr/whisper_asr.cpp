#include "deckavox/asr/whisper_asr.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef DECKAVOX_HAS_WHISPER
#include <ggml-backend.h>
#include <whisper.h>
#endif

namespace deckavox::asr {

namespace {

constexpr std::size_t kSampleRateHz = 16000U;
constexpr std::size_t kMaxWindowSamples = kSampleRateHz * 4U; // 4.0 s rolling speech buffer
constexpr std::size_t kPreRollSamples = kSampleRateHz / 8U;   // 125 ms pre-roll to preserve first syllable
constexpr std::size_t kMinDecodeSamples = 4800U;              // 0.30 s minimum speech (catches short 1-word cues)
constexpr float kVoiceRmsThreshold = 0.008F;
constexpr int kMinConsecutiveVoiceChunks = 2;
constexpr std::int64_t kDecodeStepMs = 240;
constexpr std::int64_t kUtterancePauseMs = 460;

float compute_rms(std::span<const float> pcm) noexcept {
  if (pcm.empty()) {
    return 0.0F;
  }
  double sum_sq = 0.0;
  for (const float x : pcm) {
    sum_sq += static_cast<double>(x) * static_cast<double>(x);
  }
  return static_cast<float>(std::sqrt(sum_sq / static_cast<double>(pcm.size())));
}

// Peak 40 ms chunk RMS so trailing pause silence never dilutes a short spoken cue below threshold.
float compute_peak_chunk_rms(std::span<const float> pcm) noexcept {
  if (pcm.empty()) {
    return 0.0F;
  }
  constexpr std::size_t kFrame = 640U;
  float peak = 0.0F;
  for (std::size_t off = 0U; off < pcm.size(); off += kFrame) {
    const std::size_t n = std::min(kFrame, pcm.size() - off);
    peak = std::max(peak, compute_rms(pcm.subspan(off, n)));
  }
  return peak;
}

std::string normalize_whisper_lang(std::string_view locale_or_lang) {
  if (locale_or_lang.empty() || locale_or_lang == "auto" || locale_or_lang == "mixed") {
    return "auto";
  }
  const std::size_t dash = locale_or_lang.find_first_of("-_");
  const std::string_view prefix =
      (dash == std::string_view::npos) ? locale_or_lang : locale_or_lang.substr(0U, dash);
  std::string out;
  out.reserve(prefix.size());
  for (const char c : prefix) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out.empty() ? std::string("auto") : out;
}

// Strips bracketed non-speech artifacts ("[BLANK_AUDIO]", "(music)", "[silence]") and trims.
std::string sanitize_whisper_text(std::string_view raw) {
  std::string cleaned;
  cleaned.reserve(raw.size());
  int bracket_depth = 0;
  int paren_depth = 0;
  for (const char c : raw) {
    if (c == '[') {
      ++bracket_depth;
      continue;
    }
    if (c == ']') {
      if (bracket_depth > 0) {
        --bracket_depth;
      }
      continue;
    }
    if (c == '(') {
      ++paren_depth;
      continue;
    }
    if (c == ')') {
      if (paren_depth > 0) {
        --paren_depth;
      }
      continue;
    }
    if (bracket_depth == 0 && paren_depth == 0) {
      cleaned.push_back(c);
    }
  }

  // Collapse whitespace and trim edges.
  std::string out;
  out.reserve(cleaned.size());
  bool prev_space = true;
  for (const char c : cleaned) {
    if (std::isspace(static_cast<unsigned char>(c)) != 0) {
      if (!prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
    } else {
      out.push_back(c);
      prev_space = false;
    }
  }
  if (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

char fold_latin1_utf8(unsigned char b1) noexcept {
  if ((b1 >= 0x80U && b1 <= 0x85U) || (b1 >= 0xA0U && b1 <= 0xA5U)) return 'a';
  if ((b1 >= 0x88U && b1 <= 0x8BU) || (b1 >= 0xA8U && b1 <= 0xABU)) return 'e';
  if ((b1 >= 0x8CU && b1 <= 0x8FU) || (b1 >= 0xACU && b1 <= 0xAFU)) return 'i';
  if ((b1 >= 0x92U && b1 <= 0x96U) || (b1 >= 0xB2U && b1 <= 0xB6U)) return 'o';
  if ((b1 >= 0x99U && b1 <= 0x9CU) || (b1 >= 0xB9U && b1 <= 0xBCU)) return 'u';
  if (b1 == 0x87U || b1 == 0xA7U) return 'c';
  if (b1 == 0x91U || b1 == 0xB1U) return 'n';
  return '\0';
}

// Filters Whisper's well-known EN/IT YouTube-outro silence hallucinations ("Thank you.",
// "Thanks for watching.", "Grazie per la visione.", "Sottotitoli...") when they constitute
// the entire decoded utterance.
bool is_whisper_silence_hallucination(std::string_view text) {
  std::string norm;
  norm.reserve(text.size());
  bool prev_space = true;
  for (std::size_t i = 0U; i < text.size(); ++i) {
    const auto uc = static_cast<unsigned char>(text[i]);
    if (uc == 0xC3U && (i + 1U) < text.size()) {
      const char folded = fold_latin1_utf8(static_cast<unsigned char>(text[i + 1U]));
      if (folded != '\0') {
        norm.push_back(folded);
        prev_space = false;
        ++i;
        continue;
      }
    }
    if (std::isalnum(uc) != 0) {
      norm.push_back(static_cast<char>(std::tolower(uc)));
      prev_space = false;
    } else if (!prev_space) {
      norm.push_back(' ');
      prev_space = true;
    }
  }
  if (!norm.empty() && norm.back() == ' ') {
    norm.pop_back();
  }
  if (norm.empty()) {
    return true;
  }

  static constexpr std::string_view kHallucinations[] = {
      "thank you",
      "thank you very much",
      "thank you so much",
      "thanks",
      "thanks for watching",
      "thank you for watching",
      "thank you for listening",
      "you",
      "bye",
      "bye bye",
      "goodbye",
      "see you next time",
      "subscribe",
      "mbc",
      "grazie",
      "grazie mille",
      "grazie a tutti",
      "grazie per la visione",
      "grazie per aver guardato",
      "grazie per averci seguito",
      "grazie per l ascolto",
      "grazie dell ascolto",
      "grazie per l attenzione",
      "grazie dell attenzione",
      "arrivederci",
      "a presto",
      "alla prossima",
      "ci vediamo al prossimo video",
      "ci vediamo presto",
      "buona giornata",
      "iscriviti",
      "iscriviti al canale",
      "iscrivetevi",
      "iscrivetevi al canale",
      "metti mi piace",
      "musica",
      "applausi",
  };
  for (const std::string_view h : kHallucinations) {
    if (norm == h) {
      return true;
    }
  }
  if (norm.rfind("subtitles by", 0U) == 0U || norm.rfind("sottotitoli", 0U) == 0U) {
    return true;
  }
  return false;
}

#ifdef DECKAVOX_HAS_WHISPER
void silent_ggml_log(enum ggml_log_level /*level*/, const char* /*text*/,
                     void* /*user_data*/) noexcept {}
#endif

} // namespace

struct WhisperStreamingAsr::Impl {
  std::filesystem::path model_path;
  std::string language;
  bool use_gpu{true};

#ifdef DECKAVOX_HAS_WHISPER
  whisper_context* ctx{nullptr};
#endif

  std::atomic<bool> running{false};
  std::atomic<float> voice_rms_threshold{kVoiceRmsThreshold};
  std::mutex mtx;
  std::condition_variable cv;
  std::thread worker;

  std::vector<float> pre_roll;
  std::vector<float> audio_window;
  std::string prompt_text;
  std::string last_emitted_text;
  std::vector<StreamingToken> pending_tokens;

  std::int64_t latest_audio_ms{0};
  std::int64_t last_voice_ms{0};
  std::int64_t last_decode_ms{0};
  std::uint64_t reset_generation{0U};
  int voice_onset_streak{0};
  bool speech_active{false};
  bool dirty{false};

  Impl(std::filesystem::path mp, std::string lang, bool gpu)
      : model_path(std::move(mp)), language(normalize_whisper_lang(lang)), use_gpu(gpu) {
    pre_roll.reserve(kPreRollSamples + 1024U);
    audio_window.reserve(kMaxWindowSamples);
  }

#ifdef DECKAVOX_HAS_WHISPER
  std::string run_whisper_decode(std::span<const float> pcm, const std::string& prompt,
                                 const std::string& lang) const {
    if (ctx == nullptr || pcm.empty()) {
      return {};
    }
    whisper_full_params wparams = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    wparams.n_threads = 4;
    wparams.translate = false;
    wparams.no_context = true;
    wparams.no_timestamps = true;
    wparams.single_segment = true;
    wparams.print_special = false;
    wparams.print_progress = false;
    wparams.print_realtime = false;
    wparams.print_timestamps = false;
    wparams.suppress_blank = true;
    wparams.suppress_nst = true;
    wparams.temperature = 0.0F;
    wparams.logprob_thold = -1.0F;
    wparams.no_speech_thold = 0.60F;
    wparams.language = lang.c_str();
    wparams.detect_language = false;
    std::string effective_prompt;
    if (!prompt.empty()) {
      if (lang == "en") {
        effective_prompt = "Engineering presentation terms: " + prompt;
      } else if (lang == "it") {
        effective_prompt = "Termini della presentazione: " + prompt;
      } else {
        effective_prompt = prompt;
      }
      wparams.initial_prompt = effective_prompt.c_str();
      wparams.carry_initial_prompt = true;
    }

    if (whisper_full(ctx, wparams, pcm.data(), static_cast<int>(pcm.size())) != 0) {
      return {};
    }

    const int n_seg = whisper_full_n_segments(ctx);
    std::string combined;
    for (int s = 0; s < n_seg; ++s) {
      if (whisper_full_get_segment_no_speech_prob(ctx, s) > 0.72F) {
        continue;
      }
      const char* seg_txt = whisper_full_get_segment_text(ctx, s);
      if (seg_txt != nullptr) {
        combined.append(seg_txt);
      }
    }
    std::string cleaned = sanitize_whisper_text(combined);
    if (is_whisper_silence_hallucination(cleaned)) {
      return {};
    }
    return cleaned;
  }

  void worker_loop() {
    while (running.load(std::memory_order_acquire)) {
      std::vector<float> pcm_copy;
      std::string prompt_copy;
      std::string lang_copy;
      std::int64_t ts_copy = 0;
      std::uint64_t gen_copy = 0U;
      bool finalize_utterance = false;

      {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait_for(lock, std::chrono::milliseconds(80), [&]() {
          return !running.load(std::memory_order_acquire) || dirty;
        });
        if (!running.load(std::memory_order_acquire)) {
          break;
        }
        if (!speech_active || audio_window.size() < kMinDecodeSamples) {
          dirty = false;
          continue;
        }

        const std::int64_t silence_ms = latest_audio_ms - last_voice_ms;
        const bool pause_reached = (silence_ms >= kUtterancePauseMs);
        const bool step_ready = ((latest_audio_ms - last_decode_ms) >= kDecodeStepMs);

        if (!pause_reached && !step_ready) {
          dirty = false;
          continue;
        }

        pcm_copy = audio_window;
        prompt_copy = prompt_text;
        lang_copy = language;
        ts_copy = latest_audio_ms;
        gen_copy = reset_generation;
        finalize_utterance = pause_reached;
        last_decode_ms = latest_audio_ms;
        dirty = false;

        if (finalize_utterance) {
          audio_window.clear();
          speech_active = false;
        }
      }

      const float min_win_rms =
          std::max(0.004F, voice_rms_threshold.load(std::memory_order_relaxed) * 0.72F);
      if (compute_peak_chunk_rms(pcm_copy) < min_win_rms) {
        if (finalize_utterance) {
          std::lock_guard<std::mutex> lock(mtx);
          if (reset_generation == gen_copy) {
            last_emitted_text.clear();
          }
        }
        continue;
      }

      // Trim excess trailing silence beyond 120 ms on finalized utterances so Whisper does not
      // inflate no_speech_prob on short 1-2 word cues followed by the 460 ms pause window.
      if (finalize_utterance && pcm_copy.size() > kMinDecodeSamples) {
        constexpr std::size_t kFrame = 640U;
        constexpr std::size_t kTailPad = 1920U; // 120 ms @ 16 kHz
        std::size_t last_active_end = pcm_copy.size();
        for (std::size_t end = pcm_copy.size(); end >= kFrame; end -= kFrame) {
          if (compute_rms(std::span<const float>(pcm_copy.data() + (end - kFrame), kFrame)) >=
              min_win_rms * 0.65F) {
            last_active_end = end;
            break;
          }
        }
        const std::size_t trimmed_sz =
            std::max(kMinDecodeSamples, std::min(pcm_copy.size(), last_active_end + kTailPad));
        pcm_copy.resize(trimmed_sz);
      }

      std::string text = run_whisper_decode(pcm_copy, prompt_copy, lang_copy);
      if (!text.empty()) {
        std::lock_guard<std::mutex> lock(mtx);
        // Drop stale in-flight decode results if reset() or set_language() ran while decoding!
        if (reset_generation != gen_copy) {
          continue;
        }
        if (text != last_emitted_text || finalize_utterance) {
          last_emitted_text = finalize_utterance ? std::string() : text;
          pending_tokens.push_back(StreamingToken{
              .text = std::move(text),
              .alternatives = {},
              .timestamp_ms = ts_copy,
              .acoustic_confidence = 0.94F,
              .is_stable = finalize_utterance,
              .is_full_utterance_snapshot = true,
          });
        }
      } else if (finalize_utterance) {
        std::lock_guard<std::mutex> lock(mtx);
        if (reset_generation == gen_copy) {
          last_emitted_text.clear();
        }
      }
    }
  }
#endif
};

WhisperStreamingAsr::WhisperStreamingAsr(std::filesystem::path model_path, std::string language,
                                         bool use_gpu)
    : impl_(std::make_unique<Impl>(std::move(model_path), std::move(language), use_gpu)) {}

WhisperStreamingAsr::~WhisperStreamingAsr() { stop(); }

bool WhisperStreamingAsr::is_backend_compiled() noexcept {
#ifdef DECKAVOX_HAS_WHISPER
  return true;
#else
  return false;
#endif
}

std::string WhisperStreamingAsr::start() {
#ifndef DECKAVOX_HAS_WHISPER
  return "Whisper backend not compiled. Run scripts/setup_whisper_m2.sh and rebuild Deckavox.";
#else
  if (impl_->running.load(std::memory_order_acquire)) {
    return {};
  }
  if (!std::filesystem::exists(impl_->model_path)) {
    return "Whisper model file not found: " + impl_->model_path.string() +
           " (run scripts/setup_whisper_m2.sh to download ggml-base.bin)";
  }

  whisper_log_set(&silent_ggml_log, nullptr);
  ggml_log_set(&silent_ggml_log, nullptr);

  // Load dynamic GGML backends (Apple Metal GPU + M1..M5 CPU + Accelerate BLAS) once per process.
  // Search order: 1) DECKAVOX_GGML_BACKEND_DIR / bundled ../Frameworks, 2) default ggml paths,
  // 3) Homebrew fallback for local dev builds.
  static std::once_flag ggml_init_flag;
  std::call_once(ggml_init_flag, []() {
    if (ggml_backend_dev_count() > 0U) {
      // Static GGML build (GGML_BACKEND_DL=OFF): Metal/CPU/BLAS backends are already registered!
      return;
    }
    if (const char* env_dir = std::getenv("DECKAVOX_GGML_BACKEND_DIR");
        env_dir != nullptr && env_dir[0] != '\0' && std::filesystem::exists(env_dir)) {
      ggml_backend_load_all_from_path(env_dir);
    }
#ifdef __APPLE__
    if (ggml_backend_dev_count() == 0U) {
      uint32_t buf_sz = 0U;
      (void)_NSGetExecutablePath(nullptr, &buf_sz);
      if (buf_sz > 0U) {
        std::string exe_buf(buf_sz, '\0');
        if (_NSGetExecutablePath(exe_buf.data(), &buf_sz) == 0) {
          std::error_code ec;
          const auto exe_dir =
              std::filesystem::weakly_canonical(std::filesystem::path(exe_buf.c_str()), ec)
                  .parent_path();
          const auto fw_dir = exe_dir.parent_path() / "Frameworks";
          if (!ec && std::filesystem::exists(fw_dir)) {
            ggml_backend_load_all_from_path(fw_dir.c_str());
          }
        }
      }
    }
#endif
    if (ggml_backend_dev_count() == 0U) {
      ggml_backend_load_all();
    }
    if (ggml_backend_dev_count() == 0U &&
        std::filesystem::exists("/opt/homebrew/opt/ggml/libexec")) {
      ggml_backend_load_all_from_path("/opt/homebrew/opt/ggml/libexec");
    }
  });

  if (ggml_backend_dev_count() == 0U) {
    return "No GGML compute backend (Metal/CPU) could be loaded from app bundle";
  }

  whisper_context_params cparams = whisper_context_default_params();
  cparams.use_gpu = impl_->use_gpu;
  cparams.flash_attn = impl_->use_gpu;

  impl_->ctx = whisper_init_from_file_with_params(impl_->model_path.c_str(), cparams);
  if (impl_->ctx == nullptr) {
    return "Failed to initialize whisper_context from " + impl_->model_path.string();
  }

  impl_->running.store(true, std::memory_order_release);
  impl_->worker = std::thread([this]() { impl_->worker_loop(); });
  return {};
#endif
}

void WhisperStreamingAsr::stop() noexcept {
  if (!impl_) {
    return;
  }
  impl_->running.store(false, std::memory_order_release);
  impl_->cv.notify_all();
  if (impl_->worker.joinable()) {
    impl_->worker.join();
  }
#ifdef DECKAVOX_HAS_WHISPER
  if (impl_->ctx != nullptr) {
    whisper_free(impl_->ctx);
    impl_->ctx = nullptr;
  }
#endif
}

void WhisperStreamingAsr::set_slide_hotwords(std::span<const std::string> hotwords) {
  std::string prompt;
  std::size_t added = 0U;
  for (const std::string& hw : hotwords) {
    if (hw.empty() || prompt.size() > 320U) {
      continue;
    }
    if (added > 0U) {
      prompt += ", ";
    }
    prompt += hw;
    ++added;
  }
  if (added > 0U) {
    prompt.push_back('.');
  }
  std::lock_guard<std::mutex> lock(impl_->mtx);
  impl_->prompt_text = std::move(prompt);
}

void WhisperStreamingAsr::push_audio(std::span<const float> pcm_16khz, std::int64_t now_ms) {
  if (!impl_->running.load(std::memory_order_acquire) || pcm_16khz.empty()) {
    return;
  }
  const float rms = compute_rms(pcm_16khz);
  bool should_notify = false;
  {
    std::lock_guard<std::mutex> lock(impl_->mtx);
    impl_->latest_audio_ms = now_ms;
    const float onset_thresh = impl_->voice_rms_threshold.load(std::memory_order_relaxed);
    if (rms >= onset_thresh) {
      ++impl_->voice_onset_streak;
      impl_->last_voice_ms = now_ms;
      if (!impl_->speech_active && impl_->voice_onset_streak >= kMinConsecutiveVoiceChunks) {
        impl_->speech_active = true;
        // Prepend short pre-roll so the opening consonant of the utterance is never clipped.
        impl_->audio_window.insert(impl_->audio_window.end(), impl_->pre_roll.begin(),
                                   impl_->pre_roll.end());
        impl_->pre_roll.clear();
      }
    } else {
      impl_->voice_onset_streak = 0;
    }

    if (!impl_->speech_active) {
      impl_->pre_roll.insert(impl_->pre_roll.end(), pcm_16khz.begin(), pcm_16khz.end());
      if (impl_->pre_roll.size() > kPreRollSamples) {
        const std::size_t excess = impl_->pre_roll.size() - kPreRollSamples;
        impl_->pre_roll.erase(impl_->pre_roll.begin(),
                              impl_->pre_roll.begin() + static_cast<std::ptrdiff_t>(excess));
      }
    } else {
      impl_->audio_window.insert(impl_->audio_window.end(), pcm_16khz.begin(), pcm_16khz.end());
      if (impl_->audio_window.size() > kMaxWindowSamples) {
        const std::size_t excess = impl_->audio_window.size() - kMaxWindowSamples;
        impl_->audio_window.erase(impl_->audio_window.begin(),
                                  impl_->audio_window.begin() + static_cast<std::ptrdiff_t>(excess));
      }
      if ((now_ms - impl_->last_decode_ms) >= kDecodeStepMs ||
          (now_ms - impl_->last_voice_ms) >= kUtterancePauseMs) {
        impl_->dirty = true;
        should_notify = true;
      }
    }
  }
  if (should_notify) {
    impl_->cv.notify_one();
  }
}

std::vector<StreamingToken> WhisperStreamingAsr::poll_tokens() {
  std::lock_guard<std::mutex> lock(impl_->mtx);
  std::vector<StreamingToken> out;
  out.swap(impl_->pending_tokens);
  return out;
}

void WhisperStreamingAsr::reset() {
  std::lock_guard<std::mutex> lock(impl_->mtx);
  ++impl_->reset_generation;
  impl_->pre_roll.clear();
  impl_->audio_window.clear();
  impl_->pending_tokens.clear();
  impl_->last_emitted_text.clear();
  impl_->voice_onset_streak = 0;
  impl_->speech_active = false;
  impl_->dirty = false;
}

void WhisperStreamingAsr::set_voice_rms_threshold(float rms_threshold) noexcept {
  const float clamped = std::clamp(rms_threshold, 0.004F, 0.060F);
  impl_->voice_rms_threshold.store(clamped, std::memory_order_relaxed);
}

float WhisperStreamingAsr::voice_rms_threshold() const noexcept {
  return impl_->voice_rms_threshold.load(std::memory_order_relaxed);
}

void WhisperStreamingAsr::set_language(std::string_view lang_or_locale) {
  std::lock_guard<std::mutex> lock(impl_->mtx);
  ++impl_->reset_generation;
  impl_->language = normalize_whisper_lang(lang_or_locale);
}

std::string WhisperStreamingAsr::language() const {
  std::lock_guard<std::mutex> lock(impl_->mtx);
  return impl_->language;
}

std::string WhisperStreamingAsr::transcribe_buffer_sync(std::span<const float> pcm_16khz) {
#ifndef DECKAVOX_HAS_WHISPER
  (void)pcm_16khz;
  return {};
#else
  std::string prompt_copy;
  std::string lang_copy;
  {
    std::lock_guard<std::mutex> lock(impl_->mtx);
    prompt_copy = impl_->prompt_text;
    lang_copy = impl_->language;
  }
  return impl_->run_whisper_decode(pcm_16khz, prompt_copy, lang_copy);
#endif
}

bool WhisperStreamingAsr::is_silence_hallucination(std::string_view text) {
  return is_whisper_silence_hallucination(text);
}

std::string WhisperStreamingAsr::reload_model(std::filesystem::path new_model_path,
                                              std::string_view new_language) {
  const std::string norm_lang = normalize_whisper_lang(new_language);
  std::error_code ec;
  if (!std::filesystem::exists(new_model_path, ec)) {
    return "Whisper model file not found: " + new_model_path.string();
  }

  const bool was_running = is_running();
  if (was_running && new_model_path == impl_->model_path) {
    set_language(norm_lang);
    reset();
    return {};
  }

  const std::filesystem::path prev_path = impl_->model_path;
  const std::string prev_lang = impl_->language;

  // Strictly unload the active GGML model (whisper_free) BEFORE initializing the replacement
  // so an 8 GB Apple Silicon Mac never holds two Whisper models in unified memory at once.
  stop();
  {
    std::lock_guard<std::mutex> lock(impl_->mtx);
    ++impl_->reset_generation;
    impl_->pre_roll.clear();
    impl_->audio_window.clear();
    impl_->pending_tokens.clear();
    impl_->last_emitted_text.clear();
    impl_->voice_onset_streak = 0;
    impl_->speech_active = false;
    impl_->dirty = false;
    impl_->model_path = std::move(new_model_path);
    impl_->language = norm_lang;
  }

  const std::string err = start();
  if (!err.empty() && was_running && std::filesystem::exists(prev_path, ec)) {
    {
      std::lock_guard<std::mutex> lock(impl_->mtx);
      impl_->model_path = prev_path;
      impl_->language = prev_lang;
    }
    (void)start();
  }
  return err;
}

bool WhisperStreamingAsr::is_running() const noexcept {
  return impl_ && impl_->running.load(std::memory_order_acquire);
}

const std::filesystem::path& WhisperStreamingAsr::model_path() const noexcept {
  return impl_->model_path;
}

} // namespace deckavox::asr
