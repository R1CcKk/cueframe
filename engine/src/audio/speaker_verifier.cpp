#include "deckavox/audio/speaker_verifier.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace deckavox::audio {

namespace {

constexpr std::size_t kSampleRate = 16000U;
constexpr std::size_t kFrameLen = 400U; // 25 ms
constexpr std::size_t kFrameHop = 160U; // 10 ms
constexpr std::size_t kMaxLiveFrames = 220U;
constexpr float kMinVoicedRms = 0.008F;
constexpr float kMaxVoicedZcr = 0.42F;

float hz_to_mel(float hz) noexcept {
  return 2595.0F * std::log10(1.0F + hz / 700.0F);
}

float mel_to_hz(float mel) noexcept {
  return 700.0F * (std::pow(10.0F, mel / 2595.0F) - 1.0F);
}

// In-place iterative Cooley-Tukey radix-2 FFT (N = 512).
void fft_512(std::array<float, 512>& re, std::array<float, 512>& im,
             const std::array<float, 256>& cos_tw, const std::array<float, 256>& sin_tw) noexcept {
  constexpr std::size_t N = 512U;
  for (std::size_t i = 1U, j = 0U; i < N; ++i) {
    std::size_t bit = N >> 1U;
    for (; (j & bit) != 0U; bit >>= 1U) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
  }
  for (std::size_t len = 2U; len <= N; len <<= 1U) {
    const std::size_t half = len >> 1U;
    const std::size_t step = N / len;
    for (std::size_t i = 0U; i < N; i += len) {
      for (std::size_t j = 0U; j < half; ++j) {
        const std::size_t tw = j * step;
        const float wr = cos_tw[tw];
        const float wi = sin_tw[tw];
        const float u_r = re[i + j];
        const float u_i = im[i + j];
        const float v_r = re[i + j + half] * wr - im[i + j + half] * wi;
        const float v_i = re[i + j + half] * wi + im[i + j + half] * wr;
        re[i + j] = u_r + v_r;
        im[i + j] = u_i + v_i;
        re[i + j + half] = u_r - v_r;
        im[i + j + half] = u_i - v_i;
      }
    }
  }
}

// Estimates normalized fundamental pitch F0 in [0, 1] for 70-355 Hz vocal band via autocorrelation.
float estimate_pitch_f0_norm(std::span<const float> frame) noexcept {
  // Lag range for 16 kHz: 355 Hz -> 45 samples, 70 Hz -> 228 samples
  constexpr std::size_t kMinLag = 45U;
  constexpr std::size_t kMaxLag = 228U;
  if (frame.size() <= kMaxLag) {
    return 0.0F;
  }
  double zero_lag = 0.0;
  for (const float x : frame) {
    zero_lag += static_cast<double>(x) * static_cast<double>(x);
  }
  if (zero_lag < 1e-8) {
    return 0.0F;
  }
  double best_corr = 0.0;
  std::size_t best_lag = kMinLag;
  for (std::size_t lag = kMinLag; lag <= kMaxLag; ++lag) {
    double sum = 0.0;
    const std::size_t limit = frame.size() - lag;
    for (std::size_t i = 0U; i < limit; ++i) {
      sum += static_cast<double>(frame[i]) * static_cast<double>(frame[i + lag]);
    }
    if (sum > best_corr) {
      best_corr = sum;
      best_lag = lag;
    }
  }
  if (best_corr / zero_lag < 0.25) {
    return 0.0F;
  }
  const float f0_hz = static_cast<float>(kSampleRate) / static_cast<float>(best_lag);
  return std::clamp((f0_hz - 70.0F) / (355.0F - 70.0F), 0.0F, 1.0F);
}

} // namespace

