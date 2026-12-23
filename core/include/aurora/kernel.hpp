#pragma once

#include <aurora/address_space.hpp>
#include <aurora/core.hpp>
#include <aurora/kernel_objects.hpp>
#include <aurora/scheduler.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aurora {

// Single-core HLE kernel for one guest process. It owns threads, handles, the
// virtual clock, and the execution loop. Lower priority values run first,
// there is no time slicing, and a waking thread preempts a less urgent one.
//
// One executed instruction advances the clock by one tick. That is a declared
// approximation, not ARM11 timing. Guest memory is passed to each call, so the
// kernel never keeps a reference that a program reload could invalidate.
class Kernel final {
public:
    static constexpr std::uint64_t ticks_per_second = 268111856;
    static constexpr std::uint32_t main_thread_priority = 0x30;
    static constexpr std::size_t max_threads = 32;
    static constexpr std::size_t max_handles = 256;
    static constexpr std::size_t max_debug_bytes = 4096;

    Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;
    Kernel(Kernel&&) = delete;
    Kernel& operator=(Kernel&&) = delete;

    // Discards every thread, handle, and message, rewinds the clock, and
    // creates the main thread. Returns false if host memory is exhausted.
    bool reset(std::uint32_t entry_point, std::uint32_t stack_top) noexcept;

    // Runs until the instruction budget ends or the process stops. Splitting a
    // budget across calls must not change guest-visible results. When every
    // thread waits, the clock jumps to the next deadline without using budget.
    // After any status other than step_limit_reached, call reset before run.
    RunResult run(AddressSpace& memory, std::size_t max_instructions) noexcept;

    // State of the current thread or, without one, of the last that executed.
    CpuState visible_state() const noexcept;
    std::uint64_t current_tick() const noexcept;

    // OutputDebugString messages, one per line, truncated at max_debug_bytes.
    const std::string& debug_output() const noexcept;

private:
    // Indexed by the scheduler slot of `id`. The context of the current thread
    // lives in cpu_ until another thread is switched in.
    struct Thread {
        CpuState context{};
        ThreadId id = 0;
        KernelObjectId object = 0;  // Zero marks a free entry.
        KernelObjectId waiting_on = 0;
        std::uint64_t wait_sequence = 0;
    };

    // An empty value means that execution continues.
    using Stop = std::optional<RunStatus>;

    Stop supervisor_call(const AddressSpace& memory, std::uint32_t number) noexcept;
    Stop create_thread() noexcept;
    Stop exit_thread() noexcept;
    Stop sleep_thread() noexcept;
    Stop create_event() noexcept;
    Stop handle_call(std::uint32_t number) noexcept;
    Stop wait_synchronization() noexcept;
    Stop output_debug_string(const AddressSpace& memory) noexcept;
    Stop schedule() noexcept;

    bool signal(KernelObjectId object) noexcept;
    bool wake(std::size_t index) noexcept;
    void end_wait(std::size_t index, std::uint32_t result) noexcept;
    bool advance_toward(std::uint64_t limit) noexcept;
    bool deadline_after(std::uint64_t nanoseconds,
                        std::uint64_t& deadline) const noexcept;
    std::uint32_t argument(std::size_t index) const noexcept;
    void set_result(std::uint32_t value) noexcept;

    Cpu cpu_;
    Scheduler scheduler_;
    KernelObjectTable objects_;
    std::array<Thread, max_threads> threads_{};
    std::vector<ThreadId> expired_;
    std::string debug_output_;
    std::size_t current_ = 0;
    std::size_t live_threads_ = 0;
    std::uint64_t next_wait_sequence_ = 0;
    bool active_ = false;
    // Repeated by run once the process has stopped.
    RunResult stopped_{RunStatus::kernel_failure, 0, 0, 0};
};

}  // namespace aurora
