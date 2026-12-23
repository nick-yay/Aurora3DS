#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace aurora::platform {

using AudioSample = std::int16_t;

// A bounded single-threaded sample queue; it provides storage only, not audio output.
class AudioRingBuffer final {
 public:
  explicit AudioRingBuffer(std::size_t capacity);
  AudioRingBuffer(const AudioRingBuffer&) = default;
  AudioRingBuffer& operator=(const AudioRingBuffer&) = default;

  // Returns false when full; the new sample is rejected.
  [[nodiscard]] bool push(AudioSample sample) noexcept;
  [[nodiscard]] bool pop(AudioSample& sample) noexcept;
  void clear() noexcept;

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return samples_.size(); }

 private:
  std::vector<AudioSample> samples_;
  std::size_t read_index_ = 0;
  std::size_t write_index_ = 0;
  std::size_t size_ = 0;
};

}  // namespace aurora::platform
