#include <aurora/program.hpp>

#include <algorithm>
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

ProgramLoadResult Session::load(const std::vector<std::uint8_t>& bytes) {
    ProgramImage candidate;
    ProgramLoadResult result = load_elf32_arm(bytes, candidate);
    if (!result) {
        return result;
    }

    constexpr struct {
        std::uint32_t base;
        std::uint32_t size;
    } thread_areas[] = {
        {main_stack_top - main_stack_bytes, main_stack_bytes},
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
    kernel_ = std::move(kernel);
    state_ = SessionState::ready;
    last_result_.reset();
    return result;
}

bool Session::start() noexcept {
    if (!kernel_ || state_ == SessionState::running ||
        state_ == SessionState::paused ||
        !kernel_->reset(program_.memory, program_.entry_point, main_stack_top)) {
        return false;
    }
    last_result_.reset();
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
    if (!kernel_ ||
        !kernel_->reset(program_.memory, program_.entry_point, main_stack_top)) {
        return false;
    }
    last_result_.reset();
    state_ = SessionState::stopped;
    return true;
}

std::optional<RunResult> Session::run_for(std::size_t max_instructions) noexcept {
    if (state_ != SessionState::running) {
        return std::nullopt;
    }
    last_result_ = kernel_->run(program_.memory, max_instructions);
    if (last_result_->status == RunStatus::process_exited) {
        state_ = SessionState::exited;
    } else if (last_result_->status != RunStatus::step_limit_reached) {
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
