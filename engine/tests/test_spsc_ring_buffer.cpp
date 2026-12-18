#include "cueframe/audio/spsc_ring_buffer.hpp"
#include "test_harness.hpp"

#include <array>
#include <cstddef>
#include <thread>
#include <vector>

CUEFRAME_TEST(spsc_ring_buffer_wraparound_and_capacity) {
  cueframe::audio::SpscRingBuffer<float> rb(8U);
  CF_REQUIRE_EQ(rb.capacity(), 8U);

  const std::array<float, 6> a = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F};
  CF_REQUIRE_EQ(rb.push(a), 6U);

  std::array<float, 4> out1{};
  CF_REQUIRE_EQ(rb.pop(out1), 4U);
  CF_REQUIRE_NEAR(out1[0], 1.0F, 1e-6);
  CF_REQUIRE_NEAR(out1[3], 4.0F, 1e-6);

  // Push across wrap boundary (2 items remain + 6 new = full 8).
  const std::array<float, 7> b = {7.0F, 8.0F, 9.0F, 10.0F, 11.0F, 12.0F, 99.0F};
  CF_REQUIRE_EQ(rb.push(b), 6U);

  std::array<float, 8> out2{};
  CF_REQUIRE_EQ(rb.pop(out2), 8U);
  for (std::size_t i = 0U; i < 8U; ++i) {
    CF_REQUIRE_NEAR(out2[i], static_cast<float>(i + 5U), 1e-6);
  }
  CF_REQUIRE_EQ(rb.size_approx(), 0U);
}

CUEFRAME_TEST(spsc_ring_buffer_multithreaded_lock_free_stream) {
  constexpr std::size_t kTotalSamples = 120000U;
  cueframe::audio::SpscRingBuffer<float> rb(1024U);

  std::thread producer([&]() {
    std::array<float, 64> chunk{};
    std::size_t sent = 0U;
    while (sent < kTotalSamples) {
      const std::size_t n = std::min<std::size_t>(chunk.size(), kTotalSamples - sent);
      for (std::size_t i = 0U; i < n; ++i) {
        chunk[i] = static_cast<float>(sent + i);
      }
      std::size_t offset = 0U;
      while (offset < n) {
        const std::size_t pushed =
            rb.push(std::span<const float>(chunk.data() + offset, n - offset));
        offset += pushed;
        if (pushed == 0U) {
          std::this_thread::yield();
        }
      }
      sent += n;
    }
  });

  std::vector<float> received;
  received.reserve(kTotalSamples);
  std::thread consumer([&]() {
    std::array<float, 80> buf{};
    while (received.size() < kTotalSamples) {
      const std::size_t got = rb.pop(buf);
      if (got == 0U) {
        std::this_thread::yield();
        continue;
      }
      received.insert(received.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got));
    }
  });

  producer.join();
  consumer.join();

  CF_REQUIRE_EQ(received.size(), kTotalSamples);
  for (std::size_t i = 0U; i < kTotalSamples; ++i) {
    CF_REQUIRE_NEAR(received[i], static_cast<float>(i), 1e-5);
  }
}
