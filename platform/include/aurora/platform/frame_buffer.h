#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace aurora::platform {

enum class Screen {
  kTop,
  kBottom,
};

using Pixel = std::uint32_t;

class FrameBuffer final {
 public:
  explicit FrameBuffer(Screen screen);
  FrameBuffer(const FrameBuffer&) = default;
  FrameBuffer& operator=(const FrameBuffer&) = default;

  [[nodiscard]] Screen screen() const noexcept { return screen_; }
  [[nodiscard]] std::size_t width() const noexcept { return width_; }
  [[nodiscard]] std::size_t height() const noexcept { return height_; }

  // Pixel values are opaque storage; this class does not define a color format.
  [[nodiscard]] bool set_pixel(int x, int y, Pixel value) noexcept;
  [[nodiscard]] std::optional<Pixel> get_pixel(int x, int y) const noexcept;
  void clear(Pixel value) noexcept;

 private:
  Screen screen_;
  std::size_t width_;
  std::size_t height_;
  std::vector<Pixel> pixels_;
};

}  // namespace aurora::platform
