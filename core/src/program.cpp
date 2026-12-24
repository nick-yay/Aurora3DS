#include <aurora/program.hpp>

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace aurora {
namespace {

constexpr std::size_t kElfHeaderSize = 52;
constexpr std::size_t kProgramHeaderSize = 32;
constexpr std::uint32_t k3dsxMagic = 0x58534433;  // "3DSX"
constexpr std::size_t k3dsxHeaderSize = 32;
constexpr std::size_t k3dsxRelocationHeaderSize = 8;
constexpr std::uint32_t k3dsxBase = 0x00100000;
constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;
constexpr std::uint32_t kPtInterp = 3;
constexpr std::uint32_t kPfExecute = 1;
constexpr std::uint32_t kPfWrite = 2;
constexpr std::uint32_t kPfRead = 4;

struct LoadSegment {
    std::uint32_t file_offset;
    std::uint32_t virtual_address;
    std::uint32_t file_size;
    std::uint32_t memory_size;
    std::uint32_t flags;
    std::uint32_t alignment;
};

std::uint16_t read_u16(const std::vector<std::uint8_t>& bytes,
                       std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(bytes[offset]) |
           static_cast<std::uint16_t>(
               static_cast<std::uint16_t>(bytes[offset + 1]) << 8U);
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes,
                       std::size_t offset) noexcept {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}

bool range_fits(std::uint64_t offset, std::uint64_t length,
                std::uint64_t size) noexcept {
    return offset <= size && length <= size - offset;
}

bool is_power_of_two(std::uint32_t value) noexcept {
    return value != 0 && (value & (value - 1U)) == 0;
}

ProgramLoadResult failure(ProgramLoadStatus status, const char* diagnostic) {
    return {status, diagnostic, 0, 0};
}

}  // namespace

ProgramImage::ProgramImage() = default;

ProgramLoadResult load_elf32_arm(const std::vector<std::uint8_t>& bytes,
                                 ProgramImage& out) {
    if (bytes.size() > kMaxElfFileBytes) {
        return failure(ProgramLoadStatus::input_too_large,
                       "ELF input exceeds the 64 MiB file limit");
    }
    if (bytes.size() < kElfHeaderSize) {
        return failure(ProgramLoadStatus::truncated_input,
                       "ELF header is truncated");
    }
    if (bytes[0] != 0x7FU || bytes[1] != 'E' || bytes[2] != 'L' ||
        bytes[3] != 'F') {
        return failure(ProgramLoadStatus::bad_magic, "ELF magic is missing");
    }
    if (bytes[4] != 1) {
        return failure(ProgramLoadStatus::unsupported_elf_class,
                       "only ELF32 is supported");
    }
    if (bytes[5] != 1) {
        return failure(ProgramLoadStatus::unsupported_endianness,
                       "only little-endian ELF is supported");
    }
    if (bytes[6] != 1 || read_u32(bytes, 20) != 1) {
        return failure(ProgramLoadStatus::unsupported_elf_version,
                       "only ELF version 1 is supported");
    }
    if (read_u16(bytes, 16) != 2) {
        return failure(ProgramLoadStatus::unsupported_file_type,
                       "only static ET_EXEC programs are supported");
    }
    if (read_u16(bytes, 18) != 40) {
        return failure(ProgramLoadStatus::unsupported_machine,
                       "ELF machine must be ARM");
    }

    const std::uint32_t entry = read_u32(bytes, 24);
    const std::uint32_t phoff = read_u32(bytes, 28);
    const std::uint16_t ehsize = read_u16(bytes, 40);
    const std::uint16_t phentsize = read_u16(bytes, 42);
    const std::uint16_t phnum = read_u16(bytes, 44);
    if (ehsize != kElfHeaderSize || phentsize != kProgramHeaderSize) {
        return failure(ProgramLoadStatus::invalid_header,
                       "ELF header or program-header size is invalid");
    }
    if (phnum == 0) {
        return failure(ProgramLoadStatus::no_load_segments,
                       "ELF contains no program headers");
    }
    const std::uint64_t table_size =
        static_cast<std::uint64_t>(phnum) * kProgramHeaderSize;
    if (phoff < kElfHeaderSize || phnum == 0xFFFFU ||
        !range_fits(phoff, table_size, bytes.size())) {
        return failure(ProgramLoadStatus::invalid_program_header_table,
                       "ELF program-header table is truncated or out of bounds");
    }

    try {
        std::vector<LoadSegment> segments;
        segments.reserve(phnum);
        std::uint64_t total_memory = 0;

        for (std::uint32_t index = 0; index < phnum; ++index) {
            const std::size_t offset = static_cast<std::size_t>(phoff) +
                                      static_cast<std::size_t>(index) *
                                          kProgramHeaderSize;
            const std::uint32_t type = read_u32(bytes, offset);
            if (type == kPtDynamic || type == kPtInterp) {
                return failure(ProgramLoadStatus::unsupported_dynamic_linking,
                               "dynamic ELF loading and interpreters are unsupported");
            }
            if (type != kPtLoad) {
                continue;
            }

            LoadSegment segment{};
            segment.file_offset = read_u32(bytes, offset + 4);
            segment.virtual_address = read_u32(bytes, offset + 8);
            segment.file_size = read_u32(bytes, offset + 16);
            segment.memory_size = read_u32(bytes, offset + 20);
            segment.flags = read_u32(bytes, offset + 24);
            segment.alignment = read_u32(bytes, offset + 28);

            if (segment.file_size > segment.memory_size ||
                !range_fits(segment.file_offset, segment.file_size,
                            bytes.size())) {
                return failure(ProgramLoadStatus::invalid_load_segment,
                               "PT_LOAD file size or file range is invalid");
            }
            if (segment.alignment > 1 &&
                (!is_power_of_two(segment.alignment) ||
                 (segment.virtual_address % segment.alignment) !=
                     (segment.file_offset % segment.alignment))) {
                return failure(ProgramLoadStatus::invalid_load_segment,
                               "PT_LOAD alignment is invalid or incongruent");
            }

            const std::uint64_t segment_end =
                static_cast<std::uint64_t>(segment.virtual_address) +
                segment.memory_size;
            if (segment_end > (std::uint64_t{1} << 32U)) {
                return failure(ProgramLoadStatus::memory_limit_exceeded,
                               "PT_LOAD exceeds the 32-bit guest address space");
            }
            total_memory += segment.memory_size;
            if (total_memory > kMaxProgramMemoryBytes) {
                return failure(ProgramLoadStatus::memory_limit_exceeded,
                               "PT_LOAD segments exceed the 64 MiB memory budget");
            }

            segments.push_back(segment);
        }

        if (segments.empty()) {
            return failure(ProgramLoadStatus::no_load_segments,
                           "ELF contains no PT_LOAD segments");
        }

        std::sort(segments.begin(), segments.end(),
                  [](const LoadSegment& left, const LoadSegment& right) {
                      return left.virtual_address < right.virtual_address;
                  });
        const LoadSegment* previous_nonempty = nullptr;
        for (const LoadSegment& segment : segments) {
            if (segment.memory_size == 0) {
                continue;
            }
            if (previous_nonempty != nullptr) {
                const std::uint64_t previous_end =
                    static_cast<std::uint64_t>(previous_nonempty->virtual_address) +
                    previous_nonempty->memory_size;
                if (segment.virtual_address < previous_end) {
                    return failure(ProgramLoadStatus::overlapping_segments,
                                   "PT_LOAD virtual memory ranges overlap");
                }
            }
            previous_nonempty = &segment;
        }

        bool entry_is_executable = false;
        if ((entry & 3U) == 0) {
            for (const LoadSegment& segment : segments) {
                if ((segment.flags & kPfExecute) == 0 ||
                    segment.memory_size < 4) {
                    continue;
                }
                const std::uint64_t begin = segment.virtual_address;
                const std::uint64_t end = begin + segment.memory_size;
                if (entry >= begin && static_cast<std::uint64_t>(entry) + 4 <= end) {
                    entry_is_executable = true;
                    break;
                }
            }
        }
        if (!entry_is_executable) {
            return failure(ProgramLoadStatus::entry_not_executable,
                           "ELF entry must be word-aligned inside an executable PT_LOAD");
        }

        std::map<std::uint64_t, Permission> page_permissions;
        for (const LoadSegment& segment : segments) {
            if (segment.memory_size == 0) {
                continue;
            }
            const std::uint64_t begin =
                static_cast<std::uint64_t>(segment.virtual_address) &
                ~(AddressSpace::page_size - 1U);
            const std::uint64_t end =
                ((static_cast<std::uint64_t>(segment.virtual_address) +
                  segment.memory_size + AddressSpace::page_size - 1U) /
                 AddressSpace::page_size) * AddressSpace::page_size;
            Permission permissions = Permission::none;
            if ((segment.flags & kPfRead) != 0) permissions = permissions | Permission::read;
            if ((segment.flags & kPfWrite) != 0) permissions = permissions | Permission::write;
            if ((segment.flags & kPfExecute) != 0) permissions = permissions | Permission::execute;
            for (std::uint64_t page = begin; page < end; page += AddressSpace::page_size) {
                auto inserted = page_permissions.emplace(page, permissions);
                if (!inserted.second) {
                    inserted.first->second = inserted.first->second | permissions;
                }
            }
        }

        std::vector<std::tuple<std::uint32_t, std::uint64_t, Permission>> mappings;
        for (auto page = page_permissions.begin(); page != page_permissions.end();) {
            const std::uint64_t begin = page->first;
            const Permission permissions = page->second;
            std::uint64_t end = begin + AddressSpace::page_size;
            auto next = std::next(page);
            while (next != page_permissions.end() && next->first == end &&
                   next->second == permissions) {
                end += AddressSpace::page_size;
                ++next;
            }
            mappings.emplace_back(static_cast<std::uint32_t>(begin), end - begin,
                                  permissions);
            page = next;
        }

        ProgramImage candidate;
        candidate.entry_point = entry;
        for (const auto& mapping : mappings) {
            const auto base = std::get<0>(mapping);
            const auto size = std::get<1>(mapping);
            const Permission final_permissions = std::get<2>(mapping);
            const Permission loading_permissions = final_permissions | Permission::write;
            const AddressSpaceStatus mapped =
                candidate.memory.map(base, size, loading_permissions);
            if (!mapped) {
                if (mapped.error.reason == AddressSpaceErrorReason::allocation_failure) {
                    return failure(ProgramLoadStatus::allocation_failed,
                                   "not enough memory to map ELF segments");
                }
                return failure(ProgramLoadStatus::memory_limit_exceeded,
                               "ELF mapped regions exceed address-space limits");
            }
        }
        for (const LoadSegment& segment : segments) {
            for (std::uint32_t byte = 0; byte < segment.file_size; ++byte) {
                const std::uint32_t address = segment.virtual_address + byte;
                if (!candidate.memory.write8(address, bytes[
                        static_cast<std::size_t>(segment.file_offset) + byte])) {
                    return failure(ProgramLoadStatus::invalid_load_segment,
                                   "validated PT_LOAD could not be copied into memory");
                }
            }
        }
        for (const auto& mapping : mappings) {
            if (!candidate.memory.protect(std::get<0>(mapping), std::get<1>(mapping),
                                          std::get<2>(mapping))) {
                return failure(ProgramLoadStatus::invalid_load_segment,
                               "validated PT_LOAD permissions could not be applied");
            }
        }

        ProgramLoadResult result{ProgramLoadStatus::success,
                                 "ELF32 ARM program loaded", entry,
                                 static_cast<std::size_t>(candidate.memory.mapped_bytes())};
        out = std::move(candidate);
        return result;
    } catch (const std::bad_alloc&) {
        return failure(ProgramLoadStatus::allocation_failed,
                       "not enough memory to load the ELF image");
    }
}

ProgramLoadResult load_3dsx(const std::vector<std::uint8_t>& bytes,
                            ProgramImage& out) {
    if (bytes.size() > kMaxElfFileBytes) {
        return failure(ProgramLoadStatus::input_too_large,
                       "3DSX input exceeds the 64 MiB file limit");
    }
    if (bytes.size() < k3dsxHeaderSize) {
        return failure(ProgramLoadStatus::truncated_input,
                       "3DSX header is truncated");
    }
    if (read_u32(bytes, 0) != k3dsxMagic) {
        return failure(ProgramLoadStatus::bad_magic, "3DSX magic is missing");
    }
    const std::uint16_t header_size = read_u16(bytes, 4);
    if (header_size < k3dsxHeaderSize ||
        read_u16(bytes, 6) != k3dsxRelocationHeaderSize ||
        read_u32(bytes, 8) != 0 || read_u32(bytes, 12) != 0) {
        return failure(ProgramLoadStatus::invalid_header,
                       "3DSX header sizes, version, or flags are unsupported");
    }

    struct Segment {
        std::uint32_t memory_size;
        std::uint32_t file_size;
        Permission permissions;
        std::uint32_t base;
        std::uint64_t mapped_size;
        std::array<std::uint32_t, 2> relocations;  // Absolute, then relative.
    };
    const std::uint32_t code_size = read_u32(bytes, 16);
    const std::uint32_t rodata_size = read_u32(bytes, 20);
    const std::uint32_t data_size = read_u32(bytes, 24);
    const std::uint32_t bss_size = read_u32(bytes, 28);
    if (code_size < 4 || bss_size > data_size) {
        return failure(ProgramLoadStatus::invalid_load_segment,
                       "3DSX has no code or its BSS exceeds the data segment");
    }
    std::array<Segment, 3> segments{{
        {code_size, code_size, Permission::read | Permission::execute, 0, 0, {}},
        {rodata_size, rodata_size, Permission::read, 0, 0, {}},
        {data_size, data_size - bss_size, Permission::read | Permission::write, 0, 0, {}},
    }};

    std::uint64_t total_memory = 0;
    for (Segment& segment : segments) {
        segment.base = static_cast<std::uint32_t>(k3dsxBase + total_memory);
        segment.mapped_size =
            (std::uint64_t{segment.memory_size} + AddressSpace::page_size - 1U) /
            AddressSpace::page_size * AddressSpace::page_size;
        total_memory += segment.mapped_size;
        if (total_memory > kMaxProgramMemoryBytes) {
            return failure(ProgramLoadStatus::memory_limit_exceeded,
                           "3DSX segments exceed the 64 MiB memory budget");
        }
    }

    std::uint64_t segment_offset =
        header_size + segments.size() * k3dsxRelocationHeaderSize;
    if (segment_offset > bytes.size()) {
        return failure(ProgramLoadStatus::truncated_input,
                       "3DSX relocation headers are truncated");
    }
    std::uint64_t relocation_offset = segment_offset;
    std::uint64_t relocation_count = 0;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        Segment& segment = segments[index];
        const std::size_t header = header_size + index * k3dsxRelocationHeaderSize;
        segment.relocations = {read_u32(bytes, header), read_u32(bytes, header + 4)};
        relocation_count += std::uint64_t{segment.relocations[0]} + segment.relocations[1];
        relocation_offset += segment.file_size;
    }
    if (!range_fits(relocation_offset, relocation_count * 4U, bytes.size())) {
        return failure(ProgramLoadStatus::truncated_input,
                       "3DSX segments or relocation tables are truncated");
    }

    try {
        ProgramImage candidate;
        candidate.entry_point = k3dsxBase;
        for (const Segment& segment : segments) {
            if (segment.memory_size == 0) {
                if (segment.relocations[0] != 0 || segment.relocations[1] != 0) {
                    return failure(ProgramLoadStatus::invalid_relocation,
                                   "3DSX relocates an empty segment");
                }
                continue;
            }

            const auto file_begin =
                bytes.begin() + static_cast<std::ptrdiff_t>(segment_offset);
            std::vector<std::uint8_t> contents(
                file_begin, file_begin + static_cast<std::ptrdiff_t>(segment.file_size));
            segment_offset += segment.file_size;
            contents.resize(static_cast<std::size_t>(segment.mapped_size));

            // Each table restarts at the beginning of the segment and lists how
            // many words to skip and then how many to patch.
            for (std::size_t kind = 0; kind < segment.relocations.size(); ++kind) {
                const bool relative = kind == 1;
                std::uint64_t word = 0;
                for (std::uint32_t entry = 0; entry < segment.relocations[kind]; ++entry) {
                    const auto table = static_cast<std::size_t>(relocation_offset);
                    word += read_u16(bytes, table);
                    const std::uint64_t end = word + read_u16(bytes, table + 2);
                    relocation_offset += 4;
                    if (end > word && end * 4U > segment.file_size) {
                        return failure(ProgramLoadStatus::invalid_relocation,
                                       "3DSX relocation is outside its segment");
                    }
                    for (; word < end; ++word) {
                        const auto offset = static_cast<std::size_t>(word * 4U);
                        const std::uint32_t original = read_u32(contents, offset);
                        const std::uint32_t target = original & 0x0FFFFFFFU;
                        const std::uint32_t subtype = original >> 28U;
                        if (target > total_memory || subtype > (relative ? 1U : 0U)) {
                            return failure(ProgramLoadStatus::invalid_relocation,
                                           "3DSX relocation has a bad target or type");
                        }
                        std::uint32_t value = k3dsxBase + target;
                        if (relative) {
                            value -= segment.base + static_cast<std::uint32_t>(offset);
                            if (subtype == 1) {
                                value &= 0x7FFFFFFFU;  // R_ARM_PREL31
                            }
                        }
                        for (std::size_t byte = 0; byte < 4; ++byte) {
                            contents[offset + byte] =
                                static_cast<std::uint8_t>(value >> (8U * byte));
                        }
                    }
                }
            }

            const AddressSpaceStatus mapped = candidate.memory.map(
                segment.base, segment.mapped_size, Permission::write);
            if (!mapped) {
                return mapped.error.reason == AddressSpaceErrorReason::allocation_failure
                           ? failure(ProgramLoadStatus::allocation_failed,
                                     "not enough memory to map 3DSX segments")
                           : failure(ProgramLoadStatus::memory_limit_exceeded,
                                     "3DSX segments exceed address-space limits");
            }
            for (std::size_t byte = 0; byte < segment.file_size; ++byte) {
                candidate.memory.write8(segment.base + static_cast<std::uint32_t>(byte),
                                        contents[byte]);
            }
            if (!candidate.memory.protect(segment.base, segment.mapped_size,
                                          segment.permissions)) {
                return failure(ProgramLoadStatus::invalid_load_segment,
                               "3DSX segment permissions could not be applied");
            }
            if (segment.permissions == (Permission::read | Permission::write)) {
                candidate.restored_base = segment.base;
                candidate.restored_data = std::move(contents);
            }
        }

        ProgramLoadResult result{ProgramLoadStatus::success, "3DSX program loaded",
                                 candidate.entry_point,
                                 static_cast<std::size_t>(candidate.memory.mapped_bytes())};
        out = std::move(candidate);
        return result;
    } catch (const std::bad_alloc&) {
        return failure(ProgramLoadStatus::allocation_failed,
                       "not enough memory to load the 3DSX image");
    }
}

