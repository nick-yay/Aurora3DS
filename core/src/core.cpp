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

struct AdderResult {
    std::uint32_t value;
    std::uint32_t nzcv;
};

// Subtraction is addition of the complement, so C is set when no borrow occurs.
AdderResult add_with_carry(std::uint32_t left, std::uint32_t right,
                           bool carry_in) noexcept {
    const std::uint64_t wide_result = static_cast<std::uint64_t>(left) +
                                      static_cast<std::uint64_t>(right) +
                                      (carry_in ? 1U : 0U);
    const auto result = static_cast<std::uint32_t>(wide_result);
    const bool carry = (wide_result >> 32U) != 0;
    const bool overflow =
        ((~(left ^ right) & (left ^ result) & kNegativeFlag) != 0);
    return {result, nz_flags(result) | (carry ? kCarryFlag : 0U) |
                        (overflow ? kOverflowFlag : 0U)};
}

// Interworking branches may only target word-aligned ARM code: bit 0 selects
// Thumb, which is not modelled, and bit 1 alone is unpredictable.
bool is_arm_target(std::uint32_t target) noexcept {
    return (target & 3U) == 0;
}

struct ShifterOperand {
    std::uint32_t value = 0;
    bool carry = false;
    bool carry_valid = false;
};

bool decode_operand2(std::uint32_t instruction,
                     const std::array<std::uint32_t, 15>& registers,
                     std::uint32_t pc_value,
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
    const std::uint32_t value = rm == 15U ? pc_value : registers[rm];
    const unsigned type = (instruction >> 5U) & 0x3U;
    const bool by_register = (instruction & 0x10U) != 0;
    if (by_register && (instruction & 0x80U) != 0) {
        return false;
    }

    unsigned amount = (instruction >> 7U) & 0x1FU;
    if (by_register) {
        const unsigned rs = (instruction >> 8U) & 0xFU;
        if (rm == 15U || rs == 15U) {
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

    const std::uint32_t pc_value = address + 8U;

    // Single data transfer with an immediate 12-bit or shifted-register offset.
    // Media encodings, translated post-index operations, and unpredictable PC
    // or writeback shapes are outside this subset.
    if ((instruction & 0x0C000000U) == 0x04000000U) {
        const bool register_offset = (instruction & 0x02000000U) != 0;
        if (register_offset &&
            ((instruction & 0x10U) != 0 || (instruction & 0xFU) == 15U)) {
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

        // Only a word load may name PC as its target.
        const bool load_pc = target_index == 15U;
        if ((!pre_index && writeback_bit) ||
            (load_pc && (!load || byte_transfer)) ||
            (writeback && (base_index == 15U || base_index == target_index))) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }

        const std::uint32_t base =
            base_index == 15U ? pc_value : registers_[base_index];
        std::uint32_t offset = instruction & 0xFFFU;
        if (register_offset) {
            ShifterOperand shifted;
            if (!decode_operand2(instruction & ~0x02000000U, registers_, pc_value,
                                 cpsr_, shifted)) {
                return {StepStatus::unsupported_instruction, address, instruction};
            }
            offset = shifted.value;
        }
        const std::uint32_t adjusted_base =
            add_offset ? base + offset : base - offset;
        const std::uint32_t effective_address = pre_index ? adjusted_base : base;

        if (load_pc) {
            std::uint32_t target = 0;
            if ((effective_address & 3U) != 0) {
                return {StepStatus::unsupported_instruction, address, instruction};
            }
            if (!memory.read32(effective_address, target)) {
                return {StepStatus::memory_fault, address, instruction};
            }
            if (!is_arm_target(target)) {
                return {StepStatus::unsupported_instruction, address, instruction};
            }
            if (writeback) {
                registers_[base_index] = adjusted_base;
            }
            program_counter_ = target;
            return {StepStatus::executed, address, instruction};
        }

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

    // LDM/STM. Every access is validated before memory or registers change.
    if ((instruction & 0x0E000000U) == 0x08000000U) {
        const bool before = (instruction & 0x01000000U) != 0;
        const bool up = (instruction & 0x00800000U) != 0;
        const bool user_or_exception_form = (instruction & 0x00400000U) != 0;
        const bool writeback = (instruction & 0x00200000U) != 0;
        const bool load = (instruction & 0x00100000U) != 0;
        const unsigned base_index = (instruction >> 16U) & 0xFU;
        const std::uint32_t list = instruction & 0xFFFFU;
        const bool pc_in_list = (list & 0x8000U) != 0;
        const bool base_in_list = (list & (1U << base_index)) != 0;
        const bool base_is_lowest = (list & ((1U << base_index) - 1U)) == 0;

        if (user_or_exception_form || list == 0 || base_index == 15U ||
            (!load && pc_in_list) ||
            (writeback && base_in_list && (load || !base_is_lowest))) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        const std::uint32_t base = registers_[base_index];
        if ((base & 3U) != 0) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }

        std::uint32_t size = 0;
        for (unsigned index = 0; index < 16U; ++index) {
            size += ((list >> index) & 1U) * 4U;
        }
        const std::uint32_t final_base = up ? base + size : base - size;
        // Registers always occupy ascending addresses, lowest register first.
        const std::uint32_t first_address =
            (up ? base : final_base) + (before == up ? 4U : 0U);

        std::array<std::uint32_t, 16> values{};
        std::uint32_t transfer_address = first_address;
        for (unsigned index = 0; index < 16U; ++index) {
            if ((list & (1U << index)) == 0) {
                continue;
            }
            const bool accessible =
                load ? static_cast<bool>(
                           memory.read32(transfer_address, values[index]))
                     : memory.can_write(transfer_address, 4);
            if (!accessible) {
                return {StepStatus::memory_fault, address, instruction};
            }
            transfer_address += 4U;
        }
        if (load && pc_in_list && !is_arm_target(values[15])) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }

        transfer_address = first_address;
        for (unsigned index = 0; index < registers_.size(); ++index) {
            if ((list & (1U << index)) == 0) {
                continue;
            }
            if (load) {
                registers_[index] = values[index];
            } else if (!memory.write32(transfer_address, registers_[index])) {
                return {StepStatus::memory_fault, address, instruction};
            }
            transfer_address += 4U;
        }
        if (writeback) {
            registers_[base_index] = final_base;
        }
        program_counter_ = load && pc_in_list ? values[15] : address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    if ((instruction & 0x0C000000U) != 0) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }

    // BX and BLX (register).
    if ((instruction & 0x0FFFFFD0U) == 0x012FFF10U) {
        const bool link = (instruction & 0x20U) != 0;
        const unsigned rm = instruction & 0xFU;
        if (link && rm == 15U) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        const std::uint32_t target = rm == 15U ? pc_value : registers_[rm];
        if (!is_arm_target(target)) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        if (link) {
            registers_[14] = address + 4U;
        }
        program_counter_ = target;
        return {StepStatus::executed, address, instruction};
    }

    // MUL and MULS. MULS leaves C and V unchanged.
    if ((instruction & 0x0FE000F0U) == 0x00000090U) {
        const unsigned destination = (instruction >> 16U) & 0xFU;
        const unsigned rs = (instruction >> 8U) & 0xFU;
        const unsigned rm = instruction & 0xFU;
        if ((instruction & 0x0000F000U) != 0 || destination == 15U ||
            rs == 15U || rm == 15U) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        const std::uint32_t product = registers_[rm] * registers_[rs];
        registers_[destination] = product;
        if ((instruction & 0x00100000U) != 0) {
            set_nz(cpsr_, product);
        }
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    // The rest of the multiply and extra load/store space is not implemented.
    if ((instruction & 0x02000090U) == 0x00000090U) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }

    // ARM data-processing operations. Operand2 accepts rotated immediates and
    // immediate/register-controlled shifts. Unpredictable PC forms and
    // encodings outside this subset are rejected before architectural state
    // is changed.
    const unsigned opcode = (instruction >> 21U) & 0xFU;
    const bool set_flags = (instruction & 0x00100000U) != 0;
    const unsigned source_index = (instruction >> 16U) & 0xFU;
    const unsigned destination = (instruction >> 12U) & 0xFU;
    const bool compare = opcode >= 0x8U && opcode <= 0xBU;
    const bool move = opcode == 0xDU || opcode == 0xFU;
    const bool arithmetic = (opcode >= 0x2U && opcode <= 0x7U) ||
                            opcode == 0xAU || opcode == 0xBU;
    const bool writes_pc = !compare && destination == 15U;
    const bool register_shift = (instruction & 0x02000010U) == 0x10U;

    // MSR, MRS, CLZ and the other miscellaneous encodings are compares
    // without S. MOVS pc and friends would restore an unmodelled SPSR.
    if ((compare && (!set_flags || destination != 0U)) ||
        (move && source_index != 0U) || (writes_pc && set_flags) ||
        (register_shift && (writes_pc || source_index == 15U))) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }

    ShifterOperand operand;
    if (!decode_operand2(instruction, registers_, pc_value, cpsr_, operand)) {
        return {StepStatus::unsupported_instruction, address, instruction};
    }
    const std::uint32_t left =
        source_index == 15U ? pc_value : registers_[source_index];
    const bool carry_in = (cpsr_ & kCarryFlag) != 0;
    std::uint32_t result = 0;
    AdderResult sum{};

    switch (opcode) {
    case 0x0U:                                                      // AND
    case 0x8U: result = left & operand.value; break;                // TST
    case 0x1U:                                                      // EOR
    case 0x9U: result = left ^ operand.value; break;                // TEQ
    case 0x2U:                                                      // SUB
    case 0xAU: sum = add_with_carry(left, ~operand.value, true); break;  // CMP
    case 0x3U: sum = add_with_carry(~left, operand.value, true); break;  // RSB
    case 0x4U:                                                      // ADD
    case 0xBU: sum = add_with_carry(left, operand.value, false); break;  // CMN
    case 0x5U: sum = add_with_carry(left, operand.value, carry_in); break;  // ADC
    case 0x6U: sum = add_with_carry(left, ~operand.value, carry_in); break; // SBC
    case 0x7U: sum = add_with_carry(~left, operand.value, carry_in); break; // RSC
    case 0xCU: result = left | operand.value; break;                // ORR
    case 0xDU: result = operand.value; break;                       // MOV
    case 0xEU: result = left & ~operand.value; break;               // BIC
    case 0xFU: result = ~operand.value; break;                      // MVN
    default: return {StepStatus::unsupported_instruction, address, instruction};
    }
    if (arithmetic) {
        result = sum.value;
    }

    // All decoding and validation is complete before either flags or a
    // destination register are modified.
    if (set_flags) {
        if (arithmetic) {
            cpsr_ = (cpsr_ & ~kNzcvMask) | sum.nzcv;
        } else {
            set_nz(cpsr_, result);
            if (operand.carry_valid) {
                cpsr_ = (cpsr_ & ~kCarryFlag) |
                        (operand.carry ? kCarryFlag : 0U);
            }
        }
    }
    if (writes_pc) {
        // Unlike BX, data-processing writes to PC never interwork.
        program_counter_ = result & ~3U;
    } else {
        if (!compare) {
            registers_[destination] = result;
        }
        program_counter_ = address + 4U;
    }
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
