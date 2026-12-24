#include <aurora/core.hpp>

#include "vfp.hpp"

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

bool Memory::read16(std::uint32_t address, std::uint16_t& value) const noexcept {
    if (!contains(address, 2)) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(address);
    value = static_cast<std::uint16_t>(bytes_[offset] | (bytes_[offset + 1] << 8U));
    return true;
}

bool Memory::write16(std::uint32_t address, std::uint16_t value) noexcept {
    if (!contains(address, 2)) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(address);
    bytes_[offset] = static_cast<std::uint8_t>(value);
    bytes_[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
    return true;
}

bool Memory::can_write(std::uint32_t address, std::size_t size) const noexcept {
    return contains(address, size);
}

void Cpu::reset(std::uint32_t entry_point) noexcept {
    CpuState state;
    state.program_counter = entry_point;
    load_state(state);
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
    return {registers_, program_counter_, cpsr_, vfp_registers_, fpscr_,
            thread_pointer_};
}

void Cpu::load_state(const CpuState& state) noexcept {
    registers_ = state.registers;
    program_counter_ = state.program_counter;
    cpsr_ = state.cpsr & kNzcvMask;
    vfp_registers_ = state.vfp_registers;
    fpscr_ = state.fpscr;
    thread_pointer_ = state.thread_pointer;
    exclusive_ = false;
}

StepResult Cpu::step(Memory& memory) noexcept {
    return step_impl(memory);
}

StepResult Cpu::step(AddressSpace& memory) noexcept {
    return step_impl(memory);
}

// Completes an instruction that does not write PC itself.
StepResult Cpu::finish(StepStatus status, std::uint32_t address,
                       std::uint32_t instruction) noexcept {
    if (status == StepStatus::executed) {
        program_counter_ = address + 4U;
    }
    return {status, address, instruction};
}

// MUL, MLA, UMULL, UMLAL, SMULL, and SMLAL. Flag-setting forms leave C and V
// unchanged.
StepStatus Cpu::execute_multiply(std::uint32_t instruction) noexcept {
    const unsigned operation = (instruction >> 21U) & 7U;
    const unsigned high = (instruction >> 16U) & 0xFU;  // Rd of MUL and MLA.
    const unsigned low = (instruction >> 12U) & 0xFU;   // Accumulator of MLA.
    const unsigned rs = (instruction >> 8U) & 0xFU;
    const unsigned rm = instruction & 0xFU;
    const bool set_flags = (instruction & 0x00100000U) != 0;
    const bool is_long = operation >= 4U;
    if (operation == 2U || operation == 3U || high == 15U || low == 15U ||
        rs == 15U || rm == 15U || (operation == 0U && low != 0U) ||
        (is_long && high == low)) {
        return StepStatus::unsupported_instruction;
    }

    if (!is_long) {
        const std::uint32_t result = registers_[rm] * registers_[rs] +
                                     (operation == 1U ? registers_[low] : 0U);
        registers_[high] = result;
        if (set_flags) {
            set_nz(cpsr_, result);
        }
        return StepStatus::executed;
    }

    std::uint64_t result =
        operation >= 6U
            ? static_cast<std::uint64_t>(
                  static_cast<std::int64_t>(static_cast<std::int32_t>(registers_[rm])) *
                  static_cast<std::int32_t>(registers_[rs]))
            : static_cast<std::uint64_t>(registers_[rm]) * registers_[rs];
    if ((operation & 1U) != 0) {
        result += (static_cast<std::uint64_t>(registers_[high]) << 32U) | registers_[low];
    }
    registers_[low] = static_cast<std::uint32_t>(result);
    registers_[high] = static_cast<std::uint32_t>(result >> 32U);
    if (set_flags) {
        cpsr_ = (cpsr_ & ~(kNegativeFlag | kZeroFlag)) |
                (registers_[high] & kNegativeFlag) | (result == 0 ? kZeroFlag : 0U);
    }
    return StepStatus::executed;
}

// SXTB, SXTH, UXTB, UXTH and their accumulating forms.
StepStatus Cpu::execute_media(std::uint32_t instruction) noexcept {
    const unsigned rn = (instruction >> 16U) & 0xFU;
    const unsigned rd = (instruction >> 12U) & 0xFU;
    const unsigned rm = instruction & 0xFU;
    if ((instruction & 0x0FA003F0U) != 0x06A00070U || rd == 15U || rm == 15U) {
        return StepStatus::unsupported_instruction;
    }
    const std::uint32_t value =
        rotate_right(registers_[rm], ((instruction >> 10U) & 3U) * 8U);
    const bool is_unsigned = (instruction & 0x00400000U) != 0;
    const std::uint32_t sign = (instruction & 0x00100000U) != 0 ? 0x8000U : 0x80U;
    std::uint32_t result = value & (sign * 2U - 1U);
    if (!is_unsigned) {
        result = (result ^ sign) - sign;
    }
    registers_[rd] = result + (rn == 15U ? 0U : registers_[rn]);
    return StepStatus::executed;
}

// LDREX and STREX. The monitor remembers one address; every STREX and every
// context switch clears it.
template <typename BackingMemory>
StepStatus Cpu::execute_exclusive(BackingMemory& memory,
                                  std::uint32_t instruction) noexcept {
    const unsigned rn = (instruction >> 16U) & 0xFU;
    const unsigned rd = (instruction >> 12U) & 0xFU;
    const unsigned rt = instruction & 0xFU;
    const bool load = (instruction & 0x0FF00FFFU) == 0x01900F9FU;
    const bool store = (instruction & 0x0FF00FF0U) == 0x01800F90U;
    if ((!load && !store) || rn == 15U || rd == 15U ||
        (store && (rt == 15U || rd == rn || rd == rt)) ||
        (registers_[rn] & 3U) != 0) {
        return StepStatus::unsupported_instruction;
    }

    const std::uint32_t target = registers_[rn];
    if (load) {
        std::uint32_t value = 0;
        if (!memory.read32(target, value)) {
            return StepStatus::memory_fault;
        }
        registers_[rd] = value;
        exclusive_ = true;
        exclusive_address_ = target;
        return StepStatus::executed;
    }
    const bool owned = exclusive_ && exclusive_address_ == target;
    if (owned && !memory.write32(target, registers_[rt])) {
        return StepStatus::memory_fault;
    }
    exclusive_ = false;
    registers_[rd] = owned ? 0U : 1U;
    return StepStatus::executed;
}

// LDRH, STRH, LDRSB, LDRSH, LDRD, and STRD.
template <typename BackingMemory>
StepStatus Cpu::execute_extra_transfer(BackingMemory& memory,
                                       std::uint32_t instruction) noexcept {
    const bool pre_index = (instruction & 0x01000000U) != 0;
    const bool add_offset = (instruction & 0x00800000U) != 0;
    const bool immediate_offset = (instruction & 0x00400000U) != 0;
    const bool writeback_bit = (instruction & 0x00200000U) != 0;
    const bool load_bit = (instruction & 0x00100000U) != 0;
    const unsigned rn = (instruction >> 16U) & 0xFU;
    const unsigned rt = (instruction >> 12U) & 0xFU;
    const unsigned rm = instruction & 0xFU;
    const unsigned kind = (instruction >> 5U) & 3U;
    const bool doubleword = !load_bit && kind != 1U;
    const bool writeback = writeback_bit || !pre_index;

    if ((!pre_index && writeback_bit) || rt == 15U ||
        (doubleword && ((rt & 1U) != 0 || rt == 14U)) ||
        (writeback && (rn == 15U || rn == rt || (doubleword && rn == rt + 1U))) ||
        (!immediate_offset && ((instruction & 0xF00U) != 0 || rm == 15U ||
                               (doubleword && kind == 2U &&
                                (rm == rt || rm == rt + 1U))))) {
        return StepStatus::unsupported_instruction;
    }

    const std::uint32_t base = rn == 15U ? program_counter_ + 8U : registers_[rn];
    const std::uint32_t offset =
        immediate_offset ? ((instruction >> 4U) & 0xF0U) | rm : registers_[rm];
    const std::uint32_t adjusted = add_offset ? base + offset : base - offset;
    const std::uint32_t target = pre_index ? adjusted : base;

    if (doubleword) {
        if ((target & 3U) != 0) {
            return StepStatus::unsupported_instruction;
        }
        if (kind == 2U) {
            std::uint32_t first = 0;
            std::uint32_t second = 0;
            if (!memory.read32(target, first) || !memory.read32(target + 4U, second)) {
                return StepStatus::memory_fault;
            }
            registers_[rt] = first;
            registers_[rt + 1U] = second;
        } else if (!memory.can_write(target, 8) ||
                   !memory.write32(target, registers_[rt]) ||
                   !memory.write32(target + 4U, registers_[rt + 1U])) {
            return StepStatus::memory_fault;
        }
    } else if (!load_bit) {
        if (!memory.write16(target, static_cast<std::uint16_t>(registers_[rt]))) {
            return StepStatus::memory_fault;
        }
    } else if (kind == 2U) {
        std::uint8_t value = 0;
        if (!memory.read8(target, value)) {
            return StepStatus::memory_fault;
        }
        registers_[rt] = (value ^ 0x80U) - 0x80U;
    } else {
        std::uint16_t value = 0;
        if (!memory.read16(target, value)) {
            return StepStatus::memory_fault;
        }
        registers_[rt] = kind == 3U ? (value ^ 0x8000U) - 0x8000U : value;
    }
    if (writeback) {
        registers_[rn] = adjusted;
    }
    return StepStatus::executed;
}

// VLDR, VSTR, VLDM, VSTM, and the two-register form of VMOV.
template <typename BackingMemory>
StepStatus Cpu::execute_vfp_transfer(BackingMemory& memory,
                                     std::uint32_t instruction) noexcept {
    const unsigned rn = (instruction >> 16U) & 0xFU;
    const unsigned vd = (instruction >> 12U) & 0xFU;
    const bool load = (instruction & 0x00100000U) != 0;

    if ((instruction & 0x0FE00FF0U) == 0x0C400B10U) {
        const unsigned low = (instruction & 0xFU) * 2U;
        if (rn == 15U || vd == 15U || (load && rn == vd)) {
            return StepStatus::unsupported_instruction;
        }
        if (load) {
            registers_[vd] = vfp_registers_[low];
            registers_[rn] = vfp_registers_[low + 1U];
        } else {
            vfp_registers_[low] = registers_[vd];
            vfp_registers_[low + 1U] = registers_[rn];
        }
        return StepStatus::executed;
    }

    const bool before = (instruction & 0x01000000U) != 0;
    const bool up = (instruction & 0x00800000U) != 0;
    const bool writeback = (instruction & 0x00200000U) != 0;
    const bool is_double = (instruction & 0x100U) != 0;
    const unsigned d_bit = (instruction >> 22U) & 1U;
    const std::uint32_t words = instruction & 0xFFU;
    const bool single_transfer = before && !writeback;
    const bool increment_after = !before && up;
    const bool decrement_before = before && !up && writeback;
    if ((instruction & 0xE00U) != 0xA00U || (is_double && d_bit != 0) ||
        (!single_transfer && !increment_after && !decrement_before) ||
        (rn == 15U && !(single_transfer && load))) {
        return StepStatus::unsupported_instruction;
    }

    const std::uint32_t count = single_transfer ? (is_double ? 2U : 1U) : words;
    const unsigned first = vd * 2U + (is_double ? 0U : d_bit);
    // An odd word count with double registers is the obsolete FLDMX/FSTMX.
    if (count == 0 || (is_double && (count & 1U) != 0) ||
        first + count > vfp_registers_.size()) {
        return StepStatus::unsupported_instruction;
    }

    const std::uint32_t base = rn == 15U ? program_counter_ + 8U : registers_[rn];
    const std::uint32_t adjusted = up ? base + words * 4U : base - words * 4U;
    const std::uint32_t start = before ? adjusted : base;
    if ((start & 3U) != 0) {
        return StepStatus::unsupported_instruction;
    }
    if (load) {
        vfp::Registers loaded{};
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!memory.read32(start + index * 4U, loaded[index])) {
                return StepStatus::memory_fault;
            }
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            vfp_registers_[first + index] = loaded[index];
        }
    } else {
        if (!memory.can_write(start, count * 4U)) {
            return StepStatus::memory_fault;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!memory.write32(start + index * 4U, vfp_registers_[first + index])) {
                return StepStatus::memory_fault;
            }
        }
    }
    if (writeback) {
        registers_[rn] = adjusted;
    }
    return StepStatus::executed;
}