ProgramLoadResult Session::load(const std::vector<std::uint8_t>& bytes) {
    ProgramImage candidate;
    const bool is_3dsx = bytes.size() >= 4 && read_u32(bytes, 0) == k3dsxMagic;
    ProgramLoadResult result = is_3dsx ? load_3dsx(bytes, candidate)
                                       : load_elf32_arm(bytes, candidate);
    if (!result) {
        return result;
    }

    constexpr struct {
        std::uint32_t base;
        std::uint32_t size;
    } thread_areas[] = {
        {main_stack_top - main_stack_bytes, main_stack_bytes},
        // libctru reads the shared configuration page during srvInit.
        {0x1FF80000U, 0x1000U},
        {Session::hid_shared_memory_base, 0x1000U},
        {Kernel::tls_base, Kernel::tls_bytes},
    };
    for (const auto& area : thread_areas) {
        const AddressSpaceStatus mapped = candidate.memory.map(
            area.base, area.size, Permission::read | Permission::write);
        if (mapped) {
            continue;
        }
        switch (mapped.error.reason) {
        case AddressSpaceErrorReason::overlap:
            return failure(ProgramLoadStatus::overlapping_segments,
                           "program segments overlap the main stack or thread-local storage");
        case AddressSpaceErrorReason::allocation_failure:
            return failure(ProgramLoadStatus::allocation_failed,
                           "not enough memory for the main stack or thread-local storage");
        default:
            return failure(ProgramLoadStatus::memory_limit_exceeded,
                           "no address space left for the main stack or thread-local storage");
        }
    }
    // Select the modern srv: startup path. Other shared configuration fields
    // remain zero until their guest-visible semantics are implemented.
    if (!candidate.memory.write8(0x1FF80002U, 0x39U) ||
        !candidate.memory.protect(0x1FF80000U, 0x1000U, Permission::read)) {
        return failure(ProgramLoadStatus::allocation_failed,
                       "could not initialize the shared configuration page");
    }
    HidSharedMemory initial_hid;
    initial_hid.reset();
    const auto& hid_image = initial_hid.image();
    for (std::size_t i = 0; i < hid_image.size(); ++i) {
        if (!candidate.memory.write8(Session::hid_shared_memory_base +
                                         static_cast<std::uint32_t>(i), hid_image[i])) {
            return failure(ProgramLoadStatus::allocation_failed,
                           "could not initialize HID shared memory");
        }
    }

    std::unique_ptr<Kernel> kernel;
    try {
        kernel = std::make_unique<Kernel>();
    } catch (const std::bad_alloc&) {
    }
    if (!kernel ||
        !kernel->reset(candidate.memory, candidate.entry_point, main_stack_top)) {
        return failure(ProgramLoadStatus::allocation_failed,
                       "not enough memory for the kernel state");
    }

    result.memory_size = static_cast<std::size_t>(candidate.memory.mapped_bytes());
    program_ = std::move(candidate);
    hid_.reset();
    kernel_ = std::move(kernel);
    state_ = SessionState::ready;
    last_result_.reset();
    return result;
}

