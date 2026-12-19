#include "cueframe/audio/wav_reader.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

namespace cueframe::audio {

namespace {

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                    static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

void write_u16_le(std::ostream& out, std::uint16_t v) {
  const std::array<char, 2> b = {static_cast<char>(v & 0xFFU),
                                 static_cast<char>((v >> 8U) & 0xFFU)};
  out.write(b.data(), static_cast<std::streamsize>(b.size()));
}

void write_u32_le(std::ostream& out, std::uint32_t v) {
  const std::array<char, 4> b = {
      static_cast<char>(v & 0xFFU),
      static_cast<char>((v >> 8U) & 0xFFU),
      static_cast<char>((v >> 16U) & 0xFFU),
      static_cast<char>((v >> 24U) & 0xFFU),
  };
  out.write(b.data(), static_cast<std::streamsize>(b.size()));
}

} // namespace

WavLoadResult load_wav_mono_16khz(const std::filesystem::path& wav_path) {
  std::ifstream in(wav_path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return {.samples_16khz = {}, .sample_rate = 0U, .error_message = "Cannot open WAV file"};
  }

  in.seekg(0, std::ios::end);
  const std::streamoff file_len = in.tellg();
  if (file_len < 44 || file_len > 200 * 1024 * 1024) {
    return {.samples_16khz = {}, .sample_rate = 0U, .error_message = "Invalid WAV file size"};
  }
  in.seekg(0, std::ios::beg);

  std::vector<std::uint8_t> buf(static_cast<std::size_t>(file_len));
  in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));

  if (std::memcmp(buf.data(), "RIFF", 4U) != 0 || std::memcmp(buf.data() + 8U, "WAVE", 4U) != 0) {
    return {.samples_16khz = {}, .sample_rate = 0U, .error_message = "Missing RIFF/WAVE header"};
  }

  std::uint16_t audio_format = 0U;
  std::uint16_t num_channels = 0U;
  std::uint32_t sample_rate = 0U;
  std::uint16_t bits_per_sample = 0U;
  const std::uint8_t* data_ptr = nullptr;
  std::uint32_t data_bytes = 0U;

  std::size_t offset = 12U;
  while (offset + 8U <= buf.size()) {
    const std::uint32_t chunk_size = read_u32_le(buf.data() + offset + 4U);
    const std::size_t payload_offset = offset + 8U;
    if (payload_offset + chunk_size > buf.size()) {
      break;
    }

    if (std::memcmp(buf.data() + offset, "fmt ", 4U) == 0 && chunk_size >= 16U) {
      audio_format = read_u16_le(buf.data() + payload_offset);
      num_channels = read_u16_le(buf.data() + payload_offset + 2U);
      sample_rate = read_u32_le(buf.data() + payload_offset + 4U);
      bits_per_sample = read_u16_le(buf.data() + payload_offset + 14U);
    } else if (std::memcmp(buf.data() + offset, "data", 4U) == 0) {
      data_ptr = buf.data() + payload_offset;
      data_bytes = chunk_size;
      break;
    }

    offset = payload_offset + chunk_size + (chunk_size % 2U);
  }

  if (audio_format != 1U || num_channels != 1U || sample_rate != 16000U || bits_per_sample != 16U ||
      data_ptr == nullptr) {
    return {
        .samples_16khz = {},
        .sample_rate = sample_rate,
        .error_message = "WAV must be 16-bit PCM, mono (1ch), 16000 Hz",
    };
  }

  const std::size_t sample_count = data_bytes / 2U;
  std::vector<float> pcm(sample_count);
  for (std::size_t i = 0U; i < sample_count; ++i) {
    const auto u = read_u16_le(data_ptr + i * 2U);
    const auto s = static_cast<std::int16_t>(u);
    pcm[i] = static_cast<float>(s) / 32768.0F;
  }

  return {.samples_16khz = std::move(pcm), .sample_rate = sample_rate, .error_message = {}};
}

bool write_wav_mono_16khz(const std::filesystem::path& wav_path, std::span<const float> samples) {
  std::ofstream out(wav_path, std::ios::out | std::ios::binary);
  if (!out.is_open()) {
    return false;
  }

  const auto data_bytes = static_cast<std::uint32_t>(samples.size() * 2U);
  const std::uint32_t riff_size = 36U + data_bytes;

  out.write("RIFF", 4);
  write_u32_le(out, riff_size);
  out.write("WAVE", 4);

  out.write("fmt ", 4);
  write_u32_le(out, 16U);        // PCM fmt chunk size
  write_u16_le(out, 1U);         // PCM format = 1
  write_u16_le(out, 1U);         // Channels = 1 (mono)
  write_u32_le(out, 16000U);     // Sample rate = 16000 Hz
  write_u32_le(out, 16000U * 2U);// Byte rate
  write_u16_le(out, 2U);         // Block align
  write_u16_le(out, 16U);        // Bits per sample

  out.write("data", 4);
  write_u32_le(out, data_bytes);

  for (const float f : samples) {
    const float clamped = std::clamp(f, -1.0F, 0.999969F);
    const auto s = static_cast<std::int16_t>(std::lrintf(clamped * 32768.0F));
    write_u16_le(out, static_cast<std::uint16_t>(s));
  }

  return out.good();
}

} // namespace cueframe::audio
