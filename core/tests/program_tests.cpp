#include <aurora/program.hpp>

#include "ctru_demo_3dsx.hpp"
#include "hid_demo.hpp"
#include "threads_demo_elf.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kElfHeaderSize = 52;
constexpr std::size_t kProgramHeaderSize = 32;
constexpr std::size_t kProgramHeaderOffset = kElfHeaderSize;

struct SegmentFixture {
    std::uint32_t type = 1;
    std::uint32_t file_offset = 0x100;
    std::uint32_t virtual_address = 0x1000;
    std::uint32_t memory_size = 12;
    std::uint32_t flags = 5;
    std::uint32_t alignment = 4;
    // MOV r0, #7; UDF #0, which the architecture keeps permanently undefined.
    Bytes data{0x07, 0x00, 0xA0, 0xE3, 0xF0, 0x00, 0xF0, 0xE7};
};

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void put16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
}

void put32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
    bytes[offset + 2] = static_cast<std::uint8_t>(value >> 16U);
    bytes[offset + 3] = static_cast<std::uint8_t>(value >> 24U);
}

Bytes make_elf(const std::vector<SegmentFixture>& segments,
               std::uint32_t entry = 0x1000) {
    std::size_t total_size = kProgramHeaderOffset +
                             segments.size() * kProgramHeaderSize;
    for (const SegmentFixture& segment : segments) {
        total_size = std::max(total_size,
                              static_cast<std::size_t>(segment.file_offset) +
                                  segment.data.size());
    }
    Bytes bytes(total_size, 0);
    bytes[0] = 0x7F;
    bytes[1] = 'E';
    bytes[2] = 'L';
    bytes[3] = 'F';
    bytes[4] = 1;  // ELFCLASS32
    bytes[5] = 1;  // ELFDATA2LSB
    bytes[6] = 1;  // EV_CURRENT
    put16(bytes, 16, 2);   // ET_EXEC
    put16(bytes, 18, 40);  // EM_ARM
    put32(bytes, 20, 1);   // e_version
    put32(bytes, 24, entry);
    put32(bytes, 28, static_cast<std::uint32_t>(kProgramHeaderOffset));
    put16(bytes, 40, static_cast<std::uint16_t>(kElfHeaderSize));
    put16(bytes, 42, static_cast<std::uint16_t>(kProgramHeaderSize));
    put16(bytes, 44, static_cast<std::uint16_t>(segments.size()));

    for (std::size_t index = 0; index < segments.size(); ++index) {
        const SegmentFixture& segment = segments[index];
        const std::size_t offset =
            kProgramHeaderOffset + index * kProgramHeaderSize;
        put32(bytes, offset, segment.type);
        put32(bytes, offset + 4, segment.file_offset);
        put32(bytes, offset + 8, segment.virtual_address);
        put32(bytes, offset + 12, segment.virtual_address);
        put32(bytes, offset + 16,
              static_cast<std::uint32_t>(segment.data.size()));
        put32(bytes, offset + 20, segment.memory_size);
        put32(bytes, offset + 24, segment.flags);
        put32(bytes, offset + 28, segment.alignment);
        for (std::size_t byte = 0; byte < segment.data.size(); ++byte) {
            bytes[static_cast<std::size_t>(segment.file_offset) + byte] =
                segment.data[byte];
        }
    }
    return bytes;
}

void test_loads_arm_elf_and_zero_fills_bss() {
    const Bytes elf = make_elf({SegmentFixture{}});
    aurora::ProgramImage image;
    const aurora::ProgramLoadResult result = aurora::load_elf32_arm(elf, image);
    check(static_cast<bool>(result), "valid ELF32 ARM image loads");
    check(result.status == aurora::ProgramLoadStatus::success,
          "success status is returned");
    check(result.entry_point == 0x1000 && image.entry_point == 0x1000,
          "entry point is retained");
    check(result.memory_size == 4096 && image.memory.mapped_bytes() == 4096,
          "segment is mapped at a sparse page-aligned guest address");

    std::uint32_t instruction = 0;
    check(image.memory.read32(0x1000, instruction) && instruction == 0xE3A00007U,
          "PT_LOAD data is copied as little-endian ARM instructions");
    std::uint32_t bss = 1;
    check(image.memory.read32(0x1008, bss) && bss == 0,
          "PT_LOAD memory beyond file size is zero-filled");
}

