#include "deckavox/asr/transcript_buffer.hpp"
#include "deckavox/audio/speaker_verifier.hpp"
#include "deckavox/audio/vad_gate.hpp"
#include "deckavox/audio/wav_reader.hpp"
#include "deckavox/nlp/voice_profile.hpp"
#include "test_harness.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

DECKAVOX_TEST(vad_gate_rejects_silence_opens_on_voice_and_holds_hangover) {
  deckavox::audio::EnergyVadGate vad(
      deckavox::audio::VadConfig{.rms_threshold = 0.02F, .hangover_chunks = 3});

  std::array<float, 320> quiet{};
  quiet.fill(0.002F); // Background room floor < 0.02
  CF_REQUIRE(!vad.process_chunk(quiet));
  CF_REQUIRE(!vad.process_chunk(quiet));

  // Simulated speech burst (RMS = 0.15 >= 0.02).
  std::array<float, 320> speech{};
  speech.fill(0.15F);
  CF_REQUIRE(vad.process_chunk(speech));
  CF_REQUIRE(vad.last_rms() > 0.14F);

  // Hangover keeps gate open for exactly 3 silent chunks to preserve trailing consonants.
  CF_REQUIRE(vad.process_chunk(quiet));
  CF_REQUIRE(vad.process_chunk(quiet));
  CF_REQUIRE(vad.process_chunk(quiet));
  CF_REQUIRE(!vad.process_chunk(quiet));
}

DECKAVOX_TEST(wav_reader_roundtrip_16khz_mono_pcm_and_rejects_invalid_header) {
  const std::filesystem::path tmp_wav =
      std::filesystem::temp_directory_path() / "deckavox_test_16k.wav";

  // Generate 40 ms (640 samples) 440 Hz sine wave at 16 kHz.
  std::vector<float> orig(640U);
  for (std::size_t i = 0U; i < orig.size(); ++i) {
    const float phase = 2.0F * 3.14159265F * 440.0F * static_cast<float>(i) / 16000.0F;
    orig[i] = 0.5F * std::sin(phase);
  }

  CF_REQUIRE(deckavox::audio::write_wav_mono_16khz(tmp_wav, orig));

  const auto loaded = deckavox::audio::load_wav_mono_16khz(tmp_wav);
  CF_REQUIRE(loaded.ok());
  CF_REQUIRE_EQ(loaded.sample_rate, 16000U);
  CF_REQUIRE_EQ(loaded.samples_16khz.size(), orig.size());

  for (std::size_t i = 0U; i < orig.size(); ++i) {
    // 16-bit PCM quantization step is 1 / 32768 (~3.05e-5).
    CF_REQUIRE_NEAR(loaded.samples_16khz[i], orig[i], 1e-4);
  }

  std::filesystem::remove(tmp_wav);

  const auto missing = deckavox::audio::load_wav_mono_16khz(tmp_wav);
  CF_REQUIRE(!missing.ok());
}

DECKAVOX_TEST(transcript_buffer_reconciles_partial_hypotheses_without_duplicates) {
  deckavox::asr::IncrementalTranscriptBuffer buf(/*short=*/4U, /*medium=*/10U);

  // Utterance 1 streaming partials with in-flight word revision ("sync" -> "syncthreads").
  buf.ingest({.text = "now look at sync",
              .timestamp_ms = 100,
              .acoustic_confidence = 0.8F,
              .is_stable = false,
              .is_full_utterance_snapshot = true});
  CF_REQUIRE_EQ(buf.short_window(), std::string("now look at sync"));

  buf.ingest({.text = "now look at syncthreads",
              .timestamp_ms = 180,
              .acoustic_confidence = 0.95F,
              .is_stable = false,
              .is_full_utterance_snapshot = true});
  // Must NOT contain duplicate "sync syncthreads"!
  CF_REQUIRE_EQ(buf.short_window(), std::string("now look at syncthreads"));

  // Multi-word beam-search backtracking ("well one" -> "L1") before final commit.
  buf.ingest({.text = "now look at well one",
              .timestamp_ms = 240,
              .acoustic_confidence = 0.7F,
              .is_stable = false,
              .is_full_utterance_snapshot = true});
  buf.ingest({.text = "now look at L1 cache",
              .timestamp_ms = 300,
              .acoustic_confidence = 0.96F,
              .is_stable = true,
              .is_full_utterance_snapshot = true});
  CF_REQUIRE_EQ(buf.short_window(), std::string("look at L1 cache"));
  CF_REQUIRE_EQ(buf.medium_window(), std::string("now look at L1 cache"));

  // Utterance 2 starts seamlessly while preserving committed context from Utterance 1.
  buf.ingest({.text = "and the A100 spike",
              .timestamp_ms = 900,
              .acoustic_confidence = 0.92F,
              .is_stable = false,
              .is_full_utterance_snapshot = true});
  CF_REQUIRE_EQ(buf.short_window(), std::string("and the A100 spike"));
  CF_REQUIRE_EQ(buf.medium_window(), std::string("now look at L1 cache and the A100 spike"));
}


