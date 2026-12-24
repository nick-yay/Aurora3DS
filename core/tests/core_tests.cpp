#include <aurora/core.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void test_bounded_little_endian_memory() {
    aurora::Memory memory(8);
    check(memory.write32(1, 0xA1B2C3D4U), "write32 accepts an in-bounds unaligned address");

    std::uint32_t word = 0;
    check(memory.read32(1, word) && word == 0xA1B2C3D4U, "read32 is little-endian");
    std::uint8_t byte = 0;
    check(memory.read8(4, byte) && byte == 0xA1U, "read8 sees the high byte of the word");

    word = 0x12345678U;
    check(!memory.read32(5, word), "read32 rejects an access crossing the end");
    check(word == 0x12345678U, "failed read leaves its output unchanged");
    check(!memory.write32(5, 0), "write32 rejects an access crossing the end");
    check(!memory.write8(8, 1), "write address equal to size is out of bounds");
}

void test_mov_add_and_rotated_immediate() {
    aurora::Memory memory(12);
    check(memory.write32(0, 0xE3A00007U), "write MOV r0, #7");
    check(memory.write32(4, 0xE2800005U), "write ADD r0, r0, #5");
    check(memory.write32(8, 0xE3A014FFU), "write MOV r1, rotated immediate");

    aurora::Cpu cpu;
    cpu.reset();
    const aurora::RunResult result = cpu.run(memory, 3);
    check(result.status == aurora::RunStatus::step_limit_reached, "run stops at its instruction budget");
    check(result.steps_executed == 3 && result.address == 12, "run reports the budget and next PC");

    std::uint32_t value = 0;
    check(cpu.get_register(0, value) && value == 12, "MOV and ADD update r0");
    check(cpu.get_register(1, value) && value == 0xFF000000U, "rotated ARM immediate is decoded");
    check(cpu.program_counter() == 12, "ordinary instructions advance PC by four");
}

void test_immediate_data_processing_and_flags() {
    aurora::Memory memory(68);
    check(memory.write32(0, 0xE3A000F0U), "write MOV r0, #0xF0");
    check(memory.write32(4, 0xE200100FU), "write AND immediate");
    check(memory.write32(8, 0xE22020FFU), "write EOR immediate");
    check(memory.write32(12, 0xE380300FU), "write ORR immediate");
    check(memory.write32(16, 0xE3C04030U), "write BIC immediate");
    check(memory.write32(20, 0xE3E050F0U), "write MVN immediate");
    check(memory.write32(24, 0xE2406010U), "write SUB immediate");
    check(memory.write32(28, 0xE35000F0U), "write CMP immediate");
    check(memory.write32(32, 0xE3B07102U), "write MOVS with a rotated immediate");
    check(memory.write32(36, 0xE3E08000U), "write MVN r8, #0");
    check(memory.write32(40, 0xE2988001U), "write ADDS r8, r8, #1");
    check(memory.write32(44, 0xE3E0A102U), "write MVN r10, #0x80000000");
    check(memory.write32(48, 0xE29AA001U), "write ADDS across signed maximum");
    check(memory.write32(52, 0x63A0B001U), "write MOVVS r11, #1");
    check(memory.write32(56, 0x73A0C001U), "write MOVVC r12, #1");
    check(memory.write32(60, 0xA3A0D001U), "write MOVGE r13, #1");
    check(memory.write32(64, 0xB3A0E001U), "write MOVLT r14, #1");

    aurora::Cpu cpu;
    cpu.reset();
    const aurora::RunResult first = cpu.run(memory, 9);
    check(first.status == aurora::RunStatus::step_limit_reached && first.address == 36,
          "data-processing instructions run through MOVS");
    std::uint32_t value = 0;
    check(cpu.get_register(1, value) && value == 0, "AND immediate writes its result");
    check(cpu.get_register(2, value) && value == 0x0FU, "EOR immediate writes its result");
    check(cpu.get_register(3, value) && value == 0xFFU, "ORR immediate writes its result");
    check(cpu.get_register(4, value) && value == 0xC0U, "BIC immediate writes its result");
    check(cpu.get_register(5, value) && value == 0xFFFFFF0FU,
          "MVN immediate complements the expanded immediate");
    check(cpu.get_register(6, value) && value == 0xE0U, "SUB immediate writes its result");
    check(cpu.cpsr() == 0xA0000000U,
          "MOVS sets N and shifter carry while preserving V");

    const aurora::RunResult second = cpu.run(memory, 2);
    check(second.status == aurora::RunStatus::step_limit_reached && second.address == 44,
          "unsigned-wrap arithmetic executes before signed overflow");
    check(cpu.get_register(8, value) && value == 0,
          "ADDS wraps unsigned maximum to zero");
    check(cpu.cpsr() == 0x60000000U, "ADDS sets Z and carry on unsigned wrap");
    const aurora::RunResult third = cpu.run(memory, 6);
    check(third.status == aurora::RunStatus::step_limit_reached && third.address == 68,
          "signed overflow and conditional instructions execute");
    check(cpu.get_register(10, value) && value == 0x80000000U,
          "ADDS produces the signed overflow result");
    check(cpu.cpsr() == 0x90000000U, "ADDS sets N and V on signed overflow");
    check(cpu.get_register(11, value) && value == 1, "VS condition passes when V is set");
    check(cpu.get_register(12, value) && value == 0, "VC condition fails when V is set");
    check(cpu.get_register(13, value) && value == 1, "GE condition passes when N equals V");
    check(cpu.get_register(14, value) && value == 0, "LT condition fails when N equals V");
    check(cpu.cpsr() == 0x90000000U, "conditional MOV instructions leave flags unchanged");
}