void test_rejects_invalid_elf_shapes() {
    const Bytes valid = make_elf({SegmentFixture{}});
    aurora::ProgramImage image;

    Bytes short_file{0x7F, 'E', 'L'};
    check(aurora::load_elf32_arm(short_file, image).status ==
              aurora::ProgramLoadStatus::truncated_input,
          "short header is rejected");

    Bytes bad_magic = valid;
    bad_magic[0] = 0;
    check(aurora::load_elf32_arm(bad_magic, image).status ==
              aurora::ProgramLoadStatus::bad_magic,
          "bad ELF magic is rejected");

    Bytes wrong_class = valid;
    wrong_class[4] = 2;
    check(aurora::load_elf32_arm(wrong_class, image).status ==
              aurora::ProgramLoadStatus::unsupported_elf_class,
          "ELF64 class is rejected");

    Bytes wrong_endian = valid;
    wrong_endian[5] = 2;
    check(aurora::load_elf32_arm(wrong_endian, image).status ==
              aurora::ProgramLoadStatus::unsupported_endianness,
          "big-endian ELF is rejected");

    Bytes wrong_type = valid;
    put16(wrong_type, 16, 3);
    check(aurora::load_elf32_arm(wrong_type, image).status ==
              aurora::ProgramLoadStatus::unsupported_file_type,
          "ET_DYN is rejected");

    Bytes wrong_machine = valid;
    put16(wrong_machine, 18, 3);
    check(aurora::load_elf32_arm(wrong_machine, image).status ==
              aurora::ProgramLoadStatus::unsupported_machine,
          "non-ARM machine is rejected");

    Bytes bad_ph_table = valid;
    Bytes header_overlap = valid;
    // The first table entry overlaps the ELF header, and a second valid
    // PT_LOAD follows it. Bounds-only validation previously accepted this.
    put32(header_overlap, 28, 20);
    put16(header_overlap, 44, 2);
    check(aurora::load_elf32_arm(header_overlap, image).status ==
              aurora::ProgramLoadStatus::invalid_program_header_table,
          "program-header table must not overlap the ELF header");
    Bytes extended_count = valid;
    put16(extended_count, 44, 0xFFFF);
    check(aurora::load_elf32_arm(extended_count, image).status ==
              aurora::ProgramLoadStatus::invalid_program_header_table,
          "unsupported extended program-header numbering is rejected");
    put32(bad_ph_table, 28, 0xFFFFFFF0U);
    check(aurora::load_elf32_arm(bad_ph_table, image).status ==
              aurora::ProgramLoadStatus::invalid_program_header_table,
          "out-of-range program-header table is rejected");

    Bytes too_much_file_data = valid;
    put32(too_much_file_data, kProgramHeaderOffset + 16, 16);
    put32(too_much_file_data, kProgramHeaderOffset + 20, 16);
    check(aurora::load_elf32_arm(too_much_file_data, image).status ==
              aurora::ProgramLoadStatus::invalid_load_segment,
          "PT_LOAD file range beyond the input is rejected");

    Bytes filesz_larger_than_memsz = valid;
    put32(filesz_larger_than_memsz, kProgramHeaderOffset + 20, 7);
    check(aurora::load_elf32_arm(filesz_larger_than_memsz, image).status ==
              aurora::ProgramLoadStatus::invalid_load_segment,
          "PT_LOAD file size above memory size is rejected");

    Bytes invalid_alignment = valid;
    put32(invalid_alignment, kProgramHeaderOffset + 8, 0x1001);
    check(aurora::load_elf32_arm(invalid_alignment, image).status ==
              aurora::ProgramLoadStatus::invalid_load_segment,
          "incongruent PT_LOAD alignment is rejected");

    Bytes high_address = valid;
    put32(high_address, kProgramHeaderOffset + 8,
          static_cast<std::uint32_t>(aurora::kMaxProgramMemoryBytes));
    put32(high_address, 24,
          static_cast<std::uint32_t>(aurora::kMaxProgramMemoryBytes));
    const auto sparse_load = aurora::load_elf32_arm(high_address, image);
    std::uint32_t high_instruction = 0;
    check(static_cast<bool>(sparse_load) &&
              image.memory.fetch32(
                  static_cast<std::uint32_t>(aurora::kMaxProgramMemoryBytes),
                  high_instruction) &&
              high_instruction == 0xE3A00007U,
          "ELF segment loads at a high sparse virtual address");

    SegmentFixture non_executable;
    non_executable.flags = 4;
    check(aurora::load_elf32_arm(make_elf({non_executable}), image).status ==
              aurora::ProgramLoadStatus::entry_not_executable,
          "entry in a non-executable segment is rejected");

    check(aurora::load_elf32_arm(make_elf({SegmentFixture{}}, 0x1001), image).status ==
              aurora::ProgramLoadStatus::entry_not_executable,
          "misaligned entry is rejected");

    SegmentFixture dynamic;
    dynamic.type = 3;  // PT_INTERP
    dynamic.data.clear();
    check(aurora::load_elf32_arm(make_elf({dynamic}), image).status ==
              aurora::ProgramLoadStatus::unsupported_dynamic_linking,
          "ELF interpreter segment is rejected");

    check(aurora::load_elf32_arm(make_elf({}), image).status ==
              aurora::ProgramLoadStatus::no_load_segments,
          "ELF without PT_LOAD segments is rejected");
}

