#include <aurora/hid.hpp>

#include <algorithm>

namespace aurora {
namespace {
void put16(HidSharedMemory::Image& image, std::size_t offset, std::uint16_t value) {
    image[offset] = static_cast<std::uint8_t>(value);
    image[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
}
void put32(HidSharedMemory::Image& image, std::size_t offset, std::uint32_t value) {
    put16(image, offset, static_cast<std::uint16_t>(value));
    put16(image, offset + 2, static_cast<std::uint16_t>(value >> 16U));
}
void put64(HidSharedMemory::Image& image, std::size_t offset, std::uint64_t value) {
    put32(image, offset, static_cast<std::uint32_t>(value));
    put32(image, offset + 4, static_cast<std::uint32_t>(value >> 32U));
}
std::uint64_t get64(const HidSharedMemory::Image& image, std::size_t offset) {
    std::uint64_t result = 0;
    for (unsigned i = 0; i < 8; ++i)
        result |= static_cast<std::uint64_t>(image[offset + i]) << (8U * i);
    return result;
}
} // namespace

void HidSharedMemory::reset() noexcept {
    image_.fill(0);
    previous_pad_ = 0;
    next_index_ = 0;
}

void HidSharedMemory::sample(const HidInput& input, std::uint64_t tick) noexcept {
    const auto x = std::clamp<int>(input.circle_x, -156, 156);
    const auto y = std::clamp<int>(input.circle_y, -156, 156);
    const auto buttons = input.buttons & 0xFFFU;
    auto pad = buttons;
    if (x >= 41) pad |= 1U << 28U;
    if (x <= -41) pad |= 1U << 29U;
    if (y >= 41) pad |= 1U << 30U;
    if (y <= -41) pad |= 1U << 31U;

    const auto index = next_index_;
    if (index == 0) {
        for (const std::size_t offset : {std::size_t{0}, std::size_t{0xA8}}) {
            put64(image_, offset + 8, get64(image_, offset));
            put64(image_, offset, tick);
        }
    }
    put32(image_, 0x1C, buttons);
    const std::size_t pad_offset = 0x28 + index * 0x10;
    put32(image_, pad_offset, pad);
    put32(image_, pad_offset + 4, pad & ~previous_pad_);
    put32(image_, pad_offset + 8, previous_pad_ & ~pad);
    put16(image_, pad_offset + 12, static_cast<std::uint16_t>(x));
    put16(image_, pad_offset + 14, static_cast<std::uint16_t>(y));

    const std::size_t touch_offset = 0xC8 + index * 8;
    put16(image_, touch_offset, input.touching ? std::min<std::uint16_t>(input.touch_x, 319) : 0);
    put16(image_, touch_offset + 2, input.touching ? std::min<std::uint16_t>(input.touch_y, 239) : 0);
    put32(image_, touch_offset + 4, input.touching ? 1 : 0);
    // Publish indexes after the corresponding entries are complete.
    put32(image_, 0x10, index);
    put32(image_, 0xB8, index);
    previous_pad_ = pad;
    next_index_ = (index + 1U) % 8U;
}

} // namespace aurora