void test_operand2_shifts_and_carry() {
    struct ShiftCase {
        std::uint32_t instruction;
        std::uint32_t rm;
        std::uint32_t rs;
        bool carry_in;
        std::uint32_t result;
        bool carry_out;
        const char* message;
    };
    // Every instruction is MOVS r1, r0 with an immediate shift or a shift by r2.
    const ShiftCase cases[] = {
        {0xE1B01000U, 0x80000001U, 0, true, 0x80000001U, true, "LSL #0 keeps carry set"},
        {0xE1B01000U, 0x80000001U, 0, false, 0x80000001U, false, "LSL #0 keeps carry clear"},
        {0xE1B01080U, 0x80000001U, 0, false, 0x00000002U, true, "LSL #1"},
        {0xE1B010A0U, 0x80000001U, 0, false, 0x40000000U, true, "LSR #1"},
        {0xE1B01020U, 0x80000000U, 0, false, 0x00000000U, true, "LSR #0 encodes LSR #32"},
        {0xE1B01240U, 0x80000008U, 0, false, 0xF8000000U, true, "ASR #4 extends the sign"},
        {0xE1B01040U, 0x80000000U, 0, false, 0xFFFFFFFFU, true, "ASR #0 encodes ASR #32"},
        {0xE1B01260U, 0x0000000FU, 0, false, 0xF0000000U, true, "ROR #4"},
        {0xE1B01060U, 0x00000002U, 0, true, 0x80000001U, false, "RRX shifts carry in"},
        {0xE1B01060U, 0x00000001U, 0, false, 0x00000000U, true, "RRX shifts bit 0 out"},
        {0xE1B01210U, 0x00000001U, 0, true, 0x00000001U, true, "LSL by zero register"},
        {0xE1B01210U, 0x00000001U, 0x100, true, 0x00000001U, true, "shift uses only Rs[7:0]"},
        {0xE1B01210U, 0x00000001U, 32, false, 0x00000000U, true, "LSL by 32"},
        {0xE1B01210U, 0xFFFFFFFFU, 33, true, 0x00000000U, false, "LSL by 33"},
        {0xE1B01230U, 0x80000000U, 0, true, 0x80000000U, true, "LSR by zero register"},
        {0xE1B01230U, 0x80000000U, 32, false, 0x00000000U, true, "LSR by 32"},
        {0xE1B01230U, 0xFFFFFFFFU, 33, true, 0x00000000U, false, "LSR by 33"},
        {0xE1B01250U, 0x80000000U, 40, false, 0xFFFFFFFFU, true, "ASR by more than 32"},
        {0xE1B01270U, 0x00000001U, 0, true, 0x00000001U, true, "ROR by zero register"},
        {0xE1B01270U, 0x80000001U, 32, false, 0x80000001U, true, "ROR by 32"},
        {0xE1B01270U, 0x0000000FU, 36, false, 0xF0000000U, true, "ROR by more than 32"},
    };

    for (const ShiftCase& test : cases) {
        aurora::Memory memory(8);
        // CMP r3, #0 sets carry and CMP r3, #1 clears it, because r3 is zero.
        check(memory.write32(0, test.carry_in ? 0xE3530000U : 0xE3530001U), test.message);
        check(memory.write32(4, test.instruction), test.message);
        aurora::Cpu cpu;
        cpu.reset();
        check(cpu.set_register(0, test.rm) && cpu.set_register(2, test.rs), test.message);
        check(cpu.run(memory, 2).status == aurora::RunStatus::step_limit_reached,
              test.message);
        std::uint32_t value = 0;
        check(cpu.get_register(1, value) && value == test.result, test.message);
        const std::uint32_t flags = (test.result & 0x80000000U) |
                                    (test.result == 0 ? 0x40000000U : 0U) |
                                    (test.carry_out ? 0x20000000U : 0U);
        check(cpu.cpsr() == flags, test.message);
    }
}

void test_register_operand_arithmetic_and_rejected_forms() {
    aurora::Memory memory(8);
    check(memory.write32(0, 0xE0801102U), "write ADD r1, r0, r2, LSL #2");
    check(memory.write32(4, 0xE1510000U), "write CMP r1, r0");
    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 10) && cpu.set_register(2, 3), "set ADD operands");
    check(cpu.run(memory, 2).status == aurora::RunStatus::step_limit_reached,
          "register-form ADD and CMP execute");
    std::uint32_t value = 0;
    check(cpu.get_register(1, value) && value == 22, "ADD uses the shifted register");
    check(cpu.cpsr() == 0x20000000U, "CMP uses the subtraction carry");

    // MUL r1, pc, r2; ADD r1, pc, r0, LSL r2; MOV r1, r0, LSL pc.
    for (const std::uint32_t instruction : {0xE001029FU, 0xE08F1210U, 0xE1A01F10U}) {
        check(memory.write32(0, instruction), "write rejected register form");
        cpu.reset();
        check(cpu.step(memory).status == aurora::StepStatus::unsupported_instruction,
              "unpredictable PC operands are rejected");
        check(cpu.program_counter() == 0, "rejected register form leaves PC unchanged");
    }
}

bool same_state(const aurora::CpuState& left, const aurora::CpuState& right) {
    return left.registers == right.registers &&
           left.program_counter == right.program_counter && left.cpsr == right.cpsr &&
           left.vfp_registers == right.vfp_registers && left.fpscr == right.fpscr &&
           left.thread_pointer == right.thread_pointer;
}

std::uint32_t read_register(const aurora::Cpu& cpu, std::size_t index) {
    std::uint32_t value = 0;
    check(cpu.get_register(index, value), "read a general register");
    return value;
}

std::uint32_t read_word(const aurora::Memory& memory, std::uint32_t address) {
    std::uint32_t value = 0;
    check(memory.read32(address, value), "read a word of test memory");
    return value;
}

void test_pc_operands_literal_load_and_pc_writes() {
    aurora::Memory memory(32);
    const std::uint32_t program[] = {
        0xE1A0100FU,  // MOV r1, pc
        0xE28F2004U,  // ADD r2, pc, #4
        0xE080300FU,  // ADD r3, r0, pc
        0xE1A0408FU,  // MOV r4, pc, LSL #1
        0xE59F5004U,  // LDR r5, [pc, #4]
        0xE08FF000U,  // ADD pc, pc, r0
        0,
        0xE1A0F00EU,  // MOV pc, lr (also the literal)
    };
    for (std::uint32_t index = 0; index < 8; ++index) {
        check(memory.write32(index * 4U, program[index]), "write PC program");
    }

    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 3) && cpu.set_register(14, 0x103U), "set PC operands");
    check(cpu.run(memory, 6).status == aurora::RunStatus::step_limit_reached,
          "PC operand instructions execute");
    check(read_register(cpu, 1) == 8 && read_register(cpu, 2) == 16 &&
              read_register(cpu, 3) == 19 && read_register(cpu, 4) == 40,
          "PC reads as the instruction address plus eight");
    check(read_register(cpu, 5) == 0xE1A0F00EU, "LDR literal reads from PC+8+offset");
    check(cpu.program_counter() == 28, "ADD to PC ignores bits 1:0");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              cpu.program_counter() == 0x100U,
          "MOV to PC does not interwork");
}

void test_add_subtract_and_test_flags() {
    struct FlagCase {
        std::uint32_t instruction;
        std::uint32_t r0;
        std::uint32_t r1;
        std::uint32_t cpsr_in;
        std::size_t destination;
        std::uint32_t result;
        std::uint32_t cpsr_out;
        const char* message;
    };
    // Compare cases name r6, which must stay zero.
    const FlagCase cases[] = {
        {0xE0B02001U, 0xFFFFFFFFU, 0, 0x20000000U, 2, 0, 0x60000000U, "ADCS carry-in wraps"},
        {0xE0B02001U, 0x7FFFFFFFU, 0, 0x20000000U, 2, 0x80000000U, 0x90000000U,
         "ADCS carry-in overflows"},
        {0xE0B02001U, 0xFFFFFFFFU, 0xFFFFFFFFU, 0x20000000U, 2, 0xFFFFFFFFU, 0xA0000000U,
         "ADCS maximum operands"},
        {0xE0B02001U, 0x80000000U, 0x80000000U, 0, 2, 0, 0x70000000U, "ADCS without carry"},
        {0xE0D03001U, 0, 0, 0, 3, 0xFFFFFFFFU, 0x80000000U, "SBCS borrows without carry"},
        {0xE0D03001U, 5, 5, 0x20000000U, 3, 0, 0x60000000U, "SBCS with carry"},
        {0xE0D03001U, 0x80000000U, 0, 0, 3, 0x7FFFFFFFU, 0x30000000U, "SBCS overflow"},
        {0xE0D03001U, 0, 0xFFFFFFFFU, 0, 3, 0, 0x40000000U, "SBCS borrow edge"},
        {0xE0704001U, 1, 0, 0, 4, 0xFFFFFFFFU, 0x80000000U, "RSBS borrows"},
        {0xE0704001U, 1, 0x80000000U, 0, 4, 0x7FFFFFFFU, 0x30000000U, "RSBS overflow"},
        {0xE0F05001U, 0, 0x80000000U, 0, 5, 0x7FFFFFFFU, 0x30000000U, "RSCS overflow"},
        {0xE0F05001U, 0xFFFFFFFFU, 0, 0, 5, 0, 0x40000000U, "RSCS borrow edge"},
        {0xE1700001U, 0x7FFFFFFFU, 1, 0, 6, 0, 0x90000000U, "CMN signed overflow"},
        {0xE1700001U, 0, 0, 0x20000000U, 6, 0, 0x40000000U, "CMN ignores carry-in"},
        {0xE1100001U, 1, 2, 0x30000000U, 6, 0, 0x70000000U, "TST preserves C and V"},
        {0xE1300001U, 0x80000000U, 0, 0x30000000U, 6, 0, 0xB0000000U, "TEQ sets N"},
        {0xE3100102U, 0x80000000U, 0, 0, 6, 0, 0xA0000000U, "TST takes shifter carry"},
    };

    for (const FlagCase& test : cases) {
        aurora::Memory memory(4);
        check(memory.write32(0, test.instruction), test.message);
        aurora::CpuState state;
        state.registers[0] = test.r0;
        state.registers[1] = test.r1;
        state.cpsr = test.cpsr_in;
        aurora::Cpu cpu;
        cpu.load_state(state);
        check(cpu.step(memory).status == aurora::StepStatus::executed, test.message);
        check(read_register(cpu, test.destination) == test.result, test.message);
        check(cpu.cpsr() == test.cpsr_out, test.message);
    }
}

