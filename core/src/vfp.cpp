#include "vfp.hpp"

#include <cmath>
#include <cstring>
#include <limits>

namespace aurora::vfp {
namespace {

static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);
static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);

template <typename Value>
struct Format;

template <>
struct Format<float> {
    using Bits = std::uint32_t;
    static constexpr Bits sign = 0x80000000U;
    static constexpr Bits default_nan = 0x7FC00000U;

    static Bits load(const Registers& registers, unsigned index) noexcept {
        return registers[index];
    }
    static void store(Registers& registers, unsigned index, Bits bits) noexcept {
        registers[index] = bits;
    }
};

template <>
struct Format<double> {
    using Bits = std::uint64_t;
    static constexpr Bits sign = 0x8000000000000000ULL;
    static constexpr Bits default_nan = 0x7FF8000000000000ULL;

    static Bits load(const Registers& registers, unsigned index) noexcept {
        return registers[index * 2U] |
               (static_cast<Bits>(registers[index * 2U + 1U]) << 32U);
    }
    static void store(Registers& registers, unsigned index, Bits bits) noexcept {
        registers[index * 2U] = static_cast<std::uint32_t>(bits);
        registers[index * 2U + 1U] = static_cast<std::uint32_t>(bits >> 32U);
    }
};

template <typename Value>
Value flush(Value value) noexcept {
    return std::fpclassify(value) == FP_SUBNORMAL ? std::copysign(Value{0}, value)
                                                  : value;
}

template <typename Value>
Value read(const Registers& registers, unsigned index) noexcept {
    const auto bits = Format<Value>::load(registers, index);
    Value value;
    std::memcpy(&value, &bits, sizeof(value));
    return flush(value);
}

template <typename Value>
void write(Registers& registers, unsigned index, Value value) noexcept {
    value = flush(value);
    typename Format<Value>::Bits bits;
    std::memcpy(&bits, &value, sizeof(bits));
    Format<Value>::store(registers, index,
                         std::isnan(value) ? Format<Value>::default_nan : bits);
}

template <typename Value>
std::uint32_t compare(Value left, Value right) noexcept {
    if (std::isnan(left) || std::isnan(right)) {
        return 0x30000000U;
    }
    if (left == right) {
        return 0x60000000U;
    }
    return left < right ? 0x80000000U : 0x20000000U;
}

// Rounds toward zero and saturates; NaN converts to zero.
template <typename Integer>
std::uint32_t to_integer(double value) noexcept {
    using Limits = std::numeric_limits<Integer>;
    if (std::isnan(value)) {
        return 0;
    }
    if (value <= static_cast<double>(Limits::min())) {
        return static_cast<std::uint32_t>(Limits::min());
    }
    if (value >= static_cast<double>(Limits::max())) {
        return static_cast<std::uint32_t>(Limits::max());
    }
    return static_cast<std::uint32_t>(static_cast<Integer>(value));
}

