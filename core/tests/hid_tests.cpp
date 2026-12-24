#include <aurora/hid.hpp>

#include <cstdint>
#include <cstdlib>
#include <iostream>

namespace {
std::uint32_t read32(const aurora::HidSharedMemory::Image& image, std::size_t offset) {
    return static_cast<std::uint32_t>(image[offset]) |
           (static_cast<std::uint32_t>(image[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(image[offset + 2]) << 16U) |
           (static_cast<std::uint32_t>(image[offset + 3]) << 24U);
}
void expect(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}
}

int main() {
    aurora::HidSharedMemory hid;
    aurora::HidInput input{};
    input.buttons = 1;
    input.circle_x = 41;
    input.circle_y = -156;
    input.touching = true;
    input.touch_x = 319;
    input.touch_y = 239;
    hid.sample(input, 100);
    const auto& mem = hid.image();
    expect(read32(mem, 0) == 100 && read32(mem, 0xA8) == 100, "initial ticks");
    expect(read32(mem, 0x28) == 0x90000001U, "PAD and circle directions");
    expect(read32(mem, 0x2C) == 0x90000001U && read32(mem, 0x30) == 0, "pressed bits");
    expect(read32(mem, 0x34) == 0xFF640029U, "signed circle coordinates");
    expect(read32(mem, 0xC8) == 0x00EF013FU && read32(mem, 0xCC) == 1, "touch coordinates");
    input = {};
    input.buttons = 2;
    hid.sample(input, 110);
    expect(read32(mem, 0x10) == 1 && read32(mem, 0xB8) == 1, "ring index");
    expect(read32(mem, 0x38) == 2 && read32(mem, 0x3C) == 2 &&
           read32(mem, 0x40) == 0x90000001U, "button transition");
    expect(read32(mem, 0xD0) == 0 && read32(mem, 0xD4) == 0, "released touch");
    for (int i = 2; i < 8; ++i) hid.sample(input, 110 + i);
    input.circle_x = -200;
    input.touching = true;
    input.touch_x = 500;
    input.touch_y = 400;
    hid.sample(input, 200);
    expect(read32(mem, 0x10) == 0 && read32(mem, 0) == 200 && read32(mem, 8) == 100,
           "wrap updates current and previous ticks");
    expect(read32(mem, 0x34) == 0x0000FF64U && read32(mem, 0xC8) == 0x00EF013FU,
           "coordinates clamp to supported range");
    hid.reset();
    expect(read32(mem, 0) == 0 && read32(mem, 0x28) == 0, "reset clears image");
    hid.sample({}, 300);
    expect(read32(mem, 0x10) == 0 && read32(mem, 0x2C) == 0, "reset clears history");
    std::cout << "HID tests passed\n";
}