void test_overlap_detection_and_transactional_output() {
    SegmentFixture first;
    first.memory_size = 8;
    first.data = {0x07, 0x00, 0xA0, 0xE3};
    SegmentFixture second;
    second.file_offset = 0x108;
    second.virtual_address = 0x1004;
    second.memory_size = 4;
    second.data = {0x00, 0x00, 0x00, 0xEF};
    aurora::ProgramImage overlap_image;
    check(aurora::load_elf32_arm(make_elf({first, second}), overlap_image).status ==
              aurora::ProgramLoadStatus::overlapping_segments,
          "overlapping PT_LOAD virtual ranges are rejected");

    aurora::ProgramImage image;
    const Bytes valid = make_elf({SegmentFixture{}});
    check(static_cast<bool>(aurora::load_elf32_arm(valid, image)),
          "initial image loads before transactional failure check");
    const std::uint64_t old_memory_size = image.memory.mapped_bytes();
    const std::uint32_t old_entry = image.entry_point;
    Bytes invalid = valid;
    invalid[0] = 0;
    const aurora::ProgramLoadResult failed = aurora::load_elf32_arm(invalid, image);
    check(!static_cast<bool>(failed), "bad replacement image fails");
    check(image.entry_point == old_entry && image.memory.mapped_bytes() == old_memory_size,
          "failed loader call leaves prior output image intact");
}

