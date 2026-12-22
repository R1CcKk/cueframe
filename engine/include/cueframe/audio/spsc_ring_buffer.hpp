#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <vector>

namespace cueframe::audio {

// Real-time safe Single-Producer Single-Consumer (SPSC) lock-free ring buffer.
// Pre-allocates storage once at construction; push/pop perform zero heap allocations,
// zero locks, and separate producer/consumer indices onto distinct cache lines.
template <typename T>
class SpscRingBuffer {
public:
  explicit SpscRingBuffer(std::size_t usable_capacity)
      : capacity_(usable_capacity + 1U), storage_(usable_capacity + 1U) {
    if (usable_capacity == 0U) {
      throw std::invalid_argument("SpscRingBuffer capacity must be > 0");
    }
  }

  SpscRingBuffer(const SpscRingBuffer&) = delete;
  SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_ - 1U; }

  [[nodiscard]] std::size_t size_approx() const noexcept {
    const std::size_t head = write_idx_.load(std::memory_order_acquire);
    const std::size_t tail = read_idx_.load(std::memory_order_acquire);
    return (head >= tail) ? (head - tail) : (capacity_ - tail + head);
  }

  // Producer thread only (CoreAudio callback safe: noexcept, lock-free, allocation-free).
  // Returns the number of elements actually written.
  std::size_t push(std::span<const T> input) noexcept {
    const std::size_t head = write_idx_.load(std::memory_order_relaxed);
    const std::size_t tail = read_idx_.load(std::memory_order_acquire);

    const std::size_t used = (head >= tail) ? (head - tail) : (capacity_ - tail + head);
    const std::size_t free_slots = (capacity_ - 1U) - used;
    const std::size_t to_write = std::min(input.size(), free_slots);

    if (to_write == 0U) {
      return 0U;
    }

    const std::size_t first_chunk = std::min(to_write, capacity_ - head);
    std::copy_n(input.data(), first_chunk, storage_.data() + head);

    const std::size_t second_chunk = to_write - first_chunk;
    if (second_chunk > 0U) {
      std::copy_n(input.data() + first_chunk, second_chunk, storage_.data());
    }

    const std::size_t sum = head + to_write;
    const std::size_t next_head = (sum >= capacity_) ? (sum - capacity_) : sum;
    write_idx_.store(next_head, std::memory_order_release);
    return to_write;
  }

  // Consumer thread only (ASR worker thread).
  // Returns the number of elements read into output.
  std::size_t pop(std::span<T> output) noexcept {
    const std::size_t tail = read_idx_.load(std::memory_order_relaxed);
    const std::size_t head = write_idx_.load(std::memory_order_acquire);

    const std::size_t available = (head >= tail) ? (head - tail) : (capacity_ - tail + head);
    const std::size_t to_read = std::min(output.size(), available);

    if (to_read == 0U) {
      return 0U;
    }

    const std::size_t first_chunk = std::min(to_read, capacity_ - tail);
    std::copy_n(storage_.data() + tail, first_chunk, output.data());

    const std::size_t second_chunk = to_read - first_chunk;
    if (second_chunk > 0U) {
      std::copy_n(storage_.data(), second_chunk, output.data() + first_chunk);
    }

    const std::size_t sum = tail + to_read;
    const std::size_t next_tail = (sum >= capacity_) ? (sum - capacity_) : sum;
    read_idx_.store(next_tail, std::memory_order_release);
    return to_read;
  }

private:
#if defined(__APPLE__) && defined(__aarch64__)
  // Apple Silicon M-series cores use 128-byte cache lines; aligning producer/consumer
  // atomics to 128 B prevents false sharing across audio capture and ASR threads.
  static constexpr std::size_t kCacheLineSize = 128U;
#else
  static constexpr std::size_t kCacheLineSize = 64U;
#endif

  const std::size_t capacity_;
  std::vector<T> storage_;

  alignas(kCacheLineSize) std::atomic<std::size_t> write_idx_{0U};
  alignas(kCacheLineSize) std::atomic<std::size_t> read_idx_{0U};
};

} // namespace cueframe::audio