void test_multiply() {
    aurora::Memory memory(8);
    check(memory.write32(0, 0xE0010290U), "write MUL r1, r0, r2");
    check(memory.write32(4, 0xE0130290U), "write MULS r3, r0, r2");
    aurora::CpuState state;
    state.registers[0] = 0xFFFFFFFFU;
    state.registers[2] = 1;
    state.cpsr = 0x70000000U;
    aurora::Cpu cpu;
    cpu.load_state(state);
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_register(cpu, 1) == 0xFFFFFFFFU && cpu.cpsr() == 0x70000000U,
          "MUL leaves flags unchanged");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_register(cpu, 3) == 0xFFFFFFFFU && cpu.cpsr() == 0xB0000000U,
          "MULS sets only N and Z");
}

constexpr std::uint32_t kRunFast = 0x03000000U;

aurora::CpuState step_state(const aurora::CpuState& state, std::uint32_t instruction,
                            const char* message) {
    aurora::Memory memory(4);
    check(memory.write32(0, instruction), message);
    aurora::Cpu cpu;
    cpu.load_state(state);
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              cpu.program_counter() == 4,
          message);
    return cpu.save_state();
}

void test_armv6_register_operations() {
    struct RegisterCase {
        std::uint32_t instruction;
        std::array<std::uint32_t, 4> before;
        std::uint32_t r2;
        std::uint32_t r3;
        std::uint32_t cpsr;
        const char* message;
    };
    // Every case starts with C and V set.
    const RegisterCase cases[] = {
        {0xE0232190U, {7, 6, 5, 0}, 5, 47, 0x30000000U, "MLA"},
        {0xE0332190U, {1, 1, 0xFFFFFFFFU, 9}, 0xFFFFFFFFU, 0, 0x70000000U, "MLAS"},
        {0xE0932190U, {0xFFFFFFFFU, 0xFFFFFFFFU, 0, 0}, 1, 0xFFFFFFFEU, 0xB0000000U,
         "UMULLS"},
        {0xE0C32190U, {0xFFFFFFFEU, 3, 0, 0}, 0xFFFFFFFAU, 0xFFFFFFFFU, 0x30000000U,
         "SMULL"},
        {0xE0A32190U, {0x80000000U, 2, 0xFFFFFFFFU, 1}, 0xFFFFFFFFU, 2, 0x30000000U,
         "UMLAL"},
        {0xE0F32190U, {0xFFFFFFFFU, 1, 1, 0}, 0, 0, 0x70000000U, "SMLALS"},
        {0xE6F13070U, {0xABCD8001U, 0x10000U, 0, 0}, 0, 0x18001U, 0x30000000U, "UXTAH"},
        {0xE6A13070U, {0x80U, 1, 0, 0}, 0, 0xFFFFFF81U, 0x30000000U, "SXTAB"},
        {0xE6AF3470U, {0x8100U, 0, 0, 0}, 0, 0xFFFFFF81U, 0x30000000U, "SXTB rotated"},
        {0xE6BF3070U, {0x18000U, 0, 0, 0}, 0, 0xFFFF8000U, 0x30000000U, "SXTH"},
        {0xE6EF3C70U, {0xFE000000U, 0, 0, 0}, 0, 0xFEU, 0x30000000U, "UXTB rotated"},
        {0xE16F3F10U, {0, 0, 0, 0}, 0, 32, 0x30000000U, "CLZ of zero"},
        {0xE16F3F10U, {0x00010000U, 0, 0, 0}, 0, 15, 0x30000000U, "CLZ"},
        {0xE320F000U, {0, 0, 2, 3}, 2, 3, 0x30000000U, "NOP"},
        {0xEE070FBAU, {0, 0, 2, 3}, 2, 3, 0x30000000U, "memory barrier"},
        {0xEE1D3F70U, {0, 0, 0, 0}, 0, 0x1FF82200U, 0x30000000U, "thread pointer"},
    };
    for (const RegisterCase& test : cases) {
        aurora::CpuState state;
        for (std::size_t index = 0; index < test.before.size(); ++index) {
            state.registers[index] = test.before[index];
        }
        state.cpsr = 0x30000000U;
        state.thread_pointer = 0x1FF82200U;
        const aurora::CpuState after = step_state(state, test.instruction, test.message);
        check(after.registers[2] == test.r2 && after.registers[3] == test.r3 &&
                  after.cpsr == test.cpsr,
              test.message);
    }
}

void test_halfword_and_doubleword_transfers() {
    struct TransferCase {
        std::uint32_t instruction;
        std::uint32_t base;
        std::uint32_t r2;
        std::uint32_t r3;
        const char* message;
    };
    // Starts with r0 = 32, r1 = 4, r2 = 0x22222222, r3 = 0x33333333.
    const TransferCase loads[] = {
        {0xE1D020B2U, 32, 0x8001U, 0x33333333U, "LDRH"},
        {0xE1D020F2U, 32, 0xFFFF8001U, 0x33333333U, "LDRSH"},
        {0xE1D020D0U, 32, 0xFFFFFF80U, 0x33333333U, "LDRSB"},
        {0xE01020B1U, 28, 0xFF80U, 0x33333333U, "LDRH post-indexed by a register"},
        {0xE0C020D8U, 40, 0x8001FF80U, 0x12345678U, "LDRD post-indexed"},
    };
    const auto prepare = [](aurora::Memory& memory, std::uint32_t instruction,
                            const char* message) {
        check(memory.write32(0, instruction) && memory.write32(32, 0x8001FF80U) &&
                  memory.write32(36, 0x12345678U),
              message);
        aurora::CpuState state;
        state.registers[0] = 32;
        state.registers[1] = 4;
        state.registers[2] = 0x22222222U;
        state.registers[3] = 0x33333333U;
        aurora::Cpu cpu;
        cpu.load_state(state);
        return cpu;
    };
    for (const TransferCase& test : loads) {
        aurora::Memory memory(64);
        aurora::Cpu cpu = prepare(memory, test.instruction, test.message);
        check(cpu.step(memory).status == aurora::StepStatus::executed &&
                  read_register(cpu, 0) == test.base &&
                  read_register(cpu, 2) == test.r2 && read_register(cpu, 3) == test.r3,
              test.message);
    }

    aurora::Memory memory(64);
    aurora::Cpu cpu = prepare(memory, 0xE16020B4U, "write STRH r2, [r0, #-4]!");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_register(cpu, 0) == 28 && read_word(memory, 28) == 0x2222U,
          "STRH writes only two bytes and its base");
    cpu = prepare(memory, 0xE18020F1U, "write STRD r2, [r0, r1]");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_word(memory, 36) == 0x22222222U && read_word(memory, 40) == 0x33333333U,
          "STRD writes both registers");

    // Only the first word of the pair is inside memory.
    for (const std::uint32_t instruction : {0xE0C020D8U, 0xE0C020F8U}) {
        aurora::Memory small(36);
        check(small.write32(0, instruction), "write crossing doubleword transfer");
        aurora::CpuState state;
        state.registers[0] = 32;
        state.registers[2] = 1;
        cpu.load_state(state);
        check(cpu.step(small).status == aurora::StepStatus::memory_fault &&
                  same_state(cpu.save_state(), state) && read_word(small, 32) == 0,
              "a faulting doubleword transfer changes nothing");
    }
}

