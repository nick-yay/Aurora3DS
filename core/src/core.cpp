#include <aurora/core.hpp>

#include <cstdint>

namespace aurora {
namespace {

constexpr std::uint32_t kNegativeFlag = 1U << 31U;
constexpr std::uint32_t kZeroFlag = 1U << 30U;
constexpr std::uint32_t kCarryFlag = 1U << 29U;
constexpr std::uint32_t kOverflowFlag = 1U << 28U;
constexpr std::uint32_t kNzcvMask =
    kNegativeFlag | kZeroFlag | kCarryFlag | kOverflowFlag;

bool fetch_instruction(Memory& memory, std::uint32_t address,
                       std::uint32_t& instruction) noexcept {
    return memory.read32(address, instruction);
}

bool fetch_instruction(AddressSpace& memory, std::uint32_t address,
                       std::uint32_t& instruction) noexcept {
    return static_cast<bool>(memory.fetch32(address, instruction));
}

std::uint32_t rotate_right(std::uint32_t value, unsigned amount) noexcept {
    if (amount == 0) {
        return value;
    }
    return (value >> amount) | (value << (32U - amount));
}

bool condition_passed(unsigned condition, std::uint32_t cpsr) noexcept {
    const bool negative = (cpsr & kNegativeFlag) != 0;
    const bool zero = (cpsr & kZeroFlag) != 0;
    const bool carry = (cpsr & kCarryFlag) != 0;
    const bool overflow = (cpsr & kOverflowFlag) != 0;

    switch (condition) {
    case 0x0U: return zero;                         // EQ
    case 0x1U: return !zero;                        // NE
    case 0x2U: return carry;                        // CS/HS
    case 0x3U: return !carry;                       // CC/LO
    case 0x4U: return negative;                     // MI
    case 0x5U: return !negative;                    // PL
    case 0x6U: return overflow;                     // VS
    case 0x7U: return !overflow;                    // VC
    case 0x8U: return carry && !zero;               // HI
    case 0x9U: return !carry || zero;               // LS
    case 0xAU: return negative == overflow;         // GE
    case 0xBU: return negative != overflow;         // LT
    case 0xCU: return !zero && negative == overflow; // GT
    case 0xDU: return zero || negative != overflow; // LE
    case 0xEU: return true;                         // AL
    default: return false;
    }
}

std::uint32_t nz_flags(std::uint32_t result) noexcept {
    return (result & kNegativeFlag) | (result == 0 ? kZeroFlag : 0U);
}

void set_nz(std::uint32_t& cpsr, std::uint32_t result) noexcept {
    cpsr = (cpsr & ~(kNegativeFlag | kZeroFlag)) | nz_flags(result);
}

void set_add_flags(std::uint32_t& cpsr, std::uint32_t left,
                   std::uint32_t right, std::uint32_t result) noexcept {
    const std::uint64_t wide_result =
        static_cast<std::uint64_t>(left) + static_cast<std::uint64_t>(right);
    const bool carry = (wide_result >> 32U) != 0;
    const bool overflow =
        ((~(left ^ right) & (left ^ result) & kNegativeFlag) != 0);
    cpsr = (cpsr & ~kNzcvMask) | nz_flags(result) |
           (carry ? kCarryFlag : 0U) | (overflow ? kOverflowFlag : 0U);
}

void set_sub_flags(std::uint32_t& cpsr, std::uint32_t left,
                   std::uint32_t right, std::uint32_t result) noexcept {
    const bool carry = left >= right;  // ARM C is set when no borrow occurs.
    const bool overflow = (((left ^ right) & (left ^ result) & kNegativeFlag) != 0);
    cpsr = (cpsr & ~kNzcvMask) | nz_flags(result) |
           (carry ? kCarryFlag : 0U) | (overflow ? kOverflowFlag : 0U);
}

struct ShifterOperand {
    std::uint32_t value = 0;
    bool carry = false;
    bool carry_valid = false;
};

bool decode_operand2(std::uint32_t instruction,
                     const std::array<std::uint32_t, 15>& registers,
                     std::uint32_t cpsr,
                     ShifterOperand& operand) noexcept {
    if ((instruction & 0x02000000U) != 0) {
        const unsigned rotation = ((instruction >> 8U) & 0xFU) * 2U;
        operand.value = rotate_right(instruction & 0xFFU, rotation);
        operand.carry_valid = rotation != 0;
        operand.carry = rotation == 0
                            ? (cpsr & kCarryFlag) != 0
                            : (operand.value & kNegativeFlag) != 0;
        return true;
    }

    const unsigned rm = instruction & 0xFU;
    if (rm >= registers.size()) {
        return false;
    }
    const std::uint32_t value = registers[rm];
    const unsigned type = (instruction >> 5U) & 0x3U;
    const bool by_register = (instruction & 0x10U) != 0;
    if (by_register && (instruction & 0x80U) != 0) {
        return false;
    }

    unsigned amount = (instruction >> 7U) & 0x1FU;
    if (by_register) {
        const unsigned rs = (instruction >> 8U) & 0xFU;
        if (rs >= registers.size()) {
            return false;
        }
        amount = registers[rs] & 0xFFU;
    }

    const bool old_carry = (cpsr & kCarryFlag) != 0;
    operand.value = value;
    operand.carry = old_carry;
    operand.carry_valid = amount != 0;

    switch (type) {
    case 0: // LSL
        if (amount == 0) {
            return true;
        }
        if (amount < 32U) {
            operand.value = value << amount;
            operand.carry = ((value >> (32U - amount)) & 1U) != 0;
        } else if (amount == 32U) {
            operand.value = 0;
            operand.carry = (value & 1U) != 0;
        } else {
            operand.value = 0;
            operand.carry = false;
        }
        return true;
    case 1: // LSR
        if (amount == 0 && !by_register) {
            amount = 32U;
            operand.carry_valid = true;
        } else if (amount == 0) {
            return true;
        }
        if (amount < 32U) {
            operand.value = value >> amount;
            operand.carry = ((value >> (amount - 1U)) & 1U) != 0;
        } else {
            operand.value = 0;
            operand.carry = amount == 32U && (value & kNegativeFlag) != 0;
        }
        return true;
    case 2: // ASR
        if (amount == 0 && !by_register) {
            amount = 32U;
            operand.carry_valid = true;
        } else if (amount == 0) {
            return true;
        }
        if (amount < 32U) {
            operand.value = value >> amount;
            if ((value & kNegativeFlag) != 0) {
                operand.value |= 0xFFFFFFFFU << (32U - amount);
            }
            operand.carry = ((value >> (amount - 1U)) & 1U) != 0;
        } else {
            operand.value = (value & kNegativeFlag) != 0 ? 0xFFFFFFFFU : 0U;
            operand.carry = (value & kNegativeFlag) != 0;
        }
        return true;
    case 3: // ROR / RRX
        if (amount == 0 && !by_register) {
            operand.value = (value >> 1U) |
                            (old_carry ? kNegativeFlag : 0U);
            operand.carry = (value & 1U) != 0;
            operand.carry_valid = true;
        } else if (amount == 0) {
            return true;
        } else {
            const unsigned rotation = amount & 0x1FU;
            if (rotation == 0) {
                operand.value = value;
                operand.carry = (value & kNegativeFlag) != 0;
            } else {
                operand.value = rotate_right(value, rotation);
                operand.carry = (operand.value & kNegativeFlag) != 0;
            }
        }
        return true;
    default:
        return false;
    }
}

}  // namespace

Memory::Memory(std::size_t size) : bytes_(size, 0) {}

std::size_t Memory::size_bytes() const noexcept {
    return bytes_.size();
}

bool Memory::contains(std::uint32_t address, std::size_t length) const noexcept {
    const std::size_t offset = static_cast<std::size_t>(address);
    return offset <= bytes_.size() && length <= bytes_.size() - offset;
}

bool Memory::read8(std::uint32_t address, std::uint8_t& value) const noexcept {
    if (!contains(address, 1)) {
        return false;
    }
    value = bytes_[static_cast<std::size_t>(address)];
    return true;
}

bool Memory::write8(std::uint32_t address, std::uint8_t value) noexcept {
    if (!contains(address, 1)) {
        return false;
    }
    bytes_[static_cast<std::size_t>(address)] = value;
    return true;
}

bool Memory::read32(std::uint32_t address, std::uint32_t& value) const noexcept {
    if (!contains(address, 4)) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(address);
    value = static_cast<std::uint32_t>(bytes_[offset]) |
            (static_cast<std::uint32_t>(bytes_[offset + 1]) << 8U) |
            (static_cast<std::uint32_t>(bytes_[offset + 2]) << 16U) |
            (static_cast<std::uint32_t>(bytes_[offset + 3]) << 24U);
    return true;
}

bool Memory::write32(std::uint32_t address, std::uint32_t value) noexcept {
    if (!contains(address, 4)) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(address);
    bytes_[offset] = static_cast<std::uint8_t>(value);
    bytes_[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
    bytes_[offset + 2] = static_cast<std::uint8_t>(value >> 16U);
    bytes_[offset + 3] = static_cast<std::uint8_t>(value >> 24U);
    return true;
}

bool Memory::can_write(std::uint32_t address, std::size_t size) const noexcept {
    return contains(address, size);
}

void Cpu::reset(std::uint32_t entry_point) noexcept {
    registers_.fill(0);
    program_counter_ = entry_point;
    cpsr_ = 0;
}

std::uint32_t Cpu::program_counter() const noexcept {
    return program_counter_;
}

std::uint32_t Cpu::cpsr() const noexcept {
    return cpsr_;
}

bool Cpu::get_register(std::size_t index, std::uint32_t& value) const noexcept {
    if (index >= registers_.size()) {
        return false;
    }
    value = registers_[index];
    return true;
}

bool Cpu::set_register(std::size_t index, std::uint32_t value) noexcept {
    if (index >= registers_.size()) {
        return false;
    }
    registers_[index] = value;
    return true;
}

CpuState Cpu::save_state() const noexcept {
    return {registers_, program_counter_, cpsr_};
}

void Cpu::load_state(const CpuState& state) noexcept {
    registers_ = state.registers;
    program_counter_ = state.program_counter;
    cpsr_ = state.cpsr & kNzcvMask;
}

StepResult Cpu::step(Memory& memory) noexcept {
    return step_impl(memory);
}

StepResult Cpu::step(AddressSpace& memory) noexcept {
    return step_impl(memory);
}

template <typename BackingMemory>
StepResult Cpu::step_impl(BackingMemory& memory) noexcept {
    const std::uint32_t address = program_counter_;
    std::uint32_t instruction = 0;
    if ((address & 3U) != 0 || !fetch_instruction(memory, address, instruction)) {
        return {StepStatus::memory_fault, address, 0};
    }

    const unsigned condition = instruction >> 28U;
    if (condition == 0xFU) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }
    if (!condition_passed(condition, cpsr_)) {
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    if ((instruction & 0x0F000000U) == 0x0F000000U) {
        program_counter_ = address + 4U;
        return {StepStatus::supervisor_call, address, instruction};
    }

    // ARM B and BL use PC+8 as their branch base. BL writes the return
    // address (the following instruction) to LR only after the encoding is
    // accepted.
    if ((instruction & 0x0E000000U) == 0x0A000000U) {
        const bool link = (instruction & 0x01000000U) != 0;
        std::int32_t offset = static_cast<std::int32_t>(instruction & 0x00FFFFFFU);
        if ((instruction & 0x00800000U) != 0) {
            offset -= 0x01000000;
        }
        if (link) {
            registers_[14] = address + 4U;
        }
        program_counter_ = address + 8U +
                           static_cast<std::uint32_t>(offset * 4);
        return {StepStatus::executed, address, instruction};
    }

    // Single data transfer with an immediate 12-bit offset. Register offsets,
    // translated post-index operations, PC operands, and unpredictable
    // writeback overlaps are outside this subset.
    if ((instruction & 0x0C000000U) == 0x04000000U) {
        if ((instruction & 0x02000000U) != 0) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }

        const bool pre_index = (instruction & 0x01000000U) != 0;
        const bool add_offset = (instruction & 0x00800000U) != 0;
        const bool byte_transfer = (instruction & 0x00400000U) != 0;
        const bool writeback_bit = (instruction & 0x00200000U) != 0;
        const bool load = (instruction & 0x00100000U) != 0;
        const unsigned base_index = (instruction >> 16U) & 0xFU;
        const unsigned target_index = (instruction >> 12U) & 0xFU;
        const bool writeback = writeback_bit || !pre_index;

        if ((!pre_index && writeback_bit) || base_index >= registers_.size() ||
            target_index >= registers_.size() ||
            (writeback && base_index == target_index)) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }

        const std::uint32_t base = registers_[base_index];
        const std::uint32_t offset = instruction & 0xFFFU;
        const std::uint32_t adjusted_base =
            add_offset ? base + offset : base - offset;
        const std::uint32_t effective_address = pre_index ? adjusted_base : base;

        if (load) {
            std::uint32_t loaded = 0;
            if (byte_transfer) {
                std::uint8_t byte = 0;
                if (!memory.read8(effective_address, byte)) {
                    return {StepStatus::memory_fault, address, instruction};
                }
                loaded = byte;
            } else if (!memory.read32(effective_address, loaded)) {
                return {StepStatus::memory_fault, address, instruction};
            }
            registers_[target_index] = loaded;
        } else if (byte_transfer) {
            if (!memory.write8(effective_address,
                               static_cast<std::uint8_t>(registers_[target_index]))) {
                return {StepStatus::memory_fault, address, instruction};
            }
        } else if (!memory.write32(effective_address, registers_[target_index])) {
            return {StepStatus::memory_fault, address, instruction};
        }

        if (writeback) {
            registers_[base_index] = adjusted_base;
        }
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    // Supported ARM data-processing operations. Operand2 accepts rotated
    // immediates and immediate/register-controlled shifts. PC operands and
    // encodings outside this subset are rejected before architectural state
    // is changed.
    if ((instruction & 0x0C000000U) != 0) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }

