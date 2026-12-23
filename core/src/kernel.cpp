#include <aurora/kernel.hpp>

#include <limits>

namespace aurora {
namespace {

constexpr std::uint32_t kResultSuccess = 0;
constexpr std::uint32_t kResultTimeout = 0x09401BFEU;
constexpr std::uint32_t kResultInvalidHandle = 0xD8E007F7U;
constexpr std::uint32_t kResultOutOfRange = 0xE0E01BFDU;
constexpr std::uint32_t kResultInvalidProcessor = 0xD9001BEAU;

constexpr std::uint32_t kCurrentThreadHandle = 0xFFFF8000U;
constexpr std::uint32_t kCurrentProcessHandle = 0xFFFF8001U;

constexpr std::uint32_t kLowestPriority = 0x3FU;

std::uint64_t join_words(std::uint32_t low, std::uint32_t high) noexcept {
    return (static_cast<std::uint64_t>(high) << 32U) | low;
}

bool is_negative(std::uint64_t value) noexcept {
    return (value >> 63U) != 0;
}

bool is_pseudo_handle(std::uint32_t handle) noexcept {
    return handle == kCurrentThreadHandle || handle == kCurrentProcessHandle;
}

}  // namespace

// Besides one object per handle, every thread can keep one object alive by
// running and another by waiting on it.
Kernel::Kernel() : objects_(max_handles, max_handles + 2U * max_threads) {
    // A failed scheduler reservation is retried and reported by reset().
    scheduler_.reserve(max_threads);
    expired_.reserve(max_threads);
    debug_output_.reserve(max_debug_bytes);
}

bool Kernel::reset(std::uint32_t entry_point, std::uint32_t stack_top) noexcept {
    active_ = false;
    stopped_ = {RunStatus::kernel_failure, 0, 0, 0};
    scheduler_.clear();
    objects_.clear();
    threads_.fill(Thread{});
    debug_output_.clear();
    current_ = 0;
    live_threads_ = 0;
    next_wait_sequence_ = 0;
    cpu_.reset();

    Thread& main_thread = threads_[0];
    if (!scheduler_.reserve(max_threads) || !objects_.create_thread(main_thread.object) ||
        scheduler_.create_thread(main_thread_priority, main_thread.id) !=
            SchedulerStatus::success) {
        return false;
    }
    main_thread.context.registers[13] = stack_top;
    main_thread.context.program_counter = entry_point;
    cpu_.load_state(main_thread.context);
    live_threads_ = 1;
    active_ = true;
    return true;
}

RunResult Kernel::run(AddressSpace& memory, std::size_t max_instructions) noexcept {
    if (!active_) {
        return stopped_;
    }

    const auto stop = [this](RunStatus status, std::size_t steps,
                             const StepResult& last) noexcept {
        active_ = false;
        stopped_ = {status, 0, last.address, last.instruction};
        return RunResult{status, steps, last.address, last.instruction};
    };

    std::size_t steps = 0;
    while (steps < max_instructions) {
        const StepResult step = cpu_.step(memory);
        if (step.status == StepStatus::unsupported_instruction) {
            return stop(RunStatus::unsupported_instruction, steps, step);
        }
        if (step.status == StepStatus::memory_fault) {
            return stop(RunStatus::memory_fault, steps, step);
        }
        ++steps;

        // The instruction takes effect before its tick elapses, so a signal
        // beats a timeout that is due on the same tick.
        Stop status;
        if (step.status == StepStatus::supervisor_call) {
            status = supervisor_call(memory, step.instruction & 0x00FFFFFFU);
        }
        if (!advance_toward(current_tick() + 1U) && !status) {
            status = RunStatus::kernel_failure;
        }
        if (!status) {
            status = schedule();
        }
        if (status) {
            return stop(*status, steps, step);
        }
    }
    return {RunStatus::step_limit_reached, steps, cpu_.program_counter(), 0};
}

CpuState Kernel::visible_state() const noexcept {
    return cpu_.save_state();
}

std::uint64_t Kernel::current_tick() const noexcept {
    return scheduler_.current_tick();
}

const std::string& Kernel::debug_output() const noexcept {
    return debug_output_;
}

// Switches in the most urgent runnable thread, first skipping idle time.
Kernel::Stop Kernel::schedule() noexcept {
    std::optional<ThreadId> next = scheduler_.choose_next();
    while (!next) {
        const std::optional<std::uint64_t> deadline = scheduler_.next_deadline();
        if (!deadline) {
            return RunStatus::deadlock;
        }
        if (!advance_toward(*deadline)) {
            return RunStatus::kernel_failure;
        }
        next = scheduler_.choose_next();
    }

    const std::size_t index = static_cast<std::uint32_t>(*next) - 1U;
    if (index != current_) {
        if (threads_[current_].object != 0) {
            threads_[current_].context = cpu_.save_state();
        }
        cpu_.load_state(threads_[index].context);
        current_ = index;
    }
    return std::nullopt;
}

bool Kernel::advance_toward(std::uint64_t limit) noexcept {
    if (scheduler_.advance_toward(limit, expired_) != SchedulerStatus::success) {
        return false;
    }
    for (const ThreadId id : expired_) {
        const std::size_t index = static_cast<std::uint32_t>(id) - 1U;
        if (threads_[index].waiting_on != 0) {
            end_wait(index, kResultTimeout);
        }
    }
    return true;
}

void Kernel::end_wait(std::size_t index, std::uint32_t result) noexcept {
    Thread& thread = threads_[index];
    if (index == current_) {
        cpu_.set_register(0, result);
    } else {
        thread.context.registers[0] = result;
    }
    objects_.release(thread.waiting_on);
    thread.waiting_on = 0;
}

bool Kernel::wake(std::size_t index) noexcept {
    end_wait(index, kResultSuccess);
    return scheduler_.cancel_wait(threads_[index].id) == SchedulerStatus::success;
}

bool Kernel::signal(KernelObjectId object) noexcept {
    const bool oneshot = objects_.is_oneshot(object);
    objects_.set_signaled(object, true);
    for (;;) {
        // A oneshot signal goes to the most urgent waiter; a sticky one wakes
        // everybody in the order they started waiting.
        std::optional<std::size_t> selected;
        std::uint32_t selected_priority = 0;
        for (std::size_t index = 0; index < threads_.size(); ++index) {
            const Thread& thread = threads_[index];
            if (thread.waiting_on != object) {
                continue;
            }
            std::uint32_t priority = 0;
            if (oneshot && scheduler_.priority_of(thread.id, priority) !=
                               SchedulerStatus::success) {
                return false;
            }
            if (!selected || priority < selected_priority ||
                (priority == selected_priority &&
                 thread.wait_sequence < threads_[*selected].wait_sequence)) {
                selected = index;
                selected_priority = priority;
            }
        }
        if (!selected) {
            return true;
        }
        if (oneshot) {
            objects_.set_signaled(object, false);
            return wake(*selected);
        }
        if (!wake(*selected)) {
            return false;
        }
    }
}

std::uint32_t Kernel::argument(std::size_t index) const noexcept {
    std::uint32_t value = 0;
    cpu_.get_register(index, value);
    return value;
}

void Kernel::set_result(std::uint32_t value) noexcept {
    cpu_.set_register(0, value);
}

// The deadline counts from the end of the calling instruction's own tick.
// 268111856 Hz ticks are rounded up; splitting off whole seconds keeps every
// intermediate value within 64 bits.
bool Kernel::deadline_after(std::uint64_t nanoseconds,
                            std::uint64_t& deadline) const noexcept {
    constexpr std::uint64_t per_second = 1000000000U;
    const std::uint64_t ticks =
        nanoseconds / per_second * ticks_per_second +
        (nanoseconds % per_second * ticks_per_second + per_second - 1U) / per_second;
    const std::uint64_t start = current_tick() + 1U;
    if (start == 0 || ticks > std::numeric_limits<std::uint64_t>::max() - start) {
        return false;
    }
    deadline = start + ticks;
    return true;
}

Kernel::Stop Kernel::supervisor_call(const AddressSpace& memory,
                                     std::uint32_t number) noexcept {
    switch (number) {
    case 0x03U: return RunStatus::process_exited;
    case 0x08U: return create_thread();
    case 0x09U: return exit_thread();
    case 0x0AU: return sleep_thread();
    case 0x17U: return create_event();
    case 0x18U:
    case 0x19U:
    case 0x23U: return handle_call(number);
    case 0x24U: return wait_synchronization();
    case 0x28U: {
        const std::uint64_t tick = current_tick();
        cpu_.set_register(0, static_cast<std::uint32_t>(tick));
        cpu_.set_register(1, static_cast<std::uint32_t>(tick >> 32U));
        return std::nullopt;
    }
    case 0x3CU: return RunStatus::guest_break;
    case 0x3DU: return output_debug_string(memory);
    default: return RunStatus::unsupported_supervisor_call;
    }
}

Kernel::Stop Kernel::create_thread() noexcept {
    const std::uint32_t priority = argument(0);
    const std::uint32_t entry = argument(1);
    const std::uint32_t processor = argument(4);
    if (priority > kLowestPriority) {
        set_result(kResultOutOfRange);
        return std::nullopt;
    }
    // -2 (default core), -1 (any core), and 0 (application core).
    if (processor != 0xFFFFFFFEU && processor != 0xFFFFFFFFU && processor != 0) {
        set_result(kResultInvalidProcessor);
        return std::nullopt;
    }
    if ((entry & 1U) != 0) {
        return RunStatus::unsupported_supervisor_call;
    }

    // The hardware result codes for exhausted threads or handles are not
    // confirmed, so both limits stop the process.
    KernelObjectId object = 0;
    KernelHandle handle;
    ThreadId id = 0;
    if (live_threads_ >= max_threads || !objects_.create_thread(object) ||
        !objects_.open_handle(object, handle) ||
        scheduler_.create_thread(priority, id) != SchedulerStatus::success) {
        return RunStatus::kernel_failure;
    }

    Thread& thread = threads_[static_cast<std::uint32_t>(id) - 1U];
    thread = Thread{};
    thread.id = id;
    thread.object = object;
    thread.context.registers[0] = argument(2);
    thread.context.registers[13] = argument(3) & ~7U;
    thread.context.program_counter = entry;
    ++live_threads_;

    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
    return std::nullopt;
}

Kernel::Stop Kernel::exit_thread() noexcept {
    Thread& thread = threads_[current_];
    if (!signal(thread.object) ||
        scheduler_.exit_thread(thread.id) != SchedulerStatus::success) {
        return RunStatus::kernel_failure;
    }
    objects_.release(thread.object);
    thread = Thread{};
    if (--live_threads_ == 0) {
        return RunStatus::process_exited;
    }
    return std::nullopt;
}

Kernel::Stop Kernel::sleep_thread() noexcept {
    const std::uint64_t nanoseconds = join_words(argument(0), argument(1));
    if (is_negative(nanoseconds)) {
        return RunStatus::unsupported_supervisor_call;
    }

    const ThreadId id = threads_[current_].id;
    std::uint64_t deadline = 0;
    SchedulerStatus status = SchedulerStatus::clock_overflow;
    if (nanoseconds == 0) {
        status = scheduler_.yield(id);
    } else if (deadline_after(nanoseconds, deadline)) {
        status = scheduler_.sleep_until(id, deadline);
    }
    if (status != SchedulerStatus::success) {
        return RunStatus::kernel_failure;
    }
    return std::nullopt;
}

Kernel::Stop Kernel::create_event() noexcept {
    const std::uint32_t reset_type = argument(1);
    if (reset_type > 1U) {
        return RunStatus::unsupported_supervisor_call;
    }
    KernelHandle handle;
    if (!objects_.create_event(reset_type == 1U, false, handle)) {
        return RunStatus::kernel_failure;
    }
    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
    return std::nullopt;
}

// SignalEvent, ClearEvent, and CloseHandle.
Kernel::Stop Kernel::handle_call(std::uint32_t number) noexcept {
    const KernelHandle handle{argument(0)};
    if (is_pseudo_handle(handle.value)) {
        return RunStatus::unsupported_supervisor_call;
    }

    KernelObjectResult result;
    if (number == 0x23U) {
        result = objects_.close(handle);
    } else if (number == 0x19U) {
        result = objects_.reset_event(handle);
    } else {
        KernelObjectType type = KernelObjectType::event;
        KernelObjectId object = 0;
        result = objects_.type_of(handle, type);
        if (result && type != KernelObjectType::event) {
            result.status = KernelObjectStatus::wrong_type;
        }
        if (result && (!objects_.lookup(handle, object) || !signal(object))) {
            return RunStatus::kernel_failure;
        }
    }
    set_result(result ? kResultSuccess : kResultInvalidHandle);
    return std::nullopt;
}

Kernel::Stop Kernel::wait_synchronization() noexcept {
    const KernelHandle handle{argument(0)};
    const std::uint64_t timeout = join_words(argument(2), argument(3));
    const bool infinite = timeout == std::numeric_limits<std::uint64_t>::max();
    if (is_pseudo_handle(handle.value) || (is_negative(timeout) && !infinite)) {
        return RunStatus::unsupported_supervisor_call;
    }

    KernelObjectId object = 0;
    if (!objects_.lookup(handle, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (objects_.try_acquire(object)) {
        set_result(kResultSuccess);
        return std::nullopt;
    }
    if (timeout == 0) {
        set_result(kResultTimeout);
        return std::nullopt;
    }

    Thread& thread = threads_[current_];
    std::uint64_t deadline = 0;
    SchedulerStatus status = SchedulerStatus::clock_overflow;
    if (infinite) {
        status = scheduler_.block(thread.id);
    } else if (deadline_after(timeout, deadline)) {
        status = scheduler_.sleep_until(thread.id, deadline);
    }
    if (status != SchedulerStatus::success) {
        return RunStatus::kernel_failure;
    }
    // The wait holds its own reference, so closing the handle is harmless.
    objects_.retain(object);
    thread.waiting_on = object;
    thread.wait_sequence = next_wait_sequence_++;
    return std::nullopt;
}

// An unreadable range stops the process with memory_fault before anything is
// appended, because the hardware result code for it is not confirmed.
Kernel::Stop Kernel::output_debug_string(const AddressSpace& memory) noexcept {
    const std::uint32_t address = argument(0);
    const std::uint32_t length = argument(1);
    if (length > AddressSpace::max_mapped_bytes ||
        static_cast<std::uint64_t>(address) + length > 0x100000000ULL) {
        return RunStatus::memory_fault;
    }
    std::uint8_t byte = 0;
    for (std::uint32_t offset = 0; offset < length; ++offset) {
        if (!memory.read8(address + offset, byte)) {
            return RunStatus::memory_fault;
        }
    }
    for (std::uint32_t offset = 0;
         offset < length && debug_output_.size() < max_debug_bytes; ++offset) {
        memory.read8(address + offset, byte);
        debug_output_.push_back(static_cast<char>(byte));
    }
    if (debug_output_.size() < max_debug_bytes) {
        debug_output_.push_back('\n');
    }
    set_result(kResultSuccess);
    return std::nullopt;
}

}  // namespace aurora
