#pragma once

#include <bitset>
#include <cstddef>
#include <optional>

namespace aurora::platform {

enum class Button {
  kA,
  kB,
  kX,
  kY,
  kL,
  kR,
  kStart,
  kSelect,
  kUp,
  kDown,
  kLeft,
  kRight,
  kHome,
  kCount,
};

struct TouchPoint {
  int x;
  int y;
};

class InputState final {
 public:
  [[nodiscard]] bool press(Button button) noexcept;
  [[nodiscard]] bool release(Button button) noexcept;
  [[nodiscard]] bool is_pressed(Button button) const noexcept;

  // Touch coordinates use the bottom screen's 320x240 pixel bounds.
  [[nodiscard]] bool set_touch(int x, int y) noexcept;
  void clear_touch() noexcept { touch_.reset(); }
  [[nodiscard]] std::optional<TouchPoint> touch() const noexcept { return touch_; }

 private:
  [[nodiscard]] static std::optional<std::size_t> button_index(Button button) noexcept;

  std::bitset<static_cast<std::size_t>(Button::kCount)> buttons_{};
  std::optional<TouchPoint> touch_;
};

}  // namespace aurora::platform