void test_session_commands_and_failed_load_preservation() {
    aurora::Session session;
    check(session.state() == aurora::SessionState::empty,
          "new session starts empty");
    check(!session.run_for(1), "empty session does not run");
    std::uint32_t register_value = 99;
    check(!session.get_register(0, register_value) && register_value == 99,
          "empty session has no readable CPU register");

    const Bytes elf = make_elf({SegmentFixture{}});
    const aurora::ProgramLoadResult loaded = session.load(elf);
    check(static_cast<bool>(loaded), "session loads valid ELF");
    check(session.state() == aurora::SessionState::ready,
          "successful load enters ready state");
    check(session.program_counter() == 0x1000, "load initializes PC to entry");
    check(session.memory() != nullptr &&
              session.memory()->mapped_bytes() ==
                  3 * aurora::AddressSpace::page_size + aurora::Session::main_stack_bytes + aurora::Kernel::tls_bytes &&
              loaded.memory_size == session.memory()->mapped_bytes(),
          "loaded session exposes sparse memory view");

    check(session.start(), "ready session starts");
    check(!session.start(), "running session does not start twice");
    const auto first_slice = session.run_for(1);
    check(first_slice && first_slice->status == aurora::RunStatus::step_limit_reached &&
              first_slice->steps_executed == 1,
          "run_for returns a bounded CPU result");
    check(session.program_counter() == 0x1004,
          "run_for advances the session CPU");
    check(session.get_register(0, register_value) && register_value == 7,
          "session exposes CPU register results");

    check(session.pause(), "running session pauses");
    check(session.state() == aurora::SessionState::paused,
          "pause enters paused state");
    const auto old_result = session.last_result();
    const std::uint32_t old_pc = session.program_counter();
    Bytes invalid = elf;
    invalid[0] = 0;
    const aurora::ProgramLoadResult failed_load = session.load(invalid);
    check(!static_cast<bool>(failed_load), "invalid replacement load fails");
    check(session.state() == aurora::SessionState::paused &&
              session.program_counter() == old_pc,
          "failed replacement preserves session state and CPU");
    check(session.last_result() && old_result &&
              session.last_result()->steps_executed == old_result->steps_executed,
          "failed replacement preserves last CPU result");
    check(!session.run_for(1), "paused session does not run");
    check(session.resume(), "paused session resumes");

    const auto fault = session.run_for(2);
    check(fault && fault->status == aurora::RunStatus::unsupported_instruction,
          "session reports unsupported instruction from program");
    check(session.state() == aurora::SessionState::faulted,
          "interpreter fault enters faulted state");
    check(session.last_result() &&
              session.last_result()->address == 0x1004,
          "last result records the fault address");

    check(session.start(), "faulted session can restart");
    check(session.state() == aurora::SessionState::running &&
              session.program_counter() == 0x1000,
          "restart resets CPU to entry");
    check(session.get_register(0, register_value) && register_value == 0,
          "restart clears CPU registers");
    check(session.stop(), "loaded session stops");
    check(session.state() == aurora::SessionState::stopped &&
              session.program_counter() == 0x1000,
          "stop resets CPU to entry and enters stopped state");
    check(!session.last_result(), "stop clears previous run result");
    check(session.start(), "stopped session starts again");
}

void test_stop_restart_preserves_guest_memory() {
    SegmentFixture segment;
    segment.flags = 7;
    segment.memory_size = 20;
    segment.data = {
        0x07, 0x00, 0xA0, 0xE3,  // MOV r0, #7
        0x01, 0x1A, 0xA0, 0xE3,  // MOV r1, #0x1000
        0x10, 0x00, 0x81, 0xE5,  // STR r0, [r1, #16]
        0xFE, 0xFF, 0xFF, 0xEA   // B .
    };
    aurora::Session session;
    check(static_cast<bool>(session.load(make_elf({segment}))), "load writable fixture");
    check(session.start(), "start writable fixture");
    const auto run = session.run_for(3);
    check(run && run->status == aurora::RunStatus::step_limit_reached,
          "fixture writes to BSS before stop");
    std::uint32_t value = 0;
    check(session.memory()->read32(0x1010, value) && value == 7,
          "BSS contains program store");
    check(session.stop() && session.start(), "stop and restart loaded program");
    check(session.memory()->read32(0x1010, value) && value == 7,
          "stop and restart preserve written memory");
    check(session.get_register(0, value) && value == 0,
          "restart resets registers despite retained memory");
    check(static_cast<bool>(session.load(make_elf({segment}))), "reload initial image");
    check(session.memory()->read32(0x1010, value) && value == 0,
          "reload restores zero-initialized BSS");
}