void test_exclusive_monitor() {
    constexpr std::uint32_t strex = 0xE1802F91U;  // STREX r2, r1, [r0]
    const auto attempt = [](std::uint32_t between, bool reload, std::uint32_t expected,
                            const char* message) {
        aurora::Memory memory(64);
        check(memory.write32(0, 0xE1903F9FU) && memory.write32(4, between) &&
                  memory.write32(8, strex) && memory.write32(12, strex) &&
                  memory.write32(32, 7),
              message);
        aurora::Cpu cpu;
        cpu.reset();
        check(cpu.set_register(0, 32) && cpu.set_register(1, 9), message);
        check(cpu.run(memory, 2).steps_executed == 2 && read_register(cpu, 3) == 7, message);
        if (reload) {
            cpu.load_state(cpu.save_state());
        }
        check(cpu.run(memory, 1).steps_executed == 1 &&
                  read_register(cpu, 2) == expected &&
                  read_word(memory, 32) == (expected == 0 ? 9U : 7U),
              message);
        check(cpu.run(memory, 1).steps_executed == 1 && read_register(cpu, 2) == 1,
              "a second STREX fails");
    };
    attempt(0xE320F000U, false, 0, "LDREX and STREX");
    attempt(0xF57FF01FU, false, 1, "CLREX breaks the reservation");
    attempt(0xE320F000U, true, 1, "a context switch breaks the reservation");
}