bool Session::reset_program() noexcept {
    if (!kernel_ ||
        !kernel_->reset(program_.memory, program_.entry_point, main_stack_top)) {
        return false;
    }
    std::uint32_t address = program_.restored_base;
    for (const std::uint8_t byte : program_.restored_data) {
        if (!program_.memory.write8(address++, byte)) {
            return false;
        }
    }
    hid_.reset();
    const auto& hid_image = hid_.image();
    for (std::size_t i = 0; i < hid_image.size(); ++i) {
        if (!program_.memory.write8(hid_shared_memory_base +
                                        static_cast<std::uint32_t>(i), hid_image[i])) {
            return false;
        }
    }
    last_result_.reset();
    return true;
}

bool Session::start() noexcept {
    if (state_ == SessionState::running || state_ == SessionState::paused ||
        !reset_program()) {
        return false;
    }
    state_ = SessionState::running;
    return true;
}

bool Session::pause() noexcept {
    if (state_ != SessionState::running) {
        return false;
    }
    state_ = SessionState::paused;
    return true;
}

bool Session::resume() noexcept {
    if (state_ != SessionState::paused) {
        return false;
    }
    state_ = SessionState::running;
    return true;
}

bool Session::stop() noexcept {
    if (!reset_program()) {
        return false;
    }
    state_ = SessionState::stopped;
    return true;
}

