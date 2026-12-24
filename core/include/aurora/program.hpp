#pragma once

#include <aurora/core.hpp>
#include <aurora/kernel.hpp>
#include <aurora/hid.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace aurora {

constexpr std::size_t kMaxElfFileBytes = 64U * 1024U * 1024U;
constexpr std::size_t kMaxProgramMemoryBytes =
    static_cast<std::size_t>(AddressSpace::max_mapped_bytes);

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
    invalid_relocation,
    allocation_failed,
};

struct ProgramImage {
    ProgramImage();

    AddressSpace memory;
    std::uint32_t entry_point = 0;
    // Writable memory that the session restores before each run. Only 3DSX
    // images use it: their C runtime expects freshly loaded data.
    std::uint32_t restored_base = 0;
    std::vector<std::uint8_t> restored_data;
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

// Loads a 3DSX image at its fixed base with the same `out` guarantee. Trailing
// bytes, such as an SMDH icon or a RomFS, are ignored.
ProgramLoadResult load_3dsx(const std::vector<std::uint8_t>& bytes,
                            ProgramImage& out);

enum class SessionState {
    empty,
    ready,
    running,
    paused,
    stopped,
    faulted,
    exited,
};

// Synchronous session owner. The caller must serialize access from one thread.
class Session final {
public:
    static constexpr std::uint32_t hid_shared_memory_base = 0x1FF81000U;
    // The main thread's stack is a project choice, not a 3DS-defined layout.
    static constexpr std::uint32_t main_stack_top = 0x10000000;
    static constexpr std::uint32_t main_stack_bytes = 32U * 1024U;

    // Accepts an ELF or a 3DSX, chosen by its magic.
    // Maps the program, the main stack, and thread-local storage. A failure,
    // including overlaps between them, keeps the previously loaded program.
    ProgramLoadResult load(const std::vector<std::uint8_t>& bytes);

    // Start (also from stopped/faulted/exited) recreates the kernel state and
    // clears the last result. An ELF keeps its current guest memory until it is
    // reloaded; a 3DSX gets its initial data back.
    bool start() noexcept;
    bool pause() noexcept;
    bool resume() noexcept;
    // Stop does the same without running.
    bool stop() noexcept;
    // Publishes a PAD/touch snapshot to the guest HID page, refreshes mapped
    // HID memory blocks, and signals the PAD events. Clients should use a
    // nonzero tick for the first sample because libctru ignores equal initial
    // section timestamps.
    bool update_hid(const HidInput& input, std::uint64_t tick) noexcept;

    // Returns no result unless the session was running. Budget exhaustion and
    // waiting for HID input leave it running. A guest exit moves it to exited,
    // and other terminal statuses move it to faulted.
    std::optional<RunResult> run_for(std::size_t max_instructions) noexcept;

    SessionState state() const noexcept;
    const std::optional<RunResult>& last_result() const noexcept;
    // Registers of the current guest thread or, without one, of the last that ran.
    std::uint32_t program_counter() const noexcept;
    bool get_register(std::size_t index, std::uint32_t& value) const noexcept;
    // Guest debug messages since the last load, start, or stop.
    const std::string& debug_output() const noexcept;
    const AddressSpace* memory() const noexcept;

private:
    bool reset_program() noexcept;

    ProgramImage program_;
    std::unique_ptr<Kernel> kernel_;  // Set once a program is loaded.
    SessionState state_ = SessionState::empty;
    std::optional<RunResult> last_result_;
    HidSharedMemory hid_;
};

}  // namespace aurora