SpeakerVerifier::SpeakerVerifier() {
  constexpr float kPi = std::numbers::pi_v<float>;
  for (std::size_t n = 0U; n < kFrameLen; ++n) {
    bank_.hamming[n] =
        0.54F - 0.46F * std::cos(2.0F * kPi * static_cast<float>(n) / static_cast<float>(kFrameLen - 1U));
  }
  for (std::size_t k = 0U; k < MelBank::kFftSize / 2U; ++k) {
    const float angle = -2.0F * kPi * static_cast<float>(k) / static_cast<float>(MelBank::kFftSize);
    bank_.cos_twiddle[k] = std::cos(angle);
    bank_.sin_twiddle[k] = std::sin(angle);
  }

  // 26 triangular Mel filterbanks spanning 80 Hz .. 7600 Hz
  const float mel_lo = hz_to_mel(80.0F);
  const float mel_hi = hz_to_mel(7600.0F);
  std::array<std::size_t, MelBank::kNumFilters + 2U> bin_pts{};
  for (std::size_t m = 0U; m < bin_pts.size(); ++m) {
    const float frac = static_cast<float>(m) / static_cast<float>(MelBank::kNumFilters + 1U);
    const float hz = mel_to_hz(mel_lo + frac * (mel_hi - mel_lo));
    const float raw_bin = std::floor(static_cast<float>(MelBank::kFftSize + 1U) * hz /
                                     static_cast<float>(kSampleRate));
    bin_pts[m] = static_cast<std::size_t>(
        std::clamp(static_cast<int>(raw_bin), 0, static_cast<int>(MelBank::kNumBins - 1U)));
  }

  for (std::size_t m = 0U; m < MelBank::kNumFilters; ++m) {
    bank_.filter_weights[m].fill(0.0F);
    const std::size_t left = bin_pts[m];
    const std::size_t center = bin_pts[m + 1U];
    const std::size_t right = bin_pts[m + 2U];
    for (std::size_t k = left; k < center; ++k) {
      if (center > left) {
        bank_.filter_weights[m][k] =
            static_cast<float>(k - left) / static_cast<float>(center - left);
      }
    }
    for (std::size_t k = center; k <= right && k < MelBank::kNumBins; ++k) {
      if (right > center) {
        bank_.filter_weights[m][k] =
            static_cast<float>(right - k) / static_cast<float>(right - center);
      }
    }
  }

  // Orthonormal DCT-II matrix for c1..c13 (skipping c0 energy for microphone-distance invariance)
  const float scale = std::sqrt(2.0F / static_cast<float>(MelBank::kNumFilters));
  for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
    const float k_idx = static_cast<float>(c + 1U);
    for (std::size_t m = 0U; m < MelBank::kNumFilters; ++m) {
      bank_.dct_matrix[c][m] =
          scale * std::cos(kPi * k_idx * (static_cast<float>(m) + 0.5F) /
                           static_cast<float>(MelBank::kNumFilters));
    }
  }
}

void SpeakerVerifier::extract_voiced_frames(std::span<const float> pcm_16khz,
                                            std::vector<FrameFeatures>& out_frames) const {
  if (pcm_16khz.size() < kFrameLen) {
    return;
  }
  std::array<float, MelBank::kFftSize> re{};
  std::array<float, MelBank::kFftSize> im{};
  std::array<float, MelBank::kNumFilters> log_mel{};

  for (std::size_t start = 0U; start + kFrameLen <= pcm_16khz.size(); start += kFrameHop) {
    const auto frame = pcm_16khz.subspan(start, kFrameLen);

    double sq_sum = 0.0;
    std::size_t zc = 0U;
    for (std::size_t i = 0U; i < kFrameLen; ++i) {
      const float x = frame[i];
      sq_sum += static_cast<double>(x) * static_cast<double>(x);
      if (i > 0U && ((frame[i - 1U] >= 0.0F && x < 0.0F) || (frame[i - 1U] < 0.0F && x >= 0.0F))) {
        ++zc;
      }
    }
    const float rms = static_cast<float>(std::sqrt(sq_sum / static_cast<double>(kFrameLen)));
    const float zcr = static_cast<float>(zc) / static_cast<float>(kFrameLen);
    if (rms < kMinVoicedRms || zcr > kMaxVoicedZcr) {
      continue;
    }

    re.fill(0.0F);
    im.fill(0.0F);
    // Normalize each voiced frame to unit RMS so MFCCs are strictly gain/distance-invariant!
    const float inv_rms = 1.0F / rms;
    re[0] = (frame[0] * inv_rms) * bank_.hamming[0];
    for (std::size_t i = 1U; i < kFrameLen; ++i) {
      re[i] = ((frame[i] - 0.97F * frame[i - 1U]) * inv_rms) * bank_.hamming[i];
    }
    fft_512(re, im, bank_.cos_twiddle, bank_.sin_twiddle);

    std::array<double, MelBank::kNumFilters> mel_energies{};
    double max_mel_e = 1e-9;
    for (std::size_t m = 0U; m < MelBank::kNumFilters; ++m) {
      double e = 0.0;
      const auto& w = bank_.filter_weights[m];
      for (std::size_t k = 0U; k < MelBank::kNumBins; ++k) {
        if (w[k] > 0.0F) {
          const double p = static_cast<double>(re[k]) * static_cast<double>(re[k]) +
                           static_cast<double>(im[k]) * static_cast<double>(im[k]);
          e += p * static_cast<double>(w[k]);
        }
      }
      mel_energies[m] = e;
      if (e > max_mel_e) {
        max_mel_e = e;
      }
    }
    // Dynamic -45 dB spectral floor prevents empty/band-limited bins from creating -23 log cliffs.
    const double floor_e = max_mel_e * 3.16e-5;
    for (std::size_t m = 0U; m < MelBank::kNumFilters; ++m) {
      log_mel[m] = static_cast<float>(std::log(std::max(mel_energies[m], floor_e)));
    }

    FrameFeatures feat;
    for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
      double acc = 0.0;
      for (std::size_t m = 0U; m < MelBank::kNumFilters; ++m) {
        acc += static_cast<double>(bank_.dct_matrix[c][m]) * static_cast<double>(log_mel[m]);
      }
      feat.mfcc[c] = static_cast<float>(acc);
    }
    feat.f0_norm = estimate_pitch_f0_norm(frame);
    out_frames.push_back(feat);
  }
}