std::uint64_t double_bits(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void set_double(aurora::CpuState& state, std::size_t index, std::uint64_t bits) {
    state.vfp_registers[index * 2] = static_cast<std::uint32_t>(bits);
    state.vfp_registers[index * 2 + 1] = static_cast<std::uint32_t>(bits >> 32U);
}

std::uint64_t get_double(const aurora::CpuState& state, std::size_t index) {
    return state.vfp_registers[index * 2] |
           (static_cast<std::uint64_t>(state.vfp_registers[index * 2 + 1]) << 32U);
}

void test_vfp_arithmetic() {
    constexpr std::uint64_t nan = 0x7FF8000000000000ULL;
    constexpr std::uint64_t one = 0x3FF0000000000000ULL;
    constexpr std::uint64_t minimum = 0x0010000000000000ULL;
    struct ArithmeticCase {
        std::uint32_t instruction;
        std::uint64_t d0;
        std::uint64_t d1;
        std::uint64_t d2;
        std::uint64_t result;  // Of d2; s4 is its low word.
        const char* message;
    };
    const ArithmeticCase cases[] = {
        {0xEE302B01U, double_bits(1.5), double_bits(2.25), 0, double_bits(3.75), "VADD"},
        {0xEE302B41U, double_bits(1.5), double_bits(2.25), 0, double_bits(-0.75), "VSUB"},
        {0xEE202B01U, double_bits(1.5), double_bits(-2.0), 0, double_bits(-3.0), "VMUL"},
        {0xEE802B01U, one, double_bits(3.0), 0, 0x3FD5555555555555ULL, "VDIV"},
        {0xEE002B01U, double_bits(2.0), double_bits(3.0), one, double_bits(7.0), "VMLA"},
        {0xEE002B41U, double_bits(2.0), double_bits(3.0), one, double_bits(-5.0), "VMLS"},
        {0xEE002B01U, 0x3FF0000002000000ULL, 0x3FF0000002000000ULL,
         0xBFF0000004000000ULL, 0, "VMLA rounds its product"},
        {0xEEB02B40U, 0x7FF0000000000001ULL, 0, 0, 0x7FF0000000000001ULL,
         "VMOV keeps NaN bits"},
        {0xEEB02BC0U, double_bits(-4.5), 0, 0, double_bits(4.5), "VABS"},
        {0xEEB12B40U, 0, 0, 0, 0x8000000000000000ULL, "VNEG"},
        {0xEE802B01U, 0, 0, 0, nan, "invalid division gives the default NaN"},
        {0xEE302B01U, 0xFFF8000000000123ULL, one, 0, nan, "NaN payloads are dropped"},
        {0xEE202B01U, minimum | 0x8000000000000000ULL, double_bits(0.5), 0,
         0, "subnormal results flush to a positive zero"},
        {0xEE202B01U, minimum | 0x8000000000000000ULL, minimum, one, 0,
         "vanishing products give a positive zero"},
        {0xEE202B01U, 0x8000000000000000ULL, one, 0, 0x8000000000000000ULL,
         "exact zeros keep their sign"},
        {0xEE202B01U, 0x3FEFFFFFFFFFFFFFULL, minimum, one, 0,
         "VMUL detects a tiny result before rounding"},
        {0xEE202B01U, minimum, one, 0, minimum, "VMUL keeps the minimum normal"},
        {0xEE802B01U, 0x001FFFFFFFFFFFFFULL, double_bits(2.0), one, 0,
         "VDIV detects a tiny result before rounding"},
        {0xEE802B01U, one, 0x8000000000000001ULL, 0, 0x7FF0000000000000ULL,
         "a negative subnormal divisor is a positive zero"},
        {0xEEB72BC0U, 0x380FFFFFFFFFFFFFULL, 0, one, one,
         "VCVT to single detects a tiny result before rounding"},
        {0xEE302B01U, 1, minimum, 0, minimum, "subnormal operands flush to zero"},
        {0xEE302A01U, 0x3F800000U, 0x40000000U, one,
         one | 0x40400000U, "VADD single"},
        {0xEE802A01U, 0x3F800000U, 0x40400000U, one, one | 0x3EAAAAABU, "VDIV single"},
        {0xEEB12AC0U, 0x40000000U, 0, one, one | 0x3FB504F3U, "VSQRT single"},
        {0xEEB12AC0U, 0xBF800000U, 0, one, one | 0x7FC00000U, "VSQRT of a negative"},
        {0xEEB72AC0U, 0x3FC00000U, 0, 0, double_bits(1.5), "VCVT single to double"},
        {0xEEB72BC0U, double_bits(1.5), 0, one, one | 0x3FC00000U, "VCVT double to single"},
        {0xEEB82BC0U, 0xFFFFFFFEU, 0, 0, double_bits(-2.0), "VCVT from signed"},
        {0xEEB82B40U, 0xFFFFFFFEU, 0, 0, double_bits(4294967294.0), "VCVT from unsigned"},
        {0xEEBD2BC0U, double_bits(-1.9), 0, one, one | 0xFFFFFFFFU, "VCVT rounds to zero"},
        {0xEEBD2BC0U, double_bits(3e9), 0, one, one | 0x7FFFFFFFU, "VCVT saturates"},
        {0xEEBD2BC0U, nan, 0, one, one, "VCVT of NaN"},
        {0xEEBC2BC0U, double_bits(3e9), 0, one, one | 3000000000U, "VCVT to unsigned"},
        {0xEEBC2BC0U, double_bits(-1.0), 0, one, one, "VCVT of a negative to unsigned"},
    };
    for (const ArithmeticCase& test : cases) {
        aurora::CpuState state;
        state.fpscr = kRunFast;
        set_double(state, 0, test.d0);
        set_double(state, 1, test.d1);
        set_double(state, 2, test.d2);
        const aurora::CpuState after = step_state(state, test.instruction, test.message);

        check(get_double(after, 2) == test.result && get_double(after, 0) == test.d0 &&
                  get_double(after, 1) == test.d1,
              test.message);
    }

    struct CompareCase {
        std::uint64_t left;
        std::uint64_t right;
        std::uint32_t flags;
    };
    const CompareCase comparisons[] = {
        {one, double_bits(2.0), 0x80000000U},
        {0x8000000000000000ULL, 0, 0x60000000U},
        {double_bits(2.0), one, 0x20000000U},
        {nan, one, 0x30000000U},
        {1, 0, 0x20000000U},
        {1, 2, 0x80000000U},
    };
    for (const CompareCase& test : comparisons) {
        aurora::CpuState state;
        state.fpscr = kRunFast;
        set_double(state, 0, test.left);
        set_double(state, 1, test.right);
        state = step_state(state, 0xEEB40B41U, "VCMP");
        check(state.cpsr == 0 && state.fpscr == (kRunFast | test.flags), "VCMP flags");
        state.program_counter = 0;
        check(step_state(state, 0xEEF1FA10U, "VMRS").cpsr == test.flags,
              "VMRS copies the comparison to the CPSR");
    }

    aurora::CpuState state;
    state.registers[1] = kRunFast;
    check(step_state(state, 0xEEE11A10U, "VMSR").fpscr == kRunFast, "VMSR sets FPSCR");
    aurora::Memory memory(4);
    check(memory.write32(0, 0xEEE11A10U), "write VMSR");
    state.registers[1] = kRunFast | 0x00C00000U;
    aurora::Cpu cpu;
    cpu.load_state(state);
    check(cpu.step(memory).status == aurora::StepStatus::unsupported_instruction &&
              same_state(cpu.save_state(), state),
          "other rounding modes are refused");
}

void test_vfp_transfers() {
    aurora::Memory memory(128);
    const std::uint32_t program[] = {
        0xEC432B18U,  // VMOV d8, r2, r3
        0xED2D8B02U,  // VPUSH {d8}
        0xEE082A10U,  // VMOV s16, r2 (after r2 changes)
        0xECBD8B02U,  // VPOP {d8}
        0xEC554B18U,  // VMOV r4, r5, d8
        0xEE186A90U,  // VMOV r6, s17
        0xED9F0A06U,  // VLDR s0, [pc, #24] (address 56)
        0xED008B02U,  // VSTR d8, [r0, #-8]
        0xECE00A03U,  // VSTMIA r0!, {s1-s3}
    };
    for (std::uint32_t index = 0; index < 9; ++index) {
        check(memory.write32(index * 4, program[index]), "write VFP transfer");
    }
    check(memory.write32(56, 0x3F800000U), "write VFP literal");
    aurora::CpuState state;
    state.registers[0] = 80;
    state.registers[2] = 0x11111111U;
    state.registers[3] = 0x22222222U;
    state.registers[13] = 128;
    state.vfp_registers[1] = 0xA1U;
    state.vfp_registers[2] = 0xA2U;
    state.vfp_registers[3] = 0xA3U;
    aurora::Cpu cpu;
    cpu.load_state(state);
    check(cpu.run(memory, 2).steps_executed == 2 && read_register(cpu, 13) == 120 &&
              read_word(memory, 120) == 0x11111111U && read_word(memory, 124) == 0x22222222U,
          "VPUSH stores the low word first");
    check(cpu.set_register(2, 5), "change VMOV source");
    check(cpu.run(memory, 7).steps_executed == 7, "VFP transfers execute");
    check(read_register(cpu, 13) == 128 && read_register(cpu, 4) == 0x11111111U &&
              read_register(cpu, 5) == 0x22222222U && read_register(cpu, 6) == 0x22222222U,
          "VPOP restores the pushed register");
    check(cpu.save_state().vfp_registers[0] == 0x3F800000U, "VLDR reads a literal");
    check(read_word(memory, 72) == 0x11111111U && read_word(memory, 76) == 0x22222222U,
          "VSTR stores below its base");
    check(read_word(memory, 80) == 0xA1U && read_word(memory, 88) == 0xA3U &&
              read_register(cpu, 0) == 92,
          "VSTMIA stores singles and advances its base");

    for (const std::uint32_t instruction : {0xECB00B04U, 0xECA00B04U}) {
        aurora::Memory small(24);
        check(small.write32(0, instruction), "write crossing VLDM/VSTM");
        aurora::CpuState before;
        before.registers[0] = 16;
        before.vfp_registers.fill(1);
        cpu.load_state(before);
        check(cpu.step(small).status == aurora::StepStatus::memory_fault &&
                  same_state(cpu.save_state(), before) && read_word(small, 16) == 0,
              "a faulting VLDM/VSTM changes nothing");
    }
}

void test_register_offset_transfers() {
    aurora::Memory memory(128);
    check(memory.write32(0, 0xE7902101U), "write LDR r2, [r0, r1, LSL #2]");
    check(memory.write32(4, 0xE7A02F21U), "write STR r2, [r0, r1, LSR #30]!");
    check(memory.write32(8, 0xE6D030C1U), "write LDRB r3, [r0], r1, ASR #1");
    check(memory.write32(12, 0xE7403161U), "write STRB r3, [r0, -r1, ROR #2]");
    check(memory.write32(16, 0xE7902061U), "write LDR r2, [r0, r1, RRX]");
    check(memory.write32(64, 0xA1B2C3D4U) && memory.write32(76, 0x11223344U),
          "initialize register-offset data");

    aurora::Cpu cpu;
    cpu.reset();
    const auto run = [&](std::uint32_t r0, std::uint32_t r1) {
        check(cpu.set_register(0, r0) && cpu.set_register(1, r1) &&
                  cpu.step(memory).status == aurora::StepStatus::executed,
              "register-offset transfer executes");
    };
    run(64, 3);
    check(read_register(cpu, 2) == 0x11223344U, "LSL register offset");
    run(64, 0x80000000U);
    check(read_register(cpu, 0) == 66 && read_word(memory, 66) == 0x11223344U,
          "pre-indexed register offset writes back");
    run(64, 3);
    check(read_register(cpu, 3) == 0xD4U && read_register(cpu, 0) == 65,
          "post-indexed register offset uses the old base");
    run(80, 0x10U);
    check(read_word(memory, 76) == 0x112233D4U && read_register(cpu, 0) == 80,
          "negative rotated register offset");
    run(64, 24);
    check(read_register(cpu, 2) == 0x112233D4U, "RRX register offset shifts carry in");
}

void test_interworking_branches_and_thumb_refusal() {
    struct BranchCase {
        std::uint32_t instruction;
        std::size_t base;
        std::uint32_t target_address;
        std::uint32_t final_base;
        const char* message;
    };
    const BranchCase cases[] = {
        {0xE12FFF1EU, 14, 0, 0, "BX lr"},
        {0xE12FFF33U, 3, 0, 0, "BLX r3"},
        {0xE490F004U, 0, 16, 20, "LDR pc post-indexed"},
        {0xE8BD8010U, 13, 20, 24, "POP with PC"},
    };

    for (const BranchCase& test : cases) {
        for (const std::uint32_t target : {0x101U, 0x102U, 0x103U, 0x100U}) {
            aurora::Memory memory(32);
            check(memory.write32(0, test.instruction), test.message);
            aurora::CpuState state;
            if (test.target_address == 0) {
                state.registers[test.base] = target;
            } else {
                state.registers[test.base] = 16;
                check(memory.write32(test.target_address, target), test.message);
            }
            aurora::Cpu cpu;
            cpu.load_state(state);
            const aurora::StepResult result = cpu.step(memory);
            if (target != 0x100U) {
                check(result.status == aurora::StepStatus::unsupported_instruction &&
                          same_state(cpu.save_state(), state),
                      test.message);
                continue;
            }
            check(result.status == aurora::StepStatus::executed &&
                      cpu.program_counter() == 0x100U,
                  test.message);
            if (test.target_address != 0) {
                check(read_register(cpu, test.base) == test.final_base, test.message);
            }
            if (test.base == 3) {
                check(read_register(cpu, 14) == 4, "BLX links the next instruction");
            }
        }
    }
}

void test_load_store_multiple_modes() {
    struct ModeCase {
        std::uint32_t store;
        std::uint32_t load;
        std::uint32_t first_address;
        std::uint32_t final_base;
        const char* message;
    };
    const ModeCase cases[] = {
        {0xE8A00006U, 0xE8B00018U, 32, 40, "IA"},
        {0xE9A00006U, 0xE9B00018U, 36, 40, "IB"},
        {0xE8200006U, 0xE8300018U, 28, 24, "DA"},
        {0xE9200006U, 0xE9300018U, 24, 24, "DB"},
    };

    for (const ModeCase& test : cases) {
        aurora::Memory memory(64);
        check(memory.write32(0, test.store) && memory.write32(4, test.load), test.message);
        aurora::Cpu cpu;
        cpu.reset();
        check(cpu.set_register(0, 32) && cpu.set_register(1, 0x11U) &&
                  cpu.set_register(2, 0x22U),
              test.message);
        check(cpu.step(memory).status == aurora::StepStatus::executed, test.message);
        check(read_word(memory, test.first_address) == 0x11U &&
                  read_word(memory, test.first_address + 4U) == 0x22U &&
                  read_register(cpu, 0) == test.final_base,
              test.message);
        check(cpu.set_register(0, 32), test.message);
        check(cpu.step(memory).status == aurora::StepStatus::executed, test.message);
        check(read_register(cpu, 3) == 0x11U && read_register(cpu, 4) == 0x22U &&
                  read_register(cpu, 0) == test.final_base,
              test.message);
    }

    aurora::Memory memory(32);
    check(memory.write32(0, 0xE8A00003U), "write STM r0!, {r0, r1}");
    check(memory.write32(4, 0xE8900003U), "write LDM r0, {r0, r1}");
    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 8) && cpu.set_register(1, 5), "set STM base and value");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_word(memory, 8) == 8 && read_word(memory, 12) == 5 &&
              read_register(cpu, 0) == 16,
          "STM stores the original lowest base");
    check(cpu.set_register(0, 8) && cpu.step(memory).status == aurora::StepStatus::executed &&
              read_register(cpu, 0) == 8 && read_register(cpu, 1) == 5,
          "LDM without writeback may load its base");

    check(memory.write32(0, 0xE8808002U), "write STM r0, {r1, pc}");
    cpu.reset();
    check(cpu.set_register(0, 16) && cpu.set_register(1, 5), "set STM registers");
    check(cpu.step(memory).status == aurora::StepStatus::executed &&
              read_word(memory, 16) == 5 && read_word(memory, 20) == 8 &&
              cpu.program_counter() == 4,
          "STM stores PC as the instruction address plus 8");
}

