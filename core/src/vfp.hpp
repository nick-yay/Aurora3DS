#pragma once

#include <array>
#include <cstdint>

namespace aurora::vfp {

// Only the mode that 3DS homebrew selects is modelled: round to nearest,
// flush-to-zero, default NaN, scalar operations, and no trapped exceptions.
constexpr std::uint32_t kRunFast = 0x03000000U;

// s0-s31. d<n> overlays s<2n> (low word) and s<2n+1> (high word).
using Registers = std::array<std::uint32_t, 32>;

// True if FPSCR `value` asks for nothing beyond the modelled mode.
bool is_supported_fpscr(std::uint32_t value) noexcept;

// Runs a VFPv2 data-processing instruction. Returns false, changing nothing,
// for encodings outside the subset or when arithmetic needs another FPSCR
// mode. Cumulative exception flags are not recorded.
bool execute_data_processing(std::uint32_t instruction, Registers& registers,
                             std::uint32_t& fpscr) noexcept;

}  // namespace aurora::vfp
