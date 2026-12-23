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

    // MUL r1, r0, r2; MOV r1, pc; MOV r1, r0, LSL pc.
    for (const std::uint32_t instruction : {0xE0010290U, 0xE1A0100FU, 0xE1A01F10U}) {
        check(memory.write32(0, instruction), "write rejected register form");
        cpu.reset();
        check(cpu.step(memory).status == aurora::StepStatus::unsupported_instruction,
              "multiply and PC operands are not decoded as shifts");
        check(cpu.program_counter() == 0, "rejected register form leaves PC unchanged");
    }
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
    std::cout << "All aurora_core tests passed.\n";
    return EXIT_SUCCESS;
}