#include "deckavox/asr/whisper_asr.hpp"

DECKAVOX_TEST(whisper_streaming_asr_lifecycle_and_offline_decode) {
  // Missing model must fail cleanly with a descriptive error (never crash).
  deckavox::asr::WhisperStreamingAsr bad_asr("/tmp/nonexistent_deckavox_model.bin", "en", false);
  const std::string err = bad_asr.start();
  CF_REQUIRE(!err.empty());
  CF_REQUIRE(!bad_asr.is_running());
  const std::string reload_err = bad_asr.reload_model("/tmp/still_nonexistent_small_q5.bin", "it");
  CF_REQUIRE(!reload_err.empty());
  CF_REQUIRE(!bad_asr.is_running());

  // EN + IT anti-hallucination filter (with UTF-8 diacritic folding) catches silence outros
  // while leaving real technical presentation phrases untouched.
  CF_REQUIRE(deckavox::asr::WhisperStreamingAsr::is_silence_hallucination("Thank you for watching."));
  CF_REQUIRE(deckavox::asr::WhisperStreamingAsr::is_silence_hallucination("Grazie per aver guardato!"));
  CF_REQUIRE(deckavox::asr::WhisperStreamingAsr::is_silence_hallucination(
      "Sottotitoli creati dalla comunità Amara.org"));
  CF_REQUIRE(deckavox::asr::WhisperStreamingAsr::is_silence_hallucination("Iscriviti al canale."));
  CF_REQUIRE(deckavox::asr::WhisperStreamingAsr::is_silence_hallucination("Grazie dell'ascolto"));
  CF_REQUIRE(!deckavox::asr::WhisperStreamingAsr::is_silence_hallucination(
      "Passiamo alla banda di memoria"));
  CF_REQUIRE(!deckavox::asr::WhisperStreamingAsr::is_silence_hallucination(
      "Qui vediamo la quantizzazione a quattro bit"));

  // When whisper.cpp is compiled and local ggml-base.bin + Homebrew jfk.wav exist, verify real
  // end-to-end GGML decoding on 16 kHz mono WAV audio.
  const std::filesystem::path model_path =
      std::filesystem::path(DECKAVOX_SOURCE_DIR) / "models" / "ggml-base.bin";
  const std::filesystem::path jfk_wav("/opt/homebrew/Cellar/whisper.cpp/1.9.6/share/whisper.cpp/jfk.wav");
  if (deckavox::asr::WhisperStreamingAsr::is_backend_compiled() &&
      std::filesystem::exists(model_path) && std::filesystem::exists(jfk_wav)) {
    deckavox::asr::WhisperStreamingAsr wasr(model_path, "en", /*use_gpu=*/false);
    const std::string start_err = wasr.start();
    CF_REQUIRE(start_err.empty());
    CF_REQUIRE(wasr.is_running());

    const std::vector<std::string> hotwords = {"country", "Americans"};
    wasr.set_slide_hotwords(hotwords);

    const auto wav = deckavox::audio::load_wav_mono_16khz(jfk_wav);
    CF_REQUIRE(wav.ok());
    const std::string text = wasr.transcribe_buffer_sync(wav.samples_16khz);
    CF_REQUIRE(text.find("country") != std::string::npos ||
               text.find("Country") != std::string::npos);

    wasr.stop();
    CF_REQUIRE(!wasr.is_running());
  }
}

