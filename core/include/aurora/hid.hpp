#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace aurora {

// PAD and touch portions of the HID shared memory described by
// https://www.3dbrew.org/wiki/HID_Shared_Memory. This class owns a snapshot;
// mapping it into the guest and signaling HID events are separate work.
// Callers must synchronize concurrent sampling and reads of the image.
struct HidInput {
    std::uint32_t buttons = 0; // 3DS PAD bits 0..11
    std::int16_t circle_x = 0;
    std::int16_t circle_y = 0;
    bool touching = false;
    std::uint16_t touch_x = 0;
    std::uint16_t touch_y = 0;
};

class HidSharedMemory {
public:
    static constexpr std::size_t size = 0x2B0;
    using Image = std::array<std::uint8_t, size>;

    // Samples must be supplied in guest tick order. Touch is in bottom-screen
    // pixel coordinates. Raw touch/analog values and sensors are not modeled.
    void sample(const HidInput& input, std::uint64_t tick) noexcept;
    void reset() noexcept;
    const Image& image() const noexcept { return image_; }

private:
    Image image_{};
    std::uint32_t previous_pad_ = 0;
    std::uint32_t next_index_ = 0;
};

} // namespace aurora
