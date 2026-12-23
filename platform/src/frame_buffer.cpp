#include "aurora/platform/frame_buffer.h"

namespace aurora::platform {

FrameBuffer::FrameBuffer(Screen screen)
    : screen_(screen),
      width_(screen == Screen::kTop ? 400 : screen == Screen::kBottom ? 320 : 0),
      height_(width_ == 0 ? 0 : 240),
      pixels_(width_ * height_, 0) {}

bool FrameBuffer::set_pixel(int x, int y, Pixel value) noexcept {
  if (x < 0 || y < 0 || static_cast<std::size_t>(x) >= width_ ||
      static_cast<std::size_t>(y) >= height_) {
    return false;
  }

  pixels_[static_cast<std::size_t>(y) * width_ + static_cast<std::size_t>(x)] = value;
  return true;
}

std::optional<Pixel> FrameBuffer::get_pixel(int x, int y) const noexcept {
  if (x < 0 || y < 0 || static_cast<std::size_t>(x) >= width_ ||
      static_cast<std::size_t>(y) >= height_) {
    return std::nullopt;
  }

  return pixels_[static_cast<std::size_t>(y) * width_ + static_cast<std::size_t>(x)];
}

void FrameBuffer::clear(Pixel value) noexcept {
  for (auto& pixel : pixels_) {
    pixel = value;
  }
}

}  // namespace aurora::platform