bool Session::update_hid(const HidInput& input, std::uint64_t tick) noexcept {
    if (!kernel_) return false;
    hid_.sample(input, tick);
    const auto& image = hid_.image();
    for (std::size_t i = 0; i < image.size(); ++i) {
        if (!program_.memory.write8(hid_shared_memory_base +
                                        static_cast<std::uint32_t>(i), image[i])) {
            return false;
        }
    }
    return kernel_->publish_hid(program_.memory, image);
}

std::optional<RunResult> Session::run_for(std::size_t max_instructions) noexcept {
    if (state_ != SessionState::running) {
        return std::nullopt;
    }
    last_result_ = kernel_->run(program_.memory, max_instructions);
    if (last_result_->status == RunStatus::process_exited) {
        state_ = SessionState::exited;
    } else if (last_result_->status != RunStatus::step_limit_reached &&
               last_result_->status != RunStatus::waiting_for_input) {
        state_ = SessionState::faulted;
    }
    return last_result_;
}

SessionState Session::state() const noexcept {
    return state_;
}

const std::optional<RunResult>& Session::last_result() const noexcept {
    return last_result_;
}

std::uint32_t Session::program_counter() const noexcept {
    return kernel_ ? kernel_->visible_state().program_counter : 0;
}

bool Session::get_register(std::size_t index, std::uint32_t& value) const noexcept {
    if (!kernel_) {
        return false;
    }
    const CpuState state = kernel_->visible_state();
    if (index >= state.registers.size()) {
        return false;
    }
    value = state.registers[index];
    return true;
}

const std::string& Session::debug_output() const noexcept {
    static const std::string empty;
    return kernel_ ? kernel_->debug_output() : empty;
}

const AddressSpace* Session::memory() const noexcept {
    return kernel_ ? &program_.memory : nullptr;
}

}  // namespace aurora
