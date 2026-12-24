#include <aurora/kernel.hpp>

#include <algorithm>
#include <limits>

namespace aurora {
namespace {

constexpr std::uint32_t kResultSuccess = 0;
constexpr std::uint32_t kResultTimeout = 0x09401BFEU;
constexpr std::uint32_t kResultInvalidHandle = 0xD8E007F7U;
constexpr std::uint32_t kResultOutOfRange = 0xE0E01BFDU;
constexpr std::uint32_t kResultInvalidProcessor = 0xD9001BEAU;
constexpr std::uint32_t kResultInvalidEnum = 0xD8E007EDU;
constexpr std::uint32_t kResultMisalignedAddress = 0xD8E007F1U;
constexpr std::uint32_t kResultInvalidAddress = 0xE0E01BF5U;
constexpr std::uint32_t kResultOutOfMemory = 0xC860180AU;
constexpr std::uint32_t kResultInvalidPermissions = 0xD9001814U;

constexpr std::uint32_t kCurrentThreadHandle = 0xFFFF8000U;
constexpr std::uint32_t kCurrentProcessHandle = 0xFFFF8001U;

constexpr std::uint32_t kLowestPriority = 0x3FU;

constexpr std::uint32_t kHeapBegin = 0x08000000U;
constexpr std::uint32_t kHeapEnd = 0x0E000000U;
constexpr std::uint32_t kLinearHeapBegin = 0x30000000U;
constexpr std::uint32_t kLinearHeapEnd = 0x38000000U;

constexpr std::uint64_t kInfinite = std::numeric_limits<std::uint64_t>::max();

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
    heaps_.reserve(max_heaps);
    debug_output_.reserve(max_debug_bytes);
}

bool Kernel::reset(AddressSpace& memory, std::uint32_t entry_point,
                   std::uint32_t stack_top) noexcept {
    active_ = false;
    stopped_ = {RunStatus::kernel_failure, 0, 0, 0};
    scheduler_.clear();
    objects_.clear();
    threads_.fill(Thread{});
    debug_output_.clear();
    for (const Heap& heap : heaps_) {
        memory.unmap(heap.base, heap.size);
    }
    heaps_.clear();
    service_sessions_.fill(ServiceSession{});
    current_ = 0;
    live_threads_ = 0;
    next_wait_sequence_ = 0;
    cpu_.reset();

    Thread& main_thread = threads_[0];
    if (!scheduler_.reserve(max_threads) || !objects_.create_thread(main_thread.object) ||
        scheduler_.create_thread(main_thread_priority, main_thread.id) !=
            SchedulerStatus::success ||
        !prepare_tls(memory, 0)) {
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

// Gives the thread in slot `index` a zeroed TLS block.
bool Kernel::prepare_tls(AddressSpace& memory, std::size_t index) noexcept {
    const std::uint32_t base =
        tls_base + static_cast<std::uint32_t>(index) * tls_block_bytes;
    for (std::uint32_t offset = 0; offset < tls_block_bytes; offset += 4U) {
        if (!memory.write32(base + offset, 0)) {
            return false;
        }
    }
    threads_[index].context.thread_pointer = base;
    return true;
}

// Selects the thread that has waited longest or, by priority, the most urgent
// one. Returns false if the scheduler does not know a waiting thread.
bool Kernel::find_waiter(KernelObjectId object, std::uint32_t address, bool by_priority,
                         std::optional<std::size_t>& out) noexcept {
    out.reset();
    std::uint32_t selected_priority = 0;
    for (std::size_t index = 0; index < threads_.size(); ++index) {
        const Thread& thread = threads_[index];
        if (thread.waiting_on != object || thread.wait_address != address) {
            continue;
        }
        std::uint32_t priority = 0;
        if (by_priority &&
            scheduler_.priority_of(thread.id, priority) != SchedulerStatus::success) {
            return false;
        }
        if (!out || priority < selected_priority ||
            (priority == selected_priority &&
             thread.wait_sequence < threads_[*out].wait_sequence)) {
            out = index;
            selected_priority = priority;
        }
    }
    return true;
}

bool Kernel::signal(KernelObjectId object) noexcept {
    const bool oneshot = objects_.is_oneshot(object);
    objects_.set_signaled(object, true);
    for (;;) {
        // A oneshot signal goes to the most urgent waiter; a sticky one wakes
        // everybody in the order they started waiting.
        std::optional<std::size_t> selected;
        if (!find_waiter(object, 0, oneshot, selected)) {
            return false;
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

bool Kernel::lookup(KernelHandle handle, KernelObjectType type,
                    KernelObjectId& out) const noexcept {
    KernelObjectType actual = type;
    return objects_.type_of(handle, actual) && actual == type &&
           objects_.lookup(handle, out);
}

Kernel::Stop Kernel::supervisor_call(AddressSpace& memory,
                                     std::uint32_t number) noexcept {
    switch (number) {
    case 0x01U: return control_memory(memory);
    case 0x03U: return RunStatus::process_exited;
    case 0x08U: return create_thread(memory);
    case 0x09U: return exit_thread();
    case 0x0AU: return sleep_thread();
    case 0x0BU: return get_thread_priority();
    case 0x17U: return create_event();
    case 0x18U:
    case 0x19U:
    case 0x23U: return handle_call(number);
    case 0x21U: return create_address_arbiter();
    case 0x22U: return arbitrate_address(memory);
    case 0x24U: return wait_synchronization();
    case 0x2DU: return connect_to_port(memory);
    case 0x28U: {
        const std::uint64_t tick = current_tick();
        cpu_.set_register(0, static_cast<std::uint32_t>(tick));
        cpu_.set_register(1, static_cast<std::uint32_t>(tick >> 32U));
        return std::nullopt;
    }
    case 0x32U: return send_sync_request(memory);
    case 0x38U: return get_resource_limit();
    case 0x39U: return get_resource_limit_values(memory, false);
    case 0x3AU: return get_resource_limit_values(memory, true);
    case 0x3CU: return RunStatus::guest_break;
    case 0x3DU: return output_debug_string(memory);
    default: return RunStatus::unsupported_supervisor_call;
    }
}

Kernel::Stop Kernel::connect_to_port(AddressSpace& memory) noexcept {
    const std::uint32_t output_address = argument(0);
    const std::uint32_t name_address = argument(1);
    char name[9]{};
    std::size_t length = 0;
    bool terminated = false;
    for (; length < sizeof(name); ++length) {
        const std::uint64_t address =
            static_cast<std::uint64_t>(name_address) + length;
        if (address >= (std::uint64_t{1} << 32U)) {
            return RunStatus::memory_fault;
        }
        std::uint8_t byte = 0;
        if (!memory.read8(static_cast<std::uint32_t>(address), byte)) {
            return RunStatus::memory_fault;
        }
        if (byte == 0) {
            terminated = true;
            break;
        }
        if (length < 8U) {
            name[length] = static_cast<char>(byte);
        }
    }
    if (!terminated || length != 4U || name[0] != 's' || name[1] != 'r' ||
        name[2] != 'v' || name[3] != ':') {
        return RunStatus::unsupported_supervisor_call;
    }

    KernelHandle handle{};
    if (!objects_.create_stateless(KernelObjectType::ipc_session, handle)) {
        return RunStatus::kernel_failure;
    }
    KernelObjectId object = 0;
    if (!objects_.lookup(handle, object) || object == 0 ||
        object > service_sessions_.size()) {
        objects_.close(handle);
        return RunStatus::kernel_failure;
    }
    service_sessions_[object - 1U] = {object, ServiceKind::srv};
    if (!memory.write32(output_address, handle.value)) {
        service_sessions_[object - 1U] = ServiceSession{};
        objects_.close(handle);
        return RunStatus::memory_fault;
    }
    set_result(kResultSuccess);
    return std::nullopt;
}

Kernel::Stop Kernel::send_sync_request(AddressSpace& memory) noexcept {
    const KernelHandle handle{argument(0)};
    if (is_pseudo_handle(handle.value)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    KernelObjectId object = 0;
    KernelObjectType type = KernelObjectType::event;
    if (!objects_.lookup(handle, object) || !objects_.type_of(handle, type) ||
        type != KernelObjectType::ipc_session || object == 0 ||
        object > service_sessions_.size() ||
        service_sessions_[object - 1U].object != object) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }

    const std::uint64_t command_address =
        static_cast<std::uint64_t>(cpu_.save_state().thread_pointer) + 0x80U;
    if (command_address + kMaxIpcWords * sizeof(std::uint32_t) >
        (std::uint64_t{1} << 32U)) {
        return RunStatus::memory_fault;
    }
    std::array<std::uint32_t, kMaxIpcWords> words{};
    for (std::size_t index = 0; index < words.size(); ++index) {
        const std::uint64_t address =
            command_address + index * sizeof(std::uint32_t);
        if (!memory.read32(static_cast<std::uint32_t>(address), words[index])) {
            return RunStatus::memory_fault;
        }
    }
    IpcMessageView message{};
    if (parse_ipc_message(words.data(), words.size(), message) !=
        IpcParseStatus::success) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (service_sessions_[object - 1U].service != ServiceKind::srv) {
        // APT command semantics are deliberately not guessed yet.
        return RunStatus::unsupported_supervisor_call;
    }
    return dispatch_srq(memory, message,
                        static_cast<std::uint32_t>(command_address));
}

Kernel::Stop Kernel::dispatch_srq(AddressSpace& memory,
                                  const IpcMessageView& message,
                                  std::uint32_t command_address) noexcept {
    if (message.command_id == 1U &&
        message.normal_parameter_count == 0U &&
        message.translated_word_count == 2U &&
        message.translated_parameters[0] == 0x20U) {
        // srv:RegisterClient asks the kernel to substitute the current PID.
        // PIDs are not modeled, so the placeholder is accepted and ignored.
        if (!memory.write32(command_address,
                            make_ipc_header(message.command_id, 1U, 0U)) ||
            !memory.write32(command_address + 4U, kResultSuccess)) {
            return RunStatus::memory_fault;
        }
        set_result(kResultSuccess);
        return std::nullopt;
    }
    if (message.command_id != 5U ||
        message.normal_parameter_count != 4U ||
        message.translated_word_count != 0U) {
        return RunStatus::unsupported_supervisor_call;
    }

    const std::uint32_t name_length = message.normal_parameters[2];
    const std::uint32_t flags = message.normal_parameters[3];
    if (name_length > 8U || flags > 1U) {
        return RunStatus::unsupported_supervisor_call;
    }
    char name[8]{};
    const std::uint32_t name_words[2] = {
        message.normal_parameters[0], message.normal_parameters[1]};
    for (std::size_t index = 0; index < 8U; ++index) {
        name[index] = static_cast<char>(
            (name_words[index / 4U] >> ((index % 4U) * 8U)) & 0xFFU);
    }
    const bool apt_user = name_length == 5U && name[0] == 'A' &&
        name[1] == 'P' && name[2] == 'T' && name[3] == ':' && name[4] == 'U';
    const bool apt_application = name_length == 5U && name[0] == 'A' &&
        name[1] == 'P' && name[2] == 'T' && name[3] == ':' && name[4] == 'A';
    if (!apt_user && !apt_application) {
        return RunStatus::unsupported_supervisor_call;
    }

    KernelHandle service_handle{};
    if (!objects_.create_stateless(KernelObjectType::ipc_session, service_handle)) {
        return RunStatus::kernel_failure;
    }
    KernelObjectId object = 0;
    if (!objects_.lookup(service_handle, object) || object == 0 ||
        object > service_sessions_.size()) {
        objects_.close(service_handle);
        return RunStatus::kernel_failure;
    }
    service_sessions_[object - 1U] = {object, ServiceKind::apt};

    const std::uint32_t reply[] = {
        make_ipc_header(5U, 1U, 2U), kResultSuccess, 0x10U, service_handle.value};
    for (std::size_t index = 0; index < 4U; ++index) {
        if (!memory.write32(command_address +
                                static_cast<std::uint32_t>(index * 4U),
                            reply[index])) {
            service_sessions_[object - 1U] = ServiceSession{};
            objects_.close(service_handle);
            return RunStatus::memory_fault;
        }
    }
    set_result(kResultSuccess);
    return std::nullopt;
}

// Only whole-region FREE, ALLOC, and linear ALLOC. Requests whose hardware
// result is not confirmed stop the process instead of guessing a code.
Kernel::Stop Kernel::control_memory(AddressSpace& memory) noexcept {
    const std::uint32_t operation = argument(0);
    const std::uint32_t address = argument(1);
    const std::uint32_t size = argument(3);
    const std::uint32_t permissions = argument(4);
    constexpr std::uint32_t release = 1U;
    constexpr std::uint32_t allocate = 3U;
    constexpr std::uint32_t allocate_linear = 0x10003U;
    constexpr auto page = static_cast<std::uint32_t>(AddressSpace::page_size);

    if (size == 0 || size % page != 0 || address % page != 0) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (operation == release) {
        const auto heap = std::find_if(
            heaps_.begin(), heaps_.end(), [address, size](const Heap& candidate) {
                return candidate.base == address && candidate.size == size;
            });
        if (heap == heaps_.end()) {
            return RunStatus::unsupported_supervisor_call;
        }
        if (!memory.unmap(address, size)) {
            return RunStatus::kernel_failure;
        }
        heaps_.erase(heap);
        set_result(kResultSuccess);
        return std::nullopt;
    }
    if (operation != allocate && (operation != allocate_linear || address != 0)) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (permissions > 3U) {
        set_result(kResultInvalidPermissions);
        return std::nullopt;
    }
    if (heaps_.size() == max_heaps) {
        return RunStatus::kernel_failure;
    }

    std::uint32_t base = address;
    std::uint32_t used_base = 0;
    std::uint64_t used_size = 0;
    if (operation == allocate) {
        if (base < kHeapBegin || base > kHeapEnd || size > kHeapEnd - base ||
            memory.find_overlapping_region(base, size, used_base, used_size)) {
            set_result(kResultInvalidAddress);
            return std::nullopt;
        }
    } else {
        base = kLinearHeapBegin;
        while (base < kLinearHeapEnd && size <= kLinearHeapEnd - base &&
               memory.find_overlapping_region(base, size, used_base, used_size)) {
            base = static_cast<std::uint32_t>(used_base + used_size);
        }
        if (base >= kLinearHeapEnd || size > kLinearHeapEnd - base) {
            set_result(kResultOutOfMemory);
            return std::nullopt;
        }
    }
    // Guest permission bits match Permission: 1 reads and 2 writes.
    if (!memory.map(base, size, static_cast<Permission>(permissions))) {
        set_result(kResultOutOfMemory);
        return std::nullopt;
    }
    heaps_.push_back({base, size});
    set_result(kResultSuccess);
    cpu_.set_register(1, base);
    return std::nullopt;
}

Kernel::Stop Kernel::create_thread(AddressSpace& memory) noexcept {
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
    if (!prepare_tls(memory, static_cast<std::uint32_t>(id) - 1U)) {
        return RunStatus::kernel_failure;
    }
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

Kernel::Stop Kernel::get_thread_priority() noexcept {
    const KernelHandle handle{argument(1)};
    KernelObjectId object = threads_[current_].object;
    if (handle.value != kCurrentThreadHandle &&
        !lookup(handle, KernelObjectType::thread, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    for (const Thread& thread : threads_) {
        if (thread.object != object) {
            continue;
        }
        std::uint32_t priority = 0;
        if (scheduler_.priority_of(thread.id, priority) != SchedulerStatus::success) {
            return RunStatus::kernel_failure;
        }
        set_result(kResultSuccess);
        cpu_.set_register(1, priority);
        return std::nullopt;
    }
    // The priority of an exited thread is not kept.
    return RunStatus::unsupported_supervisor_call;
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

Kernel::Stop Kernel::create_address_arbiter() noexcept {
    KernelHandle handle;
    if (!objects_.create_stateless(KernelObjectType::address_arbiter, handle)) {
        return RunStatus::kernel_failure;
    }
    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
    return std::nullopt;
}

Kernel::Stop Kernel::arbitrate_address(const AddressSpace& memory) noexcept {
    const std::uint32_t address = argument(1);
    const std::uint32_t type = argument(2);
    const std::uint32_t value = argument(3);
    constexpr std::uint32_t signal_waiters = 0;
    constexpr std::uint32_t wait_if_less = 1;
    constexpr std::uint32_t wait_if_less_timeout = 3;

    KernelObjectId arbiter = 0;
    if (!lookup(KernelHandle{argument(0)}, KernelObjectType::address_arbiter, arbiter)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (address % 4U != 0) {
        set_result(kResultMisalignedAddress);
        return std::nullopt;
    }
    if (type > 4U) {
        set_result(kResultInvalidEnum);
        return std::nullopt;
    }

    if (type == signal_waiters) {
        const bool everyone = (value >> 31U) != 0;
        for (std::uint32_t woken = 0; everyone || woken < value; ++woken) {
            std::optional<std::size_t> selected;
            if (!find_waiter(arbiter, address, true, selected)) {
                return RunStatus::kernel_failure;
            }
            if (!selected) {
                break;
            }
            if (!wake(*selected)) {
                return RunStatus::kernel_failure;
            }
        }
        set_result(kResultSuccess);
        return std::nullopt;
    }
    // Sources disagree on whether types 2 and 4 decrement before comparing.
    if (type != wait_if_less && type != wait_if_less_timeout) {
        return RunStatus::unsupported_supervisor_call;
    }

    std::uint32_t word = 0;
    if (!memory.read32(address, word)) {
        set_result(kResultInvalidAddress);
        return std::nullopt;
    }
    // Flipping the sign bits turns the signed comparison into an unsigned one.
    if ((word ^ 0x80000000U) >= (value ^ 0x80000000U)) {
        set_result(kResultSuccess);
        return std::nullopt;
    }
    // Without a timeout, r4 and r5 hold unrelated values.
    return block_current(arbiter,
                         type == wait_if_less_timeout
                             ? join_words(argument(4), argument(5))
                             : kInfinite,
                         address);
}

Kernel::Stop Kernel::get_resource_limit() noexcept {
    if (argument(1) != kCurrentProcessHandle) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    KernelHandle handle;
    if (!objects_.create_stateless(KernelObjectType::resource_limit, handle)) {
        return RunStatus::kernel_failure;
    }
    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
    return std::nullopt;
}

// Only committed memory is modeled, against the backing-store limit. Bad
// pointers stop the process, as in output_debug_string.
Kernel::Stop Kernel::get_resource_limit_values(AddressSpace& memory,
                                               bool current) noexcept {
    constexpr std::uint32_t commit = 1;
    constexpr std::uint32_t resource_types = 10;
    const std::uint32_t values = argument(0);
    const std::uint32_t names = argument(2);
    const std::uint32_t count = argument(3);
    KernelObjectId limit = 0;
    if (!lookup(KernelHandle{argument(1)}, KernelObjectType::resource_limit, limit)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (count == 0 || count > resource_types) {
        return RunStatus::unsupported_supervisor_call;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint32_t name = 0;
        if (!memory.read32(names + 4U * index, name)) {
            return RunStatus::memory_fault;
        }
        if (name != commit) {
            return RunStatus::unsupported_supervisor_call;
        }
    }
    if (!memory.can_write(values, 8U * count)) {
        return RunStatus::memory_fault;
    }
    const auto value = static_cast<std::uint32_t>(
        current ? memory.mapped_bytes() : AddressSpace::max_mapped_bytes);
    for (std::uint32_t index = 0; index < count; ++index) {
        memory.write32(values + 8U * index, value);
        memory.write32(values + 8U * index + 4U, 0);
    }
    set_result(kResultSuccess);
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
        KernelObjectId closed_session = 0;
        KernelObjectType closed_type = KernelObjectType::event;
        if (objects_.lookup(handle, closed_session) &&
            objects_.type_of(handle, closed_type) &&
            closed_type == KernelObjectType::ipc_session) {
            result = objects_.close(handle);
            if (result && closed_session != 0 &&
                closed_session <= service_sessions_.size()) {
                service_sessions_[closed_session - 1U] = ServiceSession{};
            }
        } else {
            result = objects_.close(handle);
        }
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
    if (is_pseudo_handle(handle.value) ||
        (is_negative(timeout) && timeout != kInfinite)) {
        return RunStatus::unsupported_supervisor_call;
    }

    KernelObjectId object = 0;
    if (!lookup(handle, KernelObjectType::event, object) &&
        !lookup(handle, KernelObjectType::thread, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (objects_.try_acquire(object)) {
        set_result(kResultSuccess);
        return std::nullopt;
    }
    return block_current(object, timeout, 0);
}

// The thread waits on `object` and, for an arbiter, on `address` within it.
Kernel::Stop Kernel::block_current(KernelObjectId object, std::uint64_t timeout,
                                   std::uint32_t address) noexcept {
    const bool infinite = timeout == kInfinite;
    if (is_negative(timeout) && !infinite) {
        return RunStatus::unsupported_supervisor_call;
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
    thread.wait_address = address;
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
