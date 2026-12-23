#pragma once

#include <aurora/core.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aurora {

// The first loader uses a zero-based linear memory image. Addresses above this
// limit are rejected; a sparse address space is a future replacement.
constexpr std::size_t kMaxProgramMemoryBytes = 64U * 1024U * 1024U;
constexpr std::size_t kMaxElfFileBytes = 64U * 1024U * 1024U;

enum class ProgramLoadStatus {
    success,
    input_too_large,
    truncated_input,
    bad_magic,
    unsupported_elf_class,
    unsupported_endianness,
    unsupported_elf_version,
    unsupported_file_type,
    unsupported_machine,
    invalid_header,
    unsupported_dynamic_linking,
    invalid_program_header_table,
    invalid_load_segment,
    memory_limit_exceeded,
    overlapping_segments,
    no_load_segments,
    entry_not_executable,
    allocation_failed,
};

struct ProgramImage {
    ProgramImage();
    ProgramImage(std::size_t memory_size, std::uint32_t entry);

    Memory memory;
    std::uint32_t entry_point = 0;
};

struct ProgramLoadResult {
    ProgramLoadStatus status = ProgramLoadStatus::invalid_header;
    std::string diagnostic;
    std::uint32_t entry_point = 0;
    std::size_t memory_size = 0;

    explicit operator bool() const noexcept {
        return status == ProgramLoadStatus::success;
    }
};

// Loads a static ELF32 little-endian ARM ET_EXEC image. `out` is replaced only
// on success, so callers can keep using an existing program after a bad load.
ProgramLoadResult load_elf32_arm(const std::vector<std::uint8_t>& bytes,
                                 ProgramImage& out);

enum class SessionState {
    empty,
    ready,
    running,
    paused,
    stopped,
    faulted,
};

// Synchronous session owner. The caller must serialize access from one thread.
class Session final {
public:
    ProgramLoadResult load(const std::vector<std::uint8_t>& bytes);

    // Start (also from stopped/faulted) resets CPU and last result, retaining
    // current guest memory. Reload the ELF to restore its initial memory.
    bool start() noexcept;
    bool pause() noexcept;
    bool resume() noexcept;
    // Stop resets CPU and last result, but retains loaded/written guest memory.
    bool stop() noexcept;

    // Returns no result unless the session was running. A budget-exhausted
    // result leaves it running; an interpreter fault moves it to faulted.
    std::optional<RunResult> run_for(std::size_t max_instructions) noexcept;

    SessionState state() const noexcept;
    const std::optional<RunResult>& last_result() const noexcept;
    std::uint32_t program_counter() const noexcept;
    bool get_register(std::size_t index, std::uint32_t& value) const noexcept;
    const Memory* memory() const noexcept;

private:
    ProgramImage program_;
    Cpu cpu_;
    SessionState state_ = SessionState::empty;
    std::optional<RunResult> last_result_;
    bool loaded_ = false;
};

}  // namespace aurora