void test_load_store_multiple_faults_are_atomic() {
    for (const std::uint32_t instruction : {0xE8A00006U, 0xE8B00018U}) {
        aurora::Memory memory(40);
        check(memory.write32(0, instruction) && memory.write32(36, 0xCAFEU),
              "write crossing LDM/STM");
        aurora::CpuState state;
        state.registers[0] = 36;
        state.registers[1] = 1;
        aurora::Cpu cpu;
        cpu.load_state(state);
        check(cpu.step(memory).status == aurora::StepStatus::memory_fault &&
                  same_state(cpu.save_state(), state) && read_word(memory, 36) == 0xCAFEU,
              "partially out-of-range LDM/STM changes nothing");
    }

    using aurora::Permission;
    aurora::AddressSpace space;
    check(static_cast<bool>(space.map(0x1000, 0x1000, Permission::read | Permission::write)) &&
              static_cast<bool>(space.map(0x2000, 0x1000, Permission::read | Permission::write)) &&
              static_cast<bool>(space.map(0x3000, 0x1000, Permission::read)),
          "map LDM/STM regions");
    check(static_cast<bool>(space.write32(0x1000, 0xE8A00006U)) &&
              static_cast<bool>(space.write32(0x1004, 0xE8B00018U)) &&
              static_cast<bool>(space.protect(0x1000, 0x1000,
                                              Permission::read | Permission::execute)),
          "write LDM/STM program");
    aurora::CpuState state;
    state.program_counter = 0x1000;
    state.registers[0] = 0x2FFC;
    state.registers[1] = 1;
    aurora::Cpu cpu;
    cpu.load_state(state);
    std::uint32_t word = 1;
    check(cpu.step(space).status == aurora::StepStatus::memory_fault &&
              same_state(cpu.save_state(), state) &&
              static_cast<bool>(space.read32(0x2FFC, word)) && word == 0,
          "STM into a read-only region changes nothing");
    state.program_counter = 0x1004;
    state.registers[0] = 0x3FFC;
    cpu.load_state(state);
    check(cpu.step(space).status == aurora::StepStatus::memory_fault &&
              same_state(cpu.save_state(), state),
          "LDM into unmapped memory changes nothing");
}