std::vector<float> SpeakerVerifier::pool_frames_to_embedding(
    const std::vector<FrameFeatures>& frames) const {
  if (frames.size() < 4U) {
    return {};
  }
  const double inv_n = 1.0 / static_cast<double>(frames.size());
  std::array<double, MelBank::kNumMfcc> mean{};
  for (const auto& f : frames) {
    for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
      mean[c] += static_cast<double>(f.mfcc[c]);
    }
  }
  for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
    mean[c] *= inv_n;
  }

  std::array<double, MelBank::kNumMfcc> var{};
  for (const auto& f : frames) {
    for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
      const double d = static_cast<double>(f.mfcc[c]) - mean[c];
      var[c] += d * d;
    }
  }

  std::array<double, MelBank::kNumMfcc> delta_abs{};
  for (std::size_t t = 1U; t + 1U < frames.size(); ++t) {
    for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
      delta_abs[c] += std::abs(static_cast<double>(frames[t + 1U].mfcc[c]) -
                               static_cast<double>(frames[t - 1U].mfcc[c])) *
                      0.5;
    }
  }
  const double inv_d = 1.0 / static_cast<double>(std::max<std::size_t>(1U, frames.size() - 2U));

  std::vector<float> pitches;
  pitches.reserve(frames.size());
  for (const auto& f : frames) {
    if (f.f0_norm > 0.01F) {
      pitches.push_back(f.f0_norm);
    }
  }
  float f0_med = 0.0F;
  float f0_iqr = 0.0F;
  if (!pitches.empty()) {
    std::sort(pitches.begin(), pitches.end());
    f0_med = pitches[pitches.size() / 2U];
    const float q1 = pitches[pitches.size() / 4U];
    const float q3 = pitches[(pitches.size() * 3U) / 4U];
    f0_iqr = std::max(0.0F, q3 - q1);
  }

  std::vector<float> emb(kVoiceprintDim, 0.0F);
  for (std::size_t c = 0U; c < MelBank::kNumMfcc; ++c) {
    // Weighted concatenation: vocal-tract mean (1.0), spread (0.65), articulation delta (0.45)
    emb[c] = static_cast<float>(mean[c]);
    emb[MelBank::kNumMfcc + c] = static_cast<float>(std::sqrt(var[c] * inv_n)) * 0.65F;
    emb[2U * MelBank::kNumMfcc + c] = static_cast<float>(delta_abs[c] * inv_d) * 0.45F;
  }
  // Scale vocal pitch statistics to match cepstral magnitude order so pitch aids discrimination
  emb[39] = f0_med * 6.0F;
  emb[40] = f0_iqr * 4.0F;

  double norm_sq = 0.0;
  for (const float v : emb) {
    norm_sq += static_cast<double>(v) * static_cast<double>(v);
  }
  if (norm_sq < 1e-12) {
    return {};
  }
  const float inv_norm = static_cast<float>(1.0 / std::sqrt(norm_sq));
  for (float& v : emb) {
    v *= inv_norm;
  }
  return emb;
}

std::vector<float> SpeakerVerifier::extract_embedding(std::span<const float> pcm_16khz,
                                                      std::size_t min_voiced_frames) const {
  std::vector<FrameFeatures> frames;
  frames.reserve(pcm_16khz.size() / kFrameHop);
  extract_voiced_frames(pcm_16khz, frames);
  if (frames.size() < min_voiced_frames) {
    return {};
  }
  return pool_frames_to_embedding(frames);
}

float SpeakerVerifier::cosine_similarity(std::span<const float> a,
                                         std::span<const float> b) noexcept {
  if (a.size() != b.size() || a.empty()) {
    return 0.0F;
  }
  double dot = 0.0;
  double na = 0.0;
  double nb = 0.0;
  for (std::size_t i = 0U; i < a.size(); ++i) {
    dot += static_cast<double>(a[i]) * static_cast<double>(b[i]);
    na += static_cast<double>(a[i]) * static_cast<double>(a[i]);
    nb += static_cast<double>(b[i]) * static_cast<double>(b[i]);
  }
  const double denom = std::sqrt(na) * std::sqrt(nb);
  if (denom < 1e-12) {
    return 0.0F;
  }
  return static_cast<float>(std::clamp(dot / denom, -1.0, 1.0));
}

