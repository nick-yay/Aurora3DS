#include "aurora/platform/audio_ring_buffer.h"

namespace aurora::platform {

AudioRingBuffer::AudioRingBuffer(std::size_t capacity) : samples_(capacity) {}

bool AudioRingBuffer::push(AudioSample sample) noexcept {
  if (size_ == samples_.size()) {
    return false;
  }

  samples_[write_index_] = sample;
  write_index_ = (write_index_ + 1) % samples_.size();
  ++size_;
  return true;
}

bool AudioRingBuffer::pop(AudioSample& sample) noexcept {
  if (size_ == 0) {
    return false;
  }

  sample = samples_[read_index_];
  read_index_ = (read_index_ + 1) % samples_.size();
  --size_;
  return true;
}

void AudioRingBuffer::clear() noexcept {
  read_index_ = 0;
  write_index_ = 0;
  size_ = 0;
}

}  // namespace aurora::platform