    const unsigned opcode = (instruction >> 21U) & 0xFU;
    const bool set_flags = (instruction & 0x00100000U) != 0;
    const unsigned source_index = (instruction >> 16U) & 0xFU;
    const unsigned destination = (instruction >> 12U) & 0xFU;
    const bool compare = opcode == 0xAU;
    const bool move = opcode == 0xDU || opcode == 0xFU;

    if (opcode != 0x0U && opcode != 0x1U && opcode != 0x2U &&
        opcode != 0x4U && opcode != 0xCU && opcode != 0xDU &&
        opcode != 0xEU && opcode != 0xFU && !compare) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }
    if ((compare && (!set_flags || destination != 0U)) ||
        (move && source_index != 0U) ||
        (!compare && destination >= registers_.size()) ||
        (!move && source_index >= registers_.size())) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }

    ShifterOperand operand;
    if (!decode_operand2(instruction, registers_, cpsr_, operand)) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }
    const std::uint32_t left = move ? 0U : registers_[source_index];
    std::uint32_t result = 0;

    switch (opcode) {
    case 0x0U: result = left & operand.value; break;   // AND
    case 0x1U: result = left ^ operand.value; break;   // EOR
    case 0x2U: result = left - operand.value; break;   // SUB
    case 0x4U: result = left + operand.value; break;   // ADD
    case 0xAU: result = left - operand.value; break;   // CMP
    case 0xCU: result = left | operand.value; break;   // ORR
    case 0xDU: result = operand.value; break;          // MOV
    case 0xEU: result = left & ~operand.value; break;  // BIC
    case 0xFU: result = ~operand.value; break;         // MVN
    default: return {StepStatus::unsupported_instruction, address, instruction};
    }

    // All decoding and validation is complete before either flags or a
    // destination register are modified.
    if (compare) {
        set_sub_flags(cpsr_, left, operand.value, result);
    } else {
        if (set_flags) {
            if (opcode == 0x2U) {
                set_sub_flags(cpsr_, left, operand.value, result);
            } else if (opcode == 0x4U) {
                set_add_flags(cpsr_, left, operand.value, result);
            } else {
                set_nz(cpsr_, result);
                if (operand.carry_valid) {
                    cpsr_ = (cpsr_ & ~kCarryFlag) |
                            (operand.carry ? kCarryFlag : 0U);
                }
            }
        }
        registers_[destination] = result;
    }

    program_counter_ = address + 4U;
    return {StepStatus::executed, address, instruction};
}

RunResult Cpu::run(Memory& memory, std::size_t max_steps) noexcept {
    return run_impl(memory, max_steps);
}

RunResult Cpu::run(AddressSpace& memory, std::size_t max_steps) noexcept {
    return run_impl(memory, max_steps);
}

template <typename BackingMemory>
RunResult Cpu::run_impl(BackingMemory& memory, std::size_t max_steps) noexcept {
    std::size_t steps_executed = 0;
    while (steps_executed < max_steps) {
        const StepResult result = step(memory);
        if (result.status == StepStatus::unsupported_instruction) {
            return {RunStatus::unsupported_instruction, steps_executed,
                    result.address, result.instruction};
        }
        if (result.status == StepStatus::memory_fault) {
            return {RunStatus::memory_fault, steps_executed,
                    result.address, result.instruction};
        }
        ++steps_executed;
        if (result.status == StepStatus::supervisor_call) {
            return {RunStatus::supervisor_call, steps_executed,
                    result.address, result.instruction};
        }
    }
    return {RunStatus::step_limit_reached, steps_executed, program_counter_, 0};
}

}  // namespace aurora