void test_session_hid_shared_memory() {
    aurora::Session session;
    SegmentFixture segment;
    const auto& code = aurora::fixtures::hid_demo_code;
    segment.data.resize(sizeof(code));
    segment.memory_size = sizeof(code);
    for (std::size_t i = 0; i < std::size(code); ++i) {
        put32(segment.data, i * 4, code[i]);
    }
    check(static_cast<bool>(session.load(make_elf({segment}))),
          "load program with HID shared page");
    aurora::HidInput input{};
    input.buttons = 1U;
    input.circle_x = 80;
    input.touching = true;
    input.touch_x = 123;
    input.touch_y = 45;
    check(session.update_hid(input, 77), "publish HID sample into guest memory");
    const auto* memory = session.memory();
    std::uint32_t value = 0;
    check(memory && memory->read32(aurora::Session::hid_shared_memory_base + 0x28, value) &&
              value == ((1U << 28U) | 1U), "guest sees pad and circle direction");
    check(memory->read32(aurora::Session::hid_shared_memory_base + 0xC8, value) &&
              value == 0x002D007BU, "guest sees bottom touch coordinates");
    check(memory->read32(aurora::Session::hid_shared_memory_base, value) && value == 77,
          "guest sees HID sample tick");
    check(session.start(), "start resets HID snapshot");
    check(memory->read32(aurora::Session::hid_shared_memory_base + 0x28, value) && value == 0,
          "restart clears prior HID buttons");
    check(session.update_hid(input, 78), "publish active touch");
    auto run = session.run_for(aurora::fixtures::hid_demo_step_count);
    check(run && run->status == aurora::RunStatus::step_limit_reached,
          "guest completes first HID read");
    check(session.get_register(0, value) && value == 1, "guest reads A button");
    check(session.get_register(2, value) && value == 0x002D007BU,
          "guest reads packed touch coordinates");
    check(session.get_register(3, value) && value == 1, "guest sees active touch");
    input = {};
    check(session.update_hid(input, 79), "publish released controls");
    run = session.run_for(aurora::fixtures::hid_demo_step_count);
    check(run && run->status == aurora::RunStatus::step_limit_reached,
          "guest completes another HID read without restarting");
    check(session.get_register(0, value) && value == 0, "guest sees released buttons");
    check(session.get_register(3, value) && value == 0, "guest sees touch release");
}

void test_session_stack_and_exit() {
    SegmentFixture segment;
    segment.memory_size = 16;
    segment.data = {
        0x07, 0x00, 0xA0, 0xE3,  // MOV r0, #7
        0x01, 0x00, 0x2D, 0xE9,  // PUSH {r0}
        0x03, 0x00, 0x00, 0xEF   // SVC 0x03 (ExitProcess)
    };
    constexpr std::uint32_t top = aurora::Session::main_stack_top;
    aurora::Session session;
    check(static_cast<bool>(session.load(make_elf({segment}))), "load exiting program");
    std::uint32_t value = 0;
    check(session.get_register(13, value) && value == top,
          "main thread starts at the top of its stack");

    for (int attempt = 0; attempt < 2; ++attempt) {
        check(session.start(), "start or restart an exiting program");
        const auto result = session.run_for(100);
        check(result && result->status == aurora::RunStatus::process_exited &&
                  result->steps_executed == 3 && result->address == 0x1008,
              "guest exit is reported with its address");
        check(session.state() == aurora::SessionState::exited && !session.run_for(1),
              "an exited session does not run");
        check(session.memory()->read32(top - 4U, value) && value == 7,
              "program used the mapped stack");
    }

    SegmentFixture colliding = segment;
    colliding.virtual_address = top - 0x1000U;
    check(session.load(make_elf({colliding}, top - 0x1000U)).status ==
              aurora::ProgramLoadStatus::overlapping_segments,
          "ELF over the main stack is rejected");
    SegmentFixture filling = segment;
    filling.memory_size = static_cast<std::uint32_t>(aurora::kMaxProgramMemoryBytes);
    check(session.load(make_elf({filling})).status ==
              aurora::ProgramLoadStatus::memory_limit_exceeded,
          "ELF that leaves no room for the stack is rejected");
    check(session.state() == aurora::SessionState::exited &&
              session.program_counter() == 0x100C && session.start(),
          "rejected loads preserve the previous program");
}

struct DemoRun {
    aurora::RunResult last{};
    std::size_t steps = 0;
};

DemoRun run_to_stop(aurora::Session& session, std::size_t budget) {
    DemoRun run;
    while (session.state() == aurora::SessionState::running && run.steps < 5000000) {
        const auto result = session.run_for(budget);
        check(result.has_value(), "running session returns a result");
        run.last = *result;
        run.steps += result->steps_executed;
    }
    return run;
}

