#include "aurora/platform/audio_ring_buffer.h"
#include "aurora/platform/frame_buffer.h"
#include "aurora/platform/input_state.h"

#include <cstdlib>
#include <iostream>
#include <utility>

namespace {

bool check(bool condition, const char* expression, int line) {
  if (!condition) {
    std::cerr << "line " << line << ": check failed: " << expression << '\n';
  }
  return condition;
}

#define CHECK(expression) \
  do {                    \
    if (!check((expression), #expression, __LINE__)) return EXIT_FAILURE; \
  } while (false)

}  // namespace

int main() {
  using aurora::platform::AudioRingBuffer;
  using aurora::platform::Button;
  using aurora::platform::FrameBuffer;
  using aurora::platform::InputState;
  using aurora::platform::Screen;

  FrameBuffer top(Screen::kTop);
  CHECK(top.width() == 400);
  CHECK(top.height() == 240);
  CHECK(top.get_pixel(0, 0) == 0);
  CHECK(top.set_pixel(399, 239, 0x12345678));
  CHECK(top.get_pixel(399, 239) == 0x12345678);
  CHECK(!top.set_pixel(-1, 0, 1));
  CHECK(!top.set_pixel(0, -1, 1));
  CHECK(!top.set_pixel(400, 0, 1));
  CHECK(!top.set_pixel(0, 240, 1));
  CHECK(!top.get_pixel(-1, 0));
  CHECK(!top.get_pixel(400, 0));
  top.clear(0xAABBCCDD);
  CHECK(top.get_pixel(0, 0) == 0xAABBCCDD);
  CHECK(top.get_pixel(399, 239) == 0xAABBCCDD);
  FrameBuffer top_copy(std::move(top));
  CHECK(top_copy.get_pixel(399, 239) == 0xAABBCCDD);
  CHECK(top.get_pixel(399, 239) == 0xAABBCCDD);

  FrameBuffer bottom(Screen::kBottom);
  CHECK(bottom.width() == 320);
  CHECK(bottom.height() == 240);
  CHECK(bottom.set_pixel(319, 239, 7));
  CHECK(!bottom.set_pixel(320, 0, 7));
  CHECK(bottom.get_pixel(319, 239) == 7);

  FrameBuffer invalid_screen(static_cast<Screen>(99));
  CHECK(invalid_screen.width() == 0);
  CHECK(invalid_screen.height() == 0);
  CHECK(!invalid_screen.set_pixel(0, 0, 1));

  InputState input;
  CHECK(!input.is_pressed(Button::kA));
  CHECK(input.press(Button::kA));
  CHECK(input.press(Button::kRight));
  CHECK(input.is_pressed(Button::kA));
  CHECK(input.is_pressed(Button::kRight));
  CHECK(input.release(Button::kA));
  CHECK(!input.is_pressed(Button::kA));
  CHECK(input.is_pressed(Button::kRight));
  const auto invalid_button = static_cast<Button>(99);
  CHECK(!input.press(invalid_button));
  CHECK(!input.release(invalid_button));
  CHECK(!input.is_pressed(invalid_button));

  CHECK(input.set_touch(0, 0));
  CHECK(input.touch()->x == 0);
  CHECK(input.touch()->y == 0);
  CHECK(input.set_touch(319, 239));
  CHECK(input.touch()->x == 319);
  CHECK(input.touch()->y == 239);
  CHECK(!input.set_touch(320, 239));
  CHECK(!input.set_touch(319, 240));
  CHECK(!input.set_touch(-1, 0));
  CHECK(input.touch()->x == 319);
  input.clear_touch();
  CHECK(!input.touch());

  AudioRingBuffer audio(2);
  CHECK(audio.capacity() == 2);
  CHECK(audio.size() == 0);
  aurora::platform::AudioSample sample = 0;
  CHECK(!audio.pop(sample));
  CHECK(audio.push(10));
  CHECK(audio.push(20));
  CHECK(!audio.push(30));
  CHECK(audio.size() == 2);
  CHECK(audio.pop(sample) && sample == 10);
  CHECK(audio.push(30));
  CHECK(audio.pop(sample) && sample == 20);
  CHECK(audio.pop(sample) && sample == 30);
  CHECK(!audio.pop(sample));
  CHECK(audio.push(40));
  AudioRingBuffer audio_copy(std::move(audio));
  CHECK(audio_copy.pop(sample) && sample == 40);
  CHECK(audio.pop(sample) && sample == 40);
  CHECK(audio.push(40));
  audio.clear();
  CHECK(audio.size() == 0);
  CHECK(!audio.pop(sample));

  AudioRingBuffer empty_audio(0);
  CHECK(!empty_audio.push(1));
  CHECK(!empty_audio.pop(sample));

  return EXIT_SUCCESS;
}

#undef CHECK
