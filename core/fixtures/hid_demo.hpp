#pragma once

#include <aurora/program.hpp>

#include <cstdint>

namespace aurora::fixtures {

// ARM loop that reads a HID sample. R0 holds PAD, R2 holds the packed
// touch coordinates and R3 indicates whether the stylus is down.
inline constexpr std::uint32_t hid_demo_code[] = {
    0xE59F1014, // LDR r1, [pc, #0x14] (HID page address)
    0xE591001C, // LDR r0, [r1, #0x1c] (buttons)
    0xE59120B8, // LDR r2, [r1, #0xb8] (touch index)
    0xE0812182, // ADD r2, r1, r2, LSL #3
    0xE59230CC, // LDR r3, [r2, #0xcc] (touch active)
    0xE59220C8, // LDR r2, [r2, #0xc8] (coordinates)
    0xEAFFFFF8, // B to entry
    Session::hid_shared_memory_base,
};
inline constexpr auto hid_demo_step_count =
    sizeof(hid_demo_code) / sizeof(hid_demo_code[0]) - 1;

} // namespace aurora::fixtures