DECKAVOX_TEST(speaker_verifier_enrolls_and_separates_distinct_vocal_tracts) {
  auto synth_voice = [](float f0_hz, float f1_hz, float f2_hz, float f3_hz,
                        std::size_t num_samples, float amp) {
    std::vector<float> pcm(num_samples, 0.0F);
    constexpr float kTwoPi = 6.283185307F;
    for (std::size_t i = 0U; i < num_samples; ++i) {
      const float t = static_cast<float>(i) / 16000.0F;
      // Glottal pulse harmonics shaped by 3 vocal-tract formant resonances
      float s = 0.0F;
      for (int h = 1; h <= 24; ++h) {
        const float freq = f0_hz * static_cast<float>(h);
        if (freq > 7200.0F) {
          break;
        }
        auto formant_gain = [&](float fc, float bw) {
          const float d = (freq - fc) / bw;
          return 1.0F / (1.0F + d * d);
        };
        const float w = 0.50F * formant_gain(f1_hz, 180.0F) +
                        0.32F * formant_gain(f2_hz, 240.0F) +
                        0.18F * formant_gain(f3_hz, 320.0F);
        s += w * std::sin(kTwoPi * freq * t);
      }
      pcm[i] = std::clamp(s * amp, -0.95F, 0.95F);
    }
    return pcm;
  };

  // Speaker A (lower pitch + deeper vocal tract) vs Speaker B (higher pitch + brighter formants)
  const auto spk_a_enroll = synth_voice(115.0F, 520.0F, 1480.0F, 2450.0F, 16000U * 3U, 0.20F);
  const auto spk_a_test = synth_voice(118.0F, 540.0F, 1510.0F, 2480.0F, 16000U * 1U, 0.11F);
  const auto spk_b_other = synth_voice(245.0F, 880.0F, 2350.0F, 3350.0F, 16000U * 1U, 0.20F);

  deckavox::audio::SpeakerVerifier sv;
  sv.begin_enrollment();
  float prog = 0.0F;
  for (std::size_t off = 0U; off < spk_a_enroll.size(); off += 640U) {
    const std::size_t n = std::min<std::size_t>(640U, spk_a_enroll.size() - off);
    prog = sv.feed_enrollment_audio(std::span<const float>(spk_a_enroll.data() + off, n));
  }
  CF_REQUIRE(prog >= 0.99F);
  CF_REQUIRE(sv.finalize_enrollment());
  CF_REQUIRE(sv.has_enrolled_voiceprint());
  sv.set_lock_enabled(true);

  // Speaker A at a quieter volume (gain invariance test!) must verify cleanly
  sv.reset_live_window();
  sv.push_live_audio(spk_a_test);
  const auto res_a = sv.verify_recent_speech();
  CF_REQUIRE(res_a.evaluated);
  CF_REQUIRE(res_a.is_enrolled_speaker);
  CF_REQUIRE(res_a.similarity > 0.88F);

  // Speaker B (different voice) must score significantly lower and be rejected
  sv.reset_live_window();
  sv.push_live_audio(spk_b_other);
  const auto res_b = sv.verify_recent_speech();
  CF_REQUIRE(res_b.evaluated);
  CF_REQUIRE(!res_b.is_enrolled_speaker);
  CF_REQUIRE(res_b.similarity < res_a.similarity - 0.15F);
}

DECKAVOX_TEST(voice_profile_persists_pronunciations_and_voiceprint_atomically) {
  const std::filesystem::path tmp_path =
      std::filesystem::temp_directory_path() / "deckavox_test_voice_profile.json";
  std::error_code ec;
  std::filesystem::remove(tmp_path, ec);

  deckavox::nlp::VoiceProfile vp;
  vp.add_pronunciation("NCCL AllReduce", "nickel all reduce");
  vp.add_pronunciation("C++", "c star star");
  vp.set_speaker_lock_enabled(true);
  vp.set_speaker_threshold(0.82F);
  vp.set_preferred_language("it-IT");
  std::vector<float> dummy_vp(deckavox::audio::SpeakerVerifier::kVoiceprintDim, 0.15F);
  vp.set_voiceprint(dummy_vp);
  CF_REQUIRE(vp.save(tmp_path));

  deckavox::nlp::VoiceProfile reloaded;
  CF_REQUIRE(reloaded.load(tmp_path));
  CF_REQUIRE(reloaded.has_voiceprint());
  CF_REQUIRE_EQ(reloaded.voiceprint().size(), deckavox::audio::SpeakerVerifier::kVoiceprintDim);
  CF_REQUIRE(reloaded.speaker_lock_enabled());
  CF_REQUIRE_EQ(reloaded.preferred_language(), std::string("it"));
  CF_REQUIRE_NEAR(reloaded.speaker_threshold(), 0.82F, 1e-3);

  const auto nccl_aliases = reloaded.aliases_for("nccl allreduce");
  CF_REQUIRE_EQ(nccl_aliases.size(), 1U);
  CF_REQUIRE_EQ(nccl_aliases[0], std::string("nickel all reduce"));

  const auto cpp_aliases = reloaded.aliases_for("C++");
  CF_REQUIRE_EQ(cpp_aliases.size(), 1U);
  CF_REQUIRE_EQ(cpp_aliases[0], std::string("c star star"));

  CF_REQUIRE(reloaded.remove_pronunciation("C++", "c star star"));
  CF_REQUIRE(reloaded.aliases_for("C++").empty());

  std::filesystem::remove(tmp_path, ec);
}