template <typename Value>
bool execute(std::uint32_t instruction, unsigned vd, unsigned vn, unsigned vm,
             unsigned single_d, unsigned single_m, Registers& registers,
             std::uint32_t& fpscr) noexcept {
    using F = Format<Value>;
    const bool bit6 = (instruction & 0x40U) != 0;
    const bool bit7 = (instruction & 0x80U) != 0;
    const bool runfast = (fpscr & kRunFast) == kRunFast;
    // Bits 23, 21, and 20.
    const unsigned operation =
        ((instruction >> 21U) & 4U) | ((instruction >> 20U) & 3U);

    if (operation != 7U) {
        if (!runfast) {
            return false;
        }
        const Value left = read<Value>(registers, vn);
        const Value right = read<Value>(registers, vm);
        Value result;
        if (operation == 0U) {  // VMLA and VMLS round the product separately.
            const Value product = flush(static_cast<Value>(left * right));
            const Value accumulator = read<Value>(registers, vd);
            result = bit6 ? accumulator - product : accumulator + product;
        } else if (operation == 2U && !bit6) {
            result = left * right;
        } else if (operation == 3U) {
            result = bit6 ? left - right : left + right;
        } else if (operation == 4U && !bit6) {
            result = left / right;
        } else {
            return false;
        }
        write(registers, vd, result);
        return true;
    }

    if (!bit6) {
        return false;
    }
    const unsigned extension = (instruction >> 16U) & 0xFU;
    // VMOV, VABS, and VNEG only move bits, whatever the FPSCR says.
    if (extension == 0U || (extension == 1U && !bit7)) {
        typename F::Bits bits = F::load(registers, vm);
        if (extension == 1U) {
            bits ^= F::sign;
        } else if (bit7) {
            bits &= static_cast<typename F::Bits>(~F::sign);
        }
        F::store(registers, vd, bits);
        return true;
    }
    if (!runfast) {
        return false;
    }

    switch (extension) {
    case 0x1U:  // VSQRT
        write(registers, vd, std::sqrt(read<Value>(registers, vm)));
        return true;
    case 0x4U:  // VCMP and VCMPE
    case 0x5U: {
        if (extension == 0x5U && (instruction & 0x2FU) != 0) {
            return false;
        }
        const Value right = extension == 0x5U ? Value{0} : read<Value>(registers, vm);
        fpscr = (fpscr & 0x0FFFFFFFU) | compare(read<Value>(registers, vd), right);
        return true;
    }
    case 0x8U: {  // VCVT from integer
        const std::uint32_t integer = registers[single_m];
        write(registers, vd,
              bit7 ? static_cast<Value>(static_cast<std::int32_t>(integer))
                   : static_cast<Value>(integer));
        return true;
    }
    case 0xCU:  // VCVT to integer. VCVTR (bit 7 clear) is not supported.
    case 0xDU: {
        if (!bit7) {
            return false;
        }
        const double value = read<Value>(registers, vm);
        registers[single_d] = extension == 0xDU ? to_integer<std::int32_t>(value)
                                                : to_integer<std::uint32_t>(value);
        return true;
    }
    default:
        return false;
    }
}

}  // namespace

bool is_supported_fpscr(std::uint32_t value) noexcept {
    // Condition flags, the mode, and cumulative exception flags.
    return (value & ~(0xF0000000U | kRunFast | 0x9FU)) == 0;
}

bool execute_data_processing(std::uint32_t instruction, Registers& registers,
                             std::uint32_t& fpscr) noexcept {
    const bool is_double = (instruction & 0x100U) != 0;
    const unsigned d = (instruction >> 12U) & 0xFU;
    const unsigned n = (instruction >> 16U) & 0xFU;
    const unsigned m = instruction & 0xFU;
    const unsigned d_bit = (instruction >> 22U) & 1U;
    const unsigned n_bit = (instruction >> 7U) & 1U;
    const unsigned m_bit = (instruction >> 5U) & 1U;
    const unsigned single_d = d * 2U + d_bit;
    const unsigned single_m = m * 2U + m_bit;

    const bool one_operand = (instruction & 0x00B00000U) == 0x00B00000U;
    const unsigned extension = n;

    // VCVT between precisions names one register of each kind.
    if (one_operand && extension == 7U && (instruction & 0xC0U) == 0xC0U) {
        if ((fpscr & kRunFast) != kRunFast) {
            return false;
        }
        if (is_double) {
            if (m_bit != 0) {
                return false;
            }
            write(registers, single_d, static_cast<float>(read<double>(registers, m)));
        } else {
            if (d_bit != 0) {
                return false;
            }
            write(registers, d, static_cast<double>(read<float>(registers, single_m)));
        }
        return true;
    }

    if (!is_double) {
        return execute<float>(instruction, single_d, n * 2U + n_bit, single_m,
                              single_d, single_m, registers, fpscr);
    }
    // VFPv2 has d0-d15 only, so the extra bit of a double register must be 0.
    const bool integer_source = one_operand && extension == 0x8U;
    const bool integer_target = one_operand && (extension == 0xCU || extension == 0xDU);
    if ((d_bit != 0 && !integer_target) || (m_bit != 0 && !integer_source) ||
        (n_bit != 0 && !one_operand)) {
        return false;
    }
    return execute<double>(instruction, d, n, m, single_d, single_m, registers, fpscr);
}

}  // namespace aurora::vfp