void test_rejected_encodings_are_atomic() {
    const std::uint32_t instructions[] = {
        0xE8900000U,  // LDM with an empty list
        0xE8D00002U,  // LDM ^
        0xE89F0003U,  // LDM with PC base
        0xE8B00003U,  // LDM r0!, {r0, r1}
        0xE8A10003U,  // STM r1!, {r0, r1}
        0xE580F000U,  // STR pc
        0xE5C0F000U,  // STRB pc
        0xE5D0F000U,  // LDRB pc
        0xE5BF0004U,  // LDR with PC writeback
        0xE590F002U,  // LDR pc from an unaligned address
        0xE790200FU,  // LDR r2, [r0, pc]
        0xE7900011U,  // media space
        0xE00F0290U,  // MUL pc
        0xE0011290U,  // MUL with a nonzero SBZ field
        0xE080F210U,  // ADD pc with a register shift
        0xE1B0F00EU,  // MOVS pc, lr
        0xE12FFF3FU,  // BLX pc
        0xE0410392U,  // UMAAL
        0xE0800291U,  // UMULL with equal destinations
        0xE1D0F0B0U,  // LDRH pc
        0xE1C010D0U,  // LDRD with an odd register
        0xE0C000F8U,  // STRD with writeback over its data
        0xE1802F92U,  // STREX with status equal to data
        0xE6CF0070U,  // UXTB16
        0xF57FF05FU,  // ARMv7 DMB
        0xEE300B01U,  // VADD without flush-to-zero and default NaN
        0xEE700B01U,  // VADD with d16
        0xEEB70B00U,  // VMOV immediate (VFPv3)
        0xEEF10A10U,  // VMRS to a core register
        0xEC900B03U,  // FLDMX
        0xEC900A00U,  // VLDM with no registers
        0xEE100F10U,  // privileged CP15 read
        0xE1020091U,  // SWP
        0xE10F0000U,  // MRS
        0xE128F000U,  // MSR register
        0xE328F20FU,  // MSR immediate
    };

    for (const std::uint32_t instruction : instructions) {
        aurora::Memory memory(32);
        check(memory.write32(0, instruction), "write rejected encoding");
        aurora::CpuState state;
        state.registers[0] = 16;
        state.registers[1] = 20;
        state.registers[2] = 24;
        state.cpsr = 0x50000000U;
        aurora::Cpu cpu;
        cpu.load_state(state);
        check(cpu.step(memory).status == aurora::StepStatus::unsupported_instruction &&
                  same_state(cpu.save_state(), state),
              "rejected encoding changes no CPU state");
        for (std::uint32_t address = 4; address < 32; address += 4) {
            check(read_word(memory, address) == 0, "rejected encoding changes no memory");
        }
    }

    // LDM r0, {r1} with an unaligned base.
    aurora::Memory memory(16);
    check(memory.write32(0, 0xE8900002U), "write LDM for unaligned base");
    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 6) &&
              cpu.step(memory).status == aurora::StepStatus::unsupported_instruction &&
              cpu.program_counter() == 0 && read_register(cpu, 1) == 0,
          "unaligned LDM base is rejected");
}

void test_all_condition_codes() {
    aurora::Memory memory(64);
    check(memory.write32(0, 0xE3500001U), "write CMP producing N=1, C=0");
    for (unsigned condition = 0; condition < 15; ++condition) {
        const std::uint32_t add = (condition << 28U) | 0x02811001U;
        check(memory.write32(4U + condition * 4U, add), "write condition-coded ADD");
    }

    aurora::Cpu cpu;
    cpu.reset();
    const aurora::RunResult result = cpu.run(memory, 16);
    check(result.status == aurora::RunStatus::step_limit_reached && result.address == 64,
          "all fifteen ARM condition codes are evaluated");
    std::uint32_t value = 0;
    check(cpu.get_register(1, value) && value == 8,
          "condition codes execute exactly the operations allowed by N=1, C=0");
    check(cpu.cpsr() == 0x80000000U, "conditional instructions preserve CMP flags");
}

void test_branch_link_and_conditional_skip() {
    aurora::Memory memory(24);
    check(memory.write32(0, 0xE3500001U), "write CMP before conditional BL");
    check(memory.write32(4, 0x2B000000U), "write BLCS with a false condition");
    check(memory.write32(8, 0xEB000002U), "write BL to address 24");

    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.step(memory).status == aurora::StepStatus::executed,
          "CMP prepares branch condition flags");
    check(cpu.step(memory).status == aurora::StepStatus::executed,
          "failed BL condition is skipped");
    std::uint32_t value = 0xFFFFFFFFU;
    check(cpu.get_register(14, value) && value == 0,
          "a skipped BL does not update the link register");
    check(cpu.program_counter() == 8, "a skipped BL advances by one instruction");
    check(cpu.step(memory).status == aurora::StepStatus::executed,
          "BL executes");
    check(cpu.get_register(14, value) && value == 12,
          "BL stores the address after the call in LR");
    check(cpu.program_counter() == 24, "BL branches from the ARM PC+8 base");
}

void test_immediate_load_store_addressing() {
    aurora::Memory memory(128);
    check(memory.write32(60, 0x11223344U), "initialize pre-indexed load data");
    check(memory.write32(0, 0xE5801004U), "write STR word pre-indexed");
    check(memory.write32(4, 0xE5902004U), "write LDR word pre-indexed");
    check(memory.write32(8, 0xE5E03001U), "write STRB pre-indexed with writeback");
    check(memory.write32(12, 0xE4D04001U), "write LDRB post-indexed");
    check(memory.write32(16, 0xE5305006U), "write LDR pre-indexed with negative offset");
    check(memory.write32(20, 0xE4806004U), "write STR word post-indexed");
    check(memory.write32(24, 0xE4B07004U), "write unsupported translated post-index load");

    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 64), "set transfer base register");
    check(cpu.set_register(1, 0xA1B2C3D4U), "set word store value");
    check(cpu.set_register(3, 0x5AU), "set byte store value");
    check(cpu.set_register(6, 0x55667788U), "set post-indexed word store value");

    const aurora::RunResult result = cpu.run(memory, 6);
    check(result.status == aurora::RunStatus::step_limit_reached && result.address == 24,
          "word and byte pre/post-index transfers execute");
    std::uint32_t value = 0;
    check(cpu.get_register(2, value) && value == 0xA1B2C3D4U,
          "LDR reads the word written by STR");
    check(cpu.get_register(4, value) && value == 0x5AU,
          "LDRB zero-extends the byte written by STRB");
    check(cpu.get_register(5, value) && value == 0x11223344U,
          "negative pre-index offset addresses and loads from base minus offset");
    check(cpu.get_register(0, value) && value == 64,
          "pre-index and post-index writeback update the base as specified");
    check(memory.read32(68, value) && value == 0xA1B2C3D4U,
          "pre-indexed STR writes at base plus offset without changing the base");
    check(memory.read32(60, value) && value == 0x55667788U,
          "post-indexed STR writes at the old base");
    const aurora::StepResult translated = cpu.step(memory);
    check(translated.status == aurora::StepStatus::unsupported_instruction,
          "P=0/W=1 translation form remains unsupported");
    check(cpu.program_counter() == 24, "unsupported transfer leaves the PC unchanged");
}

void test_memory_fault_and_unsupported_transfer_are_atomic() {
    aurora::Memory memory(8);
    check(memory.write32(0, 0xE5A01004U), "write out-of-range pre-indexed STR");
    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 6), "set out-of-range transfer base");
    check(cpu.set_register(1, 0xCAFEBABEU), "set out-of-range transfer source");
    const aurora::StepResult store_fault = cpu.step(memory);
    check(store_fault.status == aurora::StepStatus::memory_fault,
          "out-of-range store reports a memory fault");
    std::uint32_t value = 0;
    check(cpu.get_register(0, value) && value == 6,
          "failed store leaves writeback base unchanged");
    check(cpu.get_register(1, value) && value == 0xCAFEBABEU,
          "failed store leaves source register unchanged");
    check(cpu.program_counter() == 0, "failed store leaves PC unchanged");
    check(memory.read32(0, value) && value == 0xE5A01004U,
          "failed store leaves memory unchanged");

    check(memory.write32(0, 0xE5B01004U), "replace with out-of-range pre-indexed LDR");
    check(cpu.set_register(1, 0x12345678U), "set load destination sentinel");
    const aurora::StepResult load_fault = cpu.step(memory);
    check(load_fault.status == aurora::StepStatus::memory_fault,
          "out-of-range load reports a memory fault");
    check(cpu.get_register(0, value) && value == 6,
          "failed load leaves writeback base unchanged");
    check(cpu.get_register(1, value) && value == 0x12345678U,
          "failed load leaves destination unchanged");
    check(cpu.program_counter() == 0, "failed load leaves PC unchanged");
}

