#include "aurora/platform/input_state.h"

namespace aurora::platform {

std::optional<std::size_t> InputState::button_index(Button button) noexcept {
  const auto index = static_cast<std::size_t>(button);
  if (index >= static_cast<std::size_t>(Button::kCount)) {
    return std::nullopt;
  }
  return index;
}

bool InputState::press(Button button) noexcept {
  const auto index = button_index(button);
  if (!index) {
    return false;
  }
  buttons_.set(*index);
  return true;
}

bool InputState::release(Button button) noexcept {
  const auto index = button_index(button);
  if (!index) {
    return false;
  }
  buttons_.reset(*index);
  return true;
}

bool InputState::is_pressed(Button button) const noexcept {
  const auto index = button_index(button);
  return index && buttons_.test(*index);
}

bool InputState::set_touch(int x, int y) noexcept {
  if (x < 0 || y < 0 || x >= 320 || y >= 240) {
    return false;
  }
  touch_ = TouchPoint{x, y};
  return true;
}

}  // namespace aurora::platform
