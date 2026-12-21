#include "cueframe/asr/transcript_buffer.hpp"
#include "cueframe/audio/vad_gate.hpp"
#include "cueframe/audio/wav_reader.hpp"
#include "test_harness.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

CUEFRAME_TEST(vad_gate_rejects_silence_opens_on_voice_and_holds_hangover) {
  cueframe::audio::EnergyVadGate vad(
      cueframe::audio::VadConfig{.rms_threshold = 0.02F, .hangover_chunks = 3});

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

CUEFRAME_TEST(wav_reader_roundtrip_16khz_mono_pcm_and_rejects_invalid_header) {
  const std::filesystem::path tmp_wav =
      std::filesystem::temp_directory_path() / "cueframe_test_16k.wav";

  // Generate 40 ms (640 samples) 440 Hz sine wave at 16 kHz.
  std::vector<float> orig(640U);
  for (std::size_t i = 0U; i < orig.size(); ++i) {
    const float phase = 2.0F * 3.14159265F * 440.0F * static_cast<float>(i) / 16000.0F;
    orig[i] = 0.5F * std::sin(phase);
  }

  CF_REQUIRE(cueframe::audio::write_wav_mono_16khz(tmp_wav, orig));

  const auto loaded = cueframe::audio::load_wav_mono_16khz(tmp_wav);
  CF_REQUIRE(loaded.ok());
  CF_REQUIRE_EQ(loaded.sample_rate, 16000U);
  CF_REQUIRE_EQ(loaded.samples_16khz.size(), orig.size());

  for (std::size_t i = 0U; i < orig.size(); ++i) {
    // 16-bit PCM quantization step is 1 / 32768 (~3.05e-5).
    CF_REQUIRE_NEAR(loaded.samples_16khz[i], orig[i], 1e-4);
  }

  std::filesystem::remove(tmp_wav);

  const auto missing = cueframe::audio::load_wav_mono_16khz(tmp_wav);
  CF_REQUIRE(!missing.ok());
}

CUEFRAME_TEST(transcript_buffer_reconciles_partial_hypotheses_without_duplicates) {
  cueframe::asr::IncrementalTranscriptBuffer buf(/*short=*/4U, /*medium=*/10U);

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


#include "cueframe/asr/whisper_asr.hpp"

CUEFRAME_TEST(whisper_streaming_asr_lifecycle_and_offline_decode) {
  // Missing model must fail cleanly with a descriptive error (never crash).
  cueframe::asr::WhisperStreamingAsr bad_asr("/tmp/nonexistent_cueframe_model.bin", "en", false);
  const std::string err = bad_asr.start();
  CF_REQUIRE(!err.empty());
  CF_REQUIRE(!bad_asr.is_running());

  // When whisper.cpp is compiled and local ggml-base.bin + Homebrew jfk.wav exist, verify real
  // end-to-end GGML decoding on 16 kHz mono WAV audio.
  const std::filesystem::path model_path =
      std::filesystem::path(CUEFRAME_SOURCE_DIR) / "models" / "ggml-base.bin";
  const std::filesystem::path jfk_wav("/opt/homebrew/Cellar/whisper.cpp/1.9.6/share/whisper.cpp/jfk.wav");
  if (cueframe::asr::WhisperStreamingAsr::is_backend_compiled() &&
      std::filesystem::exists(model_path) && std::filesystem::exists(jfk_wav)) {
    cueframe::asr::WhisperStreamingAsr wasr(model_path, "en", /*use_gpu=*/false);
    const std::string start_err = wasr.start();
    CF_REQUIRE(start_err.empty());
    CF_REQUIRE(wasr.is_running());

    const std::vector<std::string> hotwords = {"country", "Americans"};
    wasr.set_slide_hotwords(hotwords);

    const auto wav = cueframe::audio::load_wav_mono_16khz(jfk_wav);
    CF_REQUIRE(wav.ok());
    const std::string text = wasr.transcribe_buffer_sync(wav.samples_16khz);
    CF_REQUIRE(text.find("country") != std::string::npos ||
               text.find("Country") != std::string::npos);

    wasr.stop();
    CF_REQUIRE(!wasr.is_running());
  }
}