void test_branch_and_step_limit() {
    aurora::Memory memory(4);
    check(memory.write32(0, 0xEAFFFFFEU), "write B to current instruction");

    aurora::Cpu cpu;
    cpu.reset();
    const aurora::RunResult result = cpu.run(memory, 5);
    check(result.status == aurora::RunStatus::step_limit_reached, "branch loop is stopped by the budget");
    check(result.steps_executed == 5 && result.address == 0, "branch uses the ARM PC+8 base");
    check(result.instruction == 0, "step-limit result has no failed instruction word");
}

void test_unsupported_instruction_and_memory_fault() {
    aurora::Memory memory(4);
    aurora::Cpu malformed_cpu;
    check(memory.write32(0, 0xE3A10007U), "write MOV with invalid fixed Rn field");
    check(malformed_cpu.step(memory).status == aurora::StepStatus::unsupported_instruction,
          "MOV rejects a nonzero fixed Rn field");
    check(malformed_cpu.program_counter() == 0 && malformed_cpu.cpsr() == 0,
          "invalid MOV leaves state unchanged");
    check(memory.write32(0, 0xE3E10007U), "write MVN with invalid fixed Rn field");
    check(malformed_cpu.step(memory).status == aurora::StepStatus::unsupported_instruction,
          "MVN rejects a nonzero fixed Rn field");
    check(memory.write32(0, 0xE7F000F0U), "write permanently undefined UDF");

    aurora::Cpu cpu;
    cpu.reset();
    const aurora::StepResult unsupported = cpu.step(memory);
    check(unsupported.status == aurora::StepStatus::unsupported_instruction,
          "unsupported instruction is trapped");
    check(unsupported.address == 0 && unsupported.instruction == 0xE7F000F0U,
          "unsupported trap includes its address and word");
    check(cpu.program_counter() == 0, "unsupported trap leaves PC unchanged");

    cpu.reset(4);
    const aurora::StepResult fault = cpu.step(memory);
    check(fault.status == aurora::StepStatus::memory_fault, "fetch outside memory is trapped");
    check(fault.address == 4 && fault.instruction == 0, "memory fault reports the fetch address");
    check(cpu.program_counter() == 4, "memory fault leaves PC unchanged");

    aurora::Memory unaligned_memory(5);
    check(unaligned_memory.write32(1, 0xE3A00007U), "data writes can be unaligned");
    cpu.reset(1);
    const aurora::StepResult unaligned = cpu.step(unaligned_memory);
    check(unaligned.status == aurora::StepStatus::memory_fault,
          "ARM-state instruction fetch requires word alignment");
    check(unaligned.address == 1 && cpu.program_counter() == 1,
          "unaligned fetch reports the address and leaves PC unchanged");
}

void test_register_bounds_and_zero_step_run() {
    aurora::Memory memory(4);
    aurora::Cpu cpu;
    cpu.reset();
    std::uint32_t value = 7;
    check(!cpu.get_register(15, value) && value == 7, "PC is not exposed as a general register");
    check(!cpu.set_register(15, 9), "register writes reject PC index");

    const aurora::RunResult result = cpu.run(memory, 0);
    check(result.status == aurora::RunStatus::step_limit_reached && result.steps_executed == 0,
          "zero instruction budget does not fetch");
    check(result.address == 0 && result.instruction == 0, "zero-budget result reports current PC");
}

void test_supervisor_call_event() {
    aurora::Memory memory(16);
    check(memory.write32(0, 0x0F000005U), "write SVCEQ #5");
    check(memory.write32(4, 0xEF123456U), "write SVC #0x123456");
    check(memory.write32(8, 0xE3A00007U), "write MOV after SVC");
    aurora::Cpu cpu;
    cpu.reset();

    const aurora::RunResult call = cpu.run(memory, 10);
    check(call.status == aurora::RunStatus::supervisor_call && call.address == 4 &&
              (call.instruction & 0x00FFFFFFU) == 0x123456U,
          "SVC stops the run and reports its address and number");
    check(call.steps_executed == 2, "a skipped SVC and a taken SVC both count");
    check(cpu.program_counter() == 8, "SVC leaves PC at the next instruction");
    check(cpu.run(memory, 1).status == aurora::RunStatus::step_limit_reached,
          "execution resumes after SVC");
    std::uint32_t value = 0;
    check(cpu.get_register(0, value) && value == 7, "resumed instruction executed");
}

void test_cpu_state_switch() {
    aurora::Memory memory(8);
    check(memory.write32(0, 0xE2900001U), "write ADDS r0, r0, #1");
    check(memory.write32(4, 0xE2900001U), "write second ADDS");
    aurora::Cpu cpu;
    cpu.reset();
    check(cpu.set_register(0, 0xFFFFFFFFU) && cpu.set_register(14, 0x1234U),
          "set first context");
    check(cpu.step(memory).status == aurora::StepStatus::executed, "run first context");
    const aurora::CpuState first = cpu.save_state();

    aurora::CpuState second;
    second.registers[0] = 5;
    second.cpsr = 0x9000001FU;
    cpu.load_state(second);
    check(cpu.cpsr() == 0x90000000U, "only modelled CPSR bits are restored");
    check(cpu.step(memory).status == aurora::StepStatus::executed, "run second context");

    cpu.load_state(first);
    std::uint32_t r0 = 1;
    std::uint32_t lr = 0;
    check(cpu.get_register(0, r0) && cpu.get_register(14, lr) && r0 == 0 &&
              lr == 0x1234U && cpu.program_counter() == 4 && cpu.cpsr() == 0x60000000U,
          "first context survives running another one");
}

}  // namespace

int main() {
    test_bounded_little_endian_memory();
    test_mov_add_and_rotated_immediate();
    test_immediate_data_processing_and_flags();
    test_operand2_shifts_and_carry();
    test_supervisor_call_event();
    test_cpu_state_switch();
    test_register_operand_arithmetic_and_rejected_forms();
    test_all_condition_codes();
    test_branch_link_and_conditional_skip();
    test_immediate_load_store_addressing();
    test_memory_fault_and_unsupported_transfer_are_atomic();
    test_branch_and_step_limit();
    test_unsupported_instruction_and_memory_fault();
    test_register_bounds_and_zero_step_run();
    test_pc_operands_literal_load_and_pc_writes();
    test_add_subtract_and_test_flags();
    test_multiply();
    test_armv6_register_operations();
    test_halfword_and_doubleword_transfers();
    test_exclusive_monitor();
    test_vfp_arithmetic();
    test_vfp_transfers();
    test_register_offset_transfers();
    test_interworking_branches_and_thumb_refusal();
    test_load_store_multiple_modes();
    test_load_store_multiple_faults_are_atomic();
    test_rejected_encodings_are_atomic();
    std::cout << "All aurora_core tests passed.\n";
    return EXIT_SUCCESS;
}
