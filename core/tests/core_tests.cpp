#include <aurora/core.hpp>

#include <cstdlib>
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
           left.program_counter == right.program_counter && left.cpsr == right.cpsr;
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
        0xE8808000U,  // STM {pc}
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
        0xE0810392U,  // UMULL
        0xE1D100B0U,  // LDRH
        0xE1910F9FU,  // LDREX
        0xE1020091U,  // SWP
        0xE10F0000U,  // MRS
        0xE128F000U,  // MSR register
        0xE328F20FU,  // MSR immediate
        0xE16F1F11U,  // CLZ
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
    test_register_offset_transfers();
    test_interworking_branches_and_thumb_refusal();
    test_load_store_multiple_modes();
    test_load_store_multiple_faults_are_atomic();
    test_rejected_encodings_are_atomic();
    std::cout << "All aurora_core tests passed.\n";
    return EXIT_SUCCESS;
}
