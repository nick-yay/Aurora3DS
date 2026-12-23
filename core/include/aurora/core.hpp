#pragma once

#include <aurora/address_space.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace aurora {

// Fixed-size, byte-addressable little-endian memory. Failed reads leave their
// output parameter unchanged, and failed writes do not modify memory.
class Memory final {
public:
    explicit Memory(std::size_t size);

    std::size_t size_bytes() const noexcept;
    bool read8(std::uint32_t address, std::uint8_t& value) const noexcept;
    bool write8(std::uint32_t address, std::uint8_t value) noexcept;
    bool read32(std::uint32_t address, std::uint32_t& value) const noexcept;
    bool write32(std::uint32_t address, std::uint32_t value) noexcept;

private:
    bool contains(std::uint32_t address, std::size_t length) const noexcept;

    std::vector<std::uint8_t> bytes_;
};

enum class StepStatus {
    executed,
    unsupported_instruction,
    memory_fault,
};

struct StepResult {
    StepStatus status;
    std::uint32_t address;
    std::uint32_t instruction;
};

enum class RunStatus {
    step_limit_reached,
    unsupported_instruction,
    memory_fault,
};

struct RunResult {
    RunStatus status;
    std::size_t steps_executed;
    std::uint32_t address;
    std::uint32_t instruction;
};

// Small ARM-state interpreter. It models r0-r14, a separate program counter,
// and the CPSR NZCV condition flags. Thumb mode, devices, and instructions
// outside the implemented subset are unsupported.
class Cpu final {
public:
    void reset(std::uint32_t entry_point = 0) noexcept;

    std::uint32_t program_counter() const noexcept;
    std::uint32_t cpsr() const noexcept;
    bool get_register(std::size_t index, std::uint32_t& value) const noexcept;
    bool set_register(std::size_t index, std::uint32_t value) noexcept;

    StepResult step(Memory& memory) noexcept;
    StepResult step(AddressSpace& memory) noexcept;
    RunResult run(Memory& memory, std::size_t max_steps) noexcept;
    RunResult run(AddressSpace& memory, std::size_t max_steps) noexcept;

private:
    std::array<std::uint32_t, 15> registers_{};
    std::uint32_t program_counter_ = 0;
    std::uint32_t cpsr_ = 0;

    template <typename BackingMemory>
    StepResult step_impl(BackingMemory& memory) noexcept;

    template <typename BackingMemory>
    RunResult run_impl(BackingMemory& memory, std::size_t max_steps) noexcept;
};

}  // namespace aurora