void test_c_program_with_threads() {
    const std::vector<std::uint8_t> elf(std::begin(aurora::fixtures::threads_demo_elf),
                                        std::end(aurora::fixtures::threads_demo_elf));
    const std::string expected =
        "aurora: main start\n"
        "aurora: worker waiting\n"
        "aurora: main created worker\n"
        "aurora: worker 5! = 120\n"
        "aurora: main resumed\n"
        "aurora: threads ok\n";

    aurora::Session session;
    check(static_cast<bool>(session.load(elf)) && session.start(), "load C program");
    const DemoRun whole = run_to_stop(session, 1000);
    if (session.debug_output() != expected) {
        std::cerr << "status " << static_cast<int>(whole.last.status) << " at 0x" << std::hex
                  << whole.last.address << " (0x" << whole.last.instruction << ") after "
                  << std::dec << whole.steps << " steps\n" << session.debug_output();
    }
    check(session.debug_output() == expected, "C program messages and thread order");
    check(session.state() == aurora::SessionState::exited &&
              whole.last.status == aurora::RunStatus::process_exited,
          "C program exits cleanly");

    check(session.start() && session.debug_output().empty(), "restart clears messages");
    const DemoRun split = run_to_stop(session, 1);
    check(session.debug_output() == expected && split.steps == whole.steps &&
              split.last.address == whole.last.address,
          "one-instruction budgets give the same result");

    // Interrupt at points where both guest threads are alive.
    for (const bool reload : {false, true}) {
        check(session.start(), "start before interruption");
        while (session.debug_output().find("main created worker") == std::string::npos) {
            check(session.run_for(1).has_value() &&
                      session.state() == aurora::SessionState::running,
                  "reach two live threads");
        }
        check(reload ? static_cast<bool>(session.load(elf)) : session.stop(),
              "interrupt live threads");
        check(session.start(), "start after interruption");
        const DemoRun again = run_to_stop(session, 1000);
        check(session.debug_output() == expected && again.steps == whole.steps,
              "no thread survives a stop or reload");
    }
}

constexpr std::uint32_t k3dsxBase = 0x00100000;

struct RelocationFixture {
    std::uint16_t skip;
    std::uint16_t patch;
};

struct Segment3dsxFixture {
    std::vector<std::uint32_t> words;
    std::vector<RelocationFixture> absolute;
    std::vector<RelocationFixture> relative;
};

Bytes make_3dsx(const std::vector<Segment3dsxFixture>& segments, std::uint32_t bss = 0,
                std::uint16_t header_size = 32) {
    Bytes bytes(header_size + 24U, 0);
    const auto append32 = [&bytes](std::uint32_t value) {
        bytes.resize(bytes.size() + 4);
        put32(bytes, bytes.size() - 4, value);
    };
    put32(bytes, 0, 0x58534433U);
    put16(bytes, 4, header_size);
    put16(bytes, 6, 8);
    put32(bytes, 28, bss);
    for (std::size_t index = 0; index < 3; ++index) {
        const Segment3dsxFixture& segment = segments[index];
        put32(bytes, 16 + 4 * index,
              static_cast<std::uint32_t>(4 * segment.words.size()) + (index == 2 ? bss : 0));
        put32(bytes, header_size + 8 * index,
              static_cast<std::uint32_t>(segment.absolute.size()));
        put32(bytes, header_size + 8 * index + 4,
              static_cast<std::uint32_t>(segment.relative.size()));
        for (const std::uint32_t word : segment.words) {
            append32(word);
        }
    }
    for (const Segment3dsxFixture& segment : segments) {
        for (const auto* table : {&segment.absolute, &segment.relative}) {
            for (const RelocationFixture& entry : *table) {
                append32(entry.skip | (static_cast<std::uint32_t>(entry.patch) << 16U));
            }
        }
    }
    return bytes;
}