// VFP data processing, VMOV, VMRS, VMSR, and the CP15 operations that user
// code may issue: barriers and the read-only thread pointer.
StepStatus Cpu::execute_coprocessor(std::uint32_t instruction) noexcept {
    const unsigned rt = (instruction >> 12U) & 0xFU;
    if ((instruction & 0x0F000E10U) == 0x0E000A00U) {
        return vfp::execute_data_processing(instruction, vfp_registers_, fpscr_)
                   ? StepStatus::executed
                   : StepStatus::unsupported_instruction;
    }
    // VMRS APSR_nzcv, fpscr. Reading FPSCR into a register would expose the
    // cumulative exception flags, which are not modelled.
    if ((instruction & 0x0FFFFFFFU) == 0x0EF1FA10U) {
        cpsr_ = (cpsr_ & ~kNzcvMask) | (fpscr_ & kNzcvMask);
        return StepStatus::executed;
    }
    if (rt == 15U) {
        return StepStatus::unsupported_instruction;
    }
    if ((instruction & 0x0FE00F7FU) == 0x0E000A10U) {  // VMOV core <-> single
        const unsigned single =
            ((instruction >> 16U) & 0xFU) * 2U + ((instruction >> 7U) & 1U);
        if ((instruction & 0x00100000U) != 0) {
            registers_[rt] = vfp_registers_[single];
        } else {
            vfp_registers_[single] = registers_[rt];
        }
        return StepStatus::executed;
    }
    if ((instruction & 0x0FFF0FFFU) == 0x0EE10A10U) {  // VMSR
        if (!vfp::is_supported_fpscr(registers_[rt])) {
            return StepStatus::unsupported_instruction;
        }
        fpscr_ = registers_[rt];
        return StepStatus::executed;
    }
    switch (instruction & 0x0FFF0FFFU) {
    case 0x0E070FBAU:  // Data memory barrier
    case 0x0E070F9AU:  // Data synchronization barrier
        return StepStatus::executed;
    case 0x0E1D0F70U:  // Read the user read-only thread ID register
        registers_[rt] = thread_pointer_;
        return StepStatus::executed;
    default:
        return StepStatus::unsupported_instruction;
    }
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
        if (instruction != 0xF57FF01FU) {  // CLREX
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        exclusive_ = false;
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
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

    if ((instruction & 0x0E000010U) == 0x06000010U) {
        return finish(execute_media(instruction), address, instruction);
    }

    // Single data transfer with an immediate 12-bit or shifted-register offset.
    // Translated post-index operations and unpredictable PC or writeback shapes
    // are outside this subset.
    if ((instruction & 0x0C000000U) == 0x04000000U) {
        const bool register_offset = (instruction & 0x02000000U) != 0;
        if (register_offset && (instruction & 0xFU) == 15U) {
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
        for (unsigned index = 0; index < 16U; ++index) {
            if ((list & (1U << index)) == 0) {
                continue;
            }
            if (load) {
                if (index != 15U) {
                    registers_[index] = values[index];
                }
            } else {
                // The architecture lets an implementation store PC as +8 or +12.
                const std::uint32_t value =
                    index == 15U ? address + 8U : registers_[index];
                if (!memory.write32(transfer_address, value)) {
                    return {StepStatus::memory_fault, address, instruction};
                }
            }
            transfer_address += 4U;
        }
        if (writeback) {
            registers_[base_index] = final_base;
        }
        program_counter_ = load && pc_in_list ? values[15] : address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    if ((instruction & 0x0E000000U) == 0x0C000000U) {
        return finish(execute_vfp_transfer(memory, instruction), address, instruction);
    }
    if ((instruction & 0x0F000000U) == 0x0E000000U) {
        return finish(execute_coprocessor(instruction), address, instruction);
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

    // Multiplies, exclusives, and halfword or doubleword transfers.
    if ((instruction & 0x02000090U) == 0x00000090U) {
        if ((instruction & 0x60U) != 0) {
            return finish(execute_extra_transfer(memory, instruction), address,
                          instruction);
        }
        if ((instruction & 0x01000000U) != 0) {
            return finish(execute_exclusive(memory, instruction), address, instruction);
        }
        return finish(execute_multiply(instruction), address, instruction);
    }

    // CLZ
    if ((instruction & 0x0FFF0FF0U) == 0x016F0F10U) {
        const unsigned target = (instruction >> 12U) & 0xFU;
        const unsigned rm = instruction & 0xFU;
        if (target == 15U || rm == 15U) {
            return {StepStatus::unsupported_instruction, address, instruction};
        }
        std::uint32_t count = 0;
        while (count < 32U && ((registers_[rm] << count) & kNegativeFlag) == 0) {
            ++count;
        }
        registers_[target] = count;
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
    }

    if ((instruction & 0x0FFFFFFFU) == 0x0320F000U) {  // NOP
        program_counter_ = address + 4U;
        return {StepStatus::executed, address, instruction};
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

    // MSR, MRS and the other miscellaneous encodings are compares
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