void SpeakerVerifier::set_enrolled_voiceprint(std::vector<float> voiceprint) {
  if (voiceprint.size() == kVoiceprintDim) {
    enrolled_voiceprint_ = std::move(voiceprint);
  }
}

void SpeakerVerifier::clear_enrolled_voiceprint() noexcept {
  enrolled_voiceprint_.clear();
  lock_enabled_ = false;
}

void SpeakerVerifier::set_similarity_threshold(float threshold) noexcept {
  threshold_ = std::clamp(threshold, 0.55F, 0.94F);
}

void SpeakerVerifier::begin_enrollment() noexcept {
  enrolling_ = true;
  enroll_pcm_.clear();
  enroll_frames_.clear();
}

void SpeakerVerifier::cancel_enrollment() noexcept {
  enrolling_ = false;
  enroll_pcm_.clear();
  enroll_frames_.clear();
}

float SpeakerVerifier::feed_enrollment_audio(std::span<const float> pcm_16khz) {
  if (!enrolling_ || pcm_16khz.empty()) {
    return 0.0F;
  }
  enroll_pcm_.insert(enroll_pcm_.end(), pcm_16khz.begin(), pcm_16khz.end());
  if (enroll_pcm_.size() >= kFrameLen) {
    const std::size_t processable =
        ((enroll_pcm_.size() - kFrameLen) / kFrameHop) * kFrameHop + kFrameLen;
    extract_voiced_frames(std::span<const float>(enroll_pcm_.data(), processable), enroll_frames_);
    const std::size_t consumed = processable - (kFrameLen - kFrameHop);
    enroll_pcm_.erase(enroll_pcm_.begin(),
                      enroll_pcm_.begin() + static_cast<std::ptrdiff_t>(consumed));
  }
  return std::clamp(
      static_cast<float>(enroll_frames_.size()) / static_cast<float>(kTargetEnrollVoicedFrames),
      0.0F, 1.0F);
}

bool SpeakerVerifier::finalize_enrollment() {
  enrolling_ = false;
  if (enroll_frames_.size() < kMinVerifyVoicedFrames) {
    enroll_pcm_.clear();
    enroll_frames_.clear();
    return false;
  }
  auto emb = pool_frames_to_embedding(enroll_frames_);
  enroll_pcm_.clear();
  enroll_frames_.clear();
  if (emb.size() != kVoiceprintDim) {
    return false;
  }
  enrolled_voiceprint_ = std::move(emb);
  return true;
}

void SpeakerVerifier::push_live_audio(std::span<const float> pcm_16khz) {
  if (pcm_16khz.empty()) {
    return;
  }
  live_pcm_.insert(live_pcm_.end(), pcm_16khz.begin(), pcm_16khz.end());
  if (live_pcm_.size() >= kFrameLen) {
    const std::size_t processable =
        ((live_pcm_.size() - kFrameLen) / kFrameHop) * kFrameHop + kFrameLen;
    extract_voiced_frames(std::span<const float>(live_pcm_.data(), processable), live_frames_);
    const std::size_t consumed = processable - (kFrameLen - kFrameHop);
    live_pcm_.erase(live_pcm_.begin(), live_pcm_.begin() + static_cast<std::ptrdiff_t>(consumed));
    if (live_frames_.size() > kMaxLiveFrames) {
      const std::size_t excess = live_frames_.size() - kMaxLiveFrames;
      live_frames_.erase(live_frames_.begin(),
                         live_frames_.begin() + static_cast<std::ptrdiff_t>(excess));
    }
  }
}

void SpeakerVerifier::reset_live_window() noexcept {
  live_pcm_.clear();
  live_frames_.clear();
}

SpeakerVerifier::VerificationResult SpeakerVerifier::verify_recent_speech() const {
  if (!lock_enabled_ || !has_enrolled_voiceprint()) {
    return {.evaluated = false, .is_enrolled_speaker = true, .similarity = 1.0F, .voiced_frames = 0U};
  }
  if (live_frames_.size() < kMinVerifyVoicedFrames) {
    return {.evaluated = false,
            .is_enrolled_speaker = true,
            .similarity = 1.0F,
            .voiced_frames = live_frames_.size()};
  }
  const auto cur_emb = pool_frames_to_embedding(live_frames_);
  if (cur_emb.size() != kVoiceprintDim) {
    return {.evaluated = false,
            .is_enrolled_speaker = true,
            .similarity = 1.0F,
            .voiced_frames = live_frames_.size()};
  }
  const float sim = cosine_similarity(enrolled_voiceprint_, cur_emb);
  return {.evaluated = true,
          .is_enrolled_speaker = (sim >= threshold_),
          .similarity = sim,
          .voiced_frames = live_frames_.size()};
}

} // namespace deckavox::audio