void test_3dsx_relocations() {
    const std::vector<Segment3dsxFixture> segments{
        {{7, 0x1000, 8, 0x2004}, {{1, 1}, {1, 1}}, {}},
        {{0, 0x10000000, 0x3000}, {{2, 1}}, {{0, 2}}},
        {{5, 0}, {{1, 1}}, {}},
    };
    for (const std::uint16_t header_size : {std::uint16_t{32}, std::uint16_t{44}}) {
        Bytes bytes = make_3dsx(segments, 8, header_size);
        bytes.push_back(0xFF);  // Trailing data is allowed.
        aurora::ProgramImage image;
        const aurora::ProgramLoadResult result = aurora::load_3dsx(bytes, image);
        check(static_cast<bool>(result) && result.entry_point == k3dsxBase &&
                  result.memory_size == 0x3000,
              "3DSX loads at its base");
        const auto word = [&image](std::uint32_t offset) {
            std::uint32_t value = 0;
            check(image.memory.read32(k3dsxBase + offset, value).success, "read 3DSX word");
            return value;
        };
        check(word(0) == 7 && word(4) == k3dsxBase + 0x1000 && word(8) == 8 &&
                  word(12) == k3dsxBase + 0x2004,
              "absolute relocations skip and patch words");
        check(word(0x1000) == 0xFFFFF000U && word(0x1004) == 0x7FFFEFFCU &&
                  word(0x1008) == k3dsxBase + 0x3000,
              "relative relocations and the end address");
        check(word(0x2000) == 5 && word(0x2004) == k3dsxBase && word(0x2008) == 0,
              "data and BSS");
        std::uint32_t code = 0;
        check(image.memory.fetch32(k3dsxBase, code).success &&
                  !image.memory.write32(k3dsxBase, 0).success &&
                  !image.memory.write32(k3dsxBase + 0x1000, 0).success &&
                  image.memory.write32(k3dsxBase + 0x2000, 0).success &&
                  !image.memory.fetch32(k3dsxBase + 0x2000, code).success,
              "3DSX segment permissions");
    }
}

void test_rejects_invalid_3dsx() {
    using Status = aurora::ProgramLoadStatus;
    aurora::ProgramImage image;
    const auto rejects = [&image](const Bytes& bytes, Status status, const char* message) {
        check(aurora::load_3dsx(bytes, image).status == status &&
                  image.memory.mapped_bytes() == 0,
              message);
    };
    const auto patched = [](Bytes bytes, std::size_t offset, std::uint32_t value) {
        put32(bytes, offset, value);
        return bytes;
    };
    const Bytes valid = make_3dsx({{{0x1000}, {{0, 1}}, {}}, {}, {{1}, {}, {}}}, 4);
    for (std::size_t size = 0; size < valid.size(); ++size) {
        rejects(Bytes(valid.begin(), valid.begin() + static_cast<std::ptrdiff_t>(size)),
                Status::truncated_input, "every truncation is rejected");
    }
    rejects(patched(valid, 0, 0), Status::bad_magic, "bad 3DSX magic");
    rejects(patched(valid, 4, 0x0008001FU), Status::invalid_header, "short header size");
    rejects(patched(valid, 4, 0x000C0020U), Status::invalid_header, "relocation header size");
    rejects(patched(valid, 8, 1), Status::invalid_header, "unknown version");
    rejects(patched(valid, 16, 0), Status::invalid_load_segment, "no code");
    rejects(patched(valid, 28, 9), Status::invalid_load_segment, "BSS larger than data");
    rejects(patched(valid, 20, 0xFFFFFFFFU), Status::memory_limit_exceeded, "huge segment");
    rejects(patched(valid, 32, 0xFFFFFFFFU), Status::truncated_input, "huge table");

    rejects(make_3dsx({{{0}, {{0, 2}}, {}}, {}, {}}), Status::invalid_relocation,
            "patch past the segment");
    rejects(make_3dsx({{{0}, {}, {}}, {}, {{0}, {{1, 1}}, {}}}, 4),
            Status::invalid_relocation, "patch inside the BSS");
    rejects(make_3dsx({{{0x10000000}, {{0, 1}}, {}}, {}, {}}), Status::invalid_relocation,
            "absolute relocation subtype");
    rejects(make_3dsx({{{0x20000000}, {}, {{0, 1}}}, {}, {}}), Status::invalid_relocation,
            "relative relocation subtype");
    rejects(make_3dsx({{{0x1004}, {{0, 1}}, {}}, {}, {}}), Status::invalid_relocation,
            "target past the program");
    rejects(make_3dsx({{{0}, {}, {}}, {{}, {{0, 0}}, {}}, {}}), Status::invalid_relocation,
            "relocation of an empty segment");
}

void test_3dsx_restart_restores_data() {
    const Bytes bytes = make_3dsx({
        {{0xE59F0004U,    // LDR r0, [pc, #4]
          0xE5800000U,    // STR r0, [r0]
          0xEF000003U,    // SVC 0x03 (ExitProcess)
          0x1000U},
         {{3, 1}},
         {}},
        {},
        {{5}, {}, {}},
    });
    constexpr std::uint32_t data = k3dsxBase + 0x1000;
    aurora::Session session;
    check(static_cast<bool>(session.load(bytes)), "session loads a 3DSX");
    for (const bool stop : {false, true}) {
        std::uint32_t value = 0;
        check(session.start() && session.memory()->read32(data, value) && value == 5,
              "start restores the data segment");
        const auto result = session.run_for(10);
        check(result && result->status == aurora::RunStatus::process_exited &&
                  session.memory()->read32(data, value) && value == data,
              "3DSX program writes its data");
        if (stop) {
            check(session.stop() && session.memory()->read32(data, value) && value == 5,
                  "stop restores the data segment");
        }
    }
}

void test_libctru_program() {
    const Bytes bytes(std::begin(aurora::fixtures::ctru_demo_3dsx),
                      std::end(aurora::fixtures::ctru_demo_3dsx));
    const std::string expected =
        "ctru: srv init ok\n"
        "ctru: apt init ok\n"
        "ctru: hid init ok\n"
        "ctru: hid scan ok\n"
        "ctru: main start\n"
        "ctru: sqrt(2)=1.4142 1/3=0.333333 ok\n"
        "ctru: worker start\n"
        "ctru: main saw worker\n"
        "ctru: total=44\n"
        "ctru: all ok\n";

    aurora::Session session;
    const aurora::ProgramLoadResult loaded = session.load(bytes);
    check(static_cast<bool>(loaded) && session.start(), "load libctru program");
    const DemoRun whole = run_to_stop(session, 1000);
    if (session.debug_output() != expected ||
        session.state() != aurora::SessionState::exited) {
        std::cerr << "status " << static_cast<int>(whole.last.status) << " at 0x" << std::hex
                  << whole.last.address << " (0x" << whole.last.instruction << ") after "
                  << std::dec << whole.steps << " steps\n" << session.debug_output();
    }
    if (session.state() != aurora::SessionState::exited) {
        // Temporary diagnostics for this fixture build.
        for (std::uint32_t address : {0x0011395CU, 0x00114DA4U, 0x00114D40U,
                                      aurora::Kernel::tls_base + 0x80U,
                                      aurora::Kernel::tls_base + 0x84U}) {
            std::uint32_t value = 0;
            if (session.memory()->read32(address, value)) {
                std::cerr << "fixture 0x" << std::hex << address << " = 0x" << value << '\n';
            }
        }
        std::cerr << std::dec;
    }
    check(session.debug_output() == expected, "libctru program messages");
    check(session.state() == aurora::SessionState::exited, "libctru program exits cleanly");
    check(session.memory()->mapped_bytes() == loaded.memory_size,
          "libctru releases its heaps on exit");

    check(session.start(), "restart libctru program");
    const DemoRun split = run_to_stop(session, 1);
    check(session.debug_output() == expected && split.steps == whole.steps,
          "a restarted libctru program gives the same result with small budgets");

    for (const bool reload : {false, true}) {
        check(session.start(), "start before interruption");
        while (session.debug_output().find("worker start") == std::string::npos) {
            check(session.run_for(1).has_value() &&
                      session.state() == aurora::SessionState::running,
                  "reach the libctru worker");
        }
        check(reload ? static_cast<bool>(session.load(bytes)) : session.stop(),
              "interrupt the libctru program");
        check(session.memory()->mapped_bytes() == loaded.memory_size,
              "interruption releases the heaps");
        check(session.start(), "start after interruption");
        const DemoRun again = run_to_stop(session, 1000);
        check(session.debug_output() == expected && again.steps == whole.steps,
              "interruption leaves no libctru state behind");
    }
}

}  // namespace

int main() {
    test_loads_arm_elf_and_zero_fills_bss();
    test_rejects_invalid_elf_shapes();
    test_overlap_detection_and_transactional_output();
    test_session_commands_and_failed_load_preservation();
    test_stop_restart_preserves_guest_memory();
    test_session_hid_shared_memory();
    test_session_stack_and_exit();
    test_c_program_with_threads();
    test_3dsx_relocations();
    test_rejects_invalid_3dsx();
    test_3dsx_restart_restores_data();
    test_libctru_program();
    std::cout << "All aurora program tests passed.\n";
    return EXIT_SUCCESS;
}
