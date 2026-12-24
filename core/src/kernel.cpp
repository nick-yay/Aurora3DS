#include <aurora/kernel.hpp>

#include <algorithm>
#include <iterator>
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
constexpr std::uint32_t kResultSrvAccessDenied = 0xD8E06406U;
constexpr std::uint32_t kHidSharedMemorySize = 0x1000U;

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
    for (const HidMapping& mapping : hid_mappings_) {
        if (mapping.active) {
            memory.unmap(mapping.base, kHidSharedMemorySize);
        }
    }
    hid_mappings_.fill(HidMapping{});
    active_ = false;
    waiting_for_input_ = false;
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
    apt_lock_object_ = 0;
    apt_wakeup_pending_ = false;
    hid_memory_object_ = 0;
    hid_event_objects_.fill(0);
    hid_image_.fill(0);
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

    if (waiting_for_input_) {
        waiting_for_input_ = false;
        const Stop scheduled = schedule();
        if (scheduled) {
            if (*scheduled == RunStatus::deadlock && has_hid_event_waiter()) {
                waiting_for_input_ = true;
                return {RunStatus::waiting_for_input, 0, cpu_.program_counter(), 0};
            }
            active_ = false;
            stopped_ = {*scheduled, 0, cpu_.program_counter(), 0};
            return stopped_;
        }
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
        if (status == RunStatus::deadlock && has_hid_event_waiter()) {
            waiting_for_input_ = true;
            return {RunStatus::waiting_for_input, steps, cpu_.program_counter(), 0};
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
    if (thread.wait_has_index && result != kResultSuccess) {
        if (index == current_) {
            cpu_.set_register(1, 0xFFFFFFFFU);
        } else {
            thread.context.registers[1] = 0xFFFFFFFFU;
        }
    }
    if (index == current_) {
        cpu_.set_register(0, result);
    } else {
        thread.context.registers[0] = result;
    }
    for (std::size_t wait = 0; wait < thread.wait_object_count; ++wait) {
        objects_.release(thread.wait_objects[wait]);
        thread.wait_objects[wait] = 0;
        thread.wait_indices[wait] = 0;
    }
    thread.wait_object_count = 0;
    thread.waiting_on = 0;
    thread.wait_address = 0;
    thread.wait_has_index = false;
}

bool Kernel::wake(std::size_t index, KernelObjectId object) noexcept {
    Thread& thread = threads_[index];
    if (thread.wait_has_index) {
        for (std::size_t wait = 0; wait < thread.wait_object_count; ++wait) {
            if (thread.wait_objects[wait] == object) {
                thread.wait_output_index = thread.wait_indices[wait];
                if (index == current_) {
                    cpu_.set_register(1, thread.wait_output_index);
                } else {
                    thread.context.registers[1] = thread.wait_output_index;
                }
                break;
            }
        }
    }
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
        if (thread.wait_address != address) {
            continue;
        }
        bool waits_on_object = false;
        for (std::size_t wait = 0; wait < thread.wait_object_count; ++wait) {
            if (thread.wait_objects[wait] == object) {
                waits_on_object = true;
                break;
            }
        }
        if (!waits_on_object) {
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
            return wake(*selected, object);
        }
        if (!wake(*selected, object)) {
            return false;
        }
    }
}

bool Kernel::has_hid_event_waiter() const noexcept {
    for (const Thread& thread : threads_) {
        if (thread.object == 0 || thread.waiting_on == 0) continue;
        for (std::size_t index = 0; index < thread.wait_object_count; ++index) {
            const KernelObjectId waited = thread.wait_objects[index];
            if (hid_event_objects_[0] != 0 && waited == hid_event_objects_[0]) {
                return true;
            }
            if (hid_event_objects_[1] != 0 && waited == hid_event_objects_[1]) {
                return true;
            }
        }
    }
    return false;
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
    case 0x02U: return query_memory(memory);
    case 0x01U: return control_memory(memory);
    case 0x03U: return RunStatus::process_exited;
    case 0x08U: return create_thread(memory);
    case 0x09U: return exit_thread();
    case 0x0AU: return sleep_thread();
    case 0x0BU: return get_thread_priority();
    case 0x13U: return create_mutex();
    case 0x14U: return release_mutex();
    case 0x17U: return create_event();
    case 0x18U:
    case 0x19U:
    case 0x23U: return handle_call(number);
    case 0x1FU: return map_memory_block(memory);
    case 0x20U: return unmap_memory_block(memory);
    case 0x21U: return create_address_arbiter();
    case 0x22U: return arbitrate_address(memory);
    case 0x24U: return wait_synchronization();
    case 0x25U: return wait_synchronization_n(memory);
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
    // libctru passes out* in r0 and the name in r1, then stores the SVC's r1
    // result through out*. Return the handle in r1; the wrapper owns the store.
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
    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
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
    if (service_sessions_[object - 1U].service == ServiceKind::apt) {
        return dispatch_apt(memory, message,
                            static_cast<std::uint32_t>(command_address));
    }
    if (service_sessions_[object - 1U].service == ServiceKind::hid) {
        return dispatch_hid(memory, message,
                            static_cast<std::uint32_t>(command_address));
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
    const bool hid_user = name_length == 8U && name[0] == 'h' &&
        name[1] == 'i' && name[2] == 'd' && name[3] == ':' &&
        name[4] == 'U' && name[5] == 'S' && name[6] == 'E' && name[7] == 'R';
    const bool hid_supervisor = name_length == 8U && name[0] == 'h' &&
        name[1] == 'i' && name[2] == 'd' && name[3] == ':' &&
        name[4] == 'S' && name[5] == 'P' && name[6] == 'V' && name[7] == 'R';
    if (!apt_user && !apt_application && !hid_user && !hid_supervisor) {
        // libctru first probes APT:S and falls back to APT:A/APT:U on this
        // normal SRV error response.
        const std::uint32_t reply[] = {
            make_ipc_header(5U, 1U, 0U), kResultSrvAccessDenied};
        for (std::size_t index = 0; index < std::size(reply); ++index) {
            if (!memory.write32(command_address +
                                    static_cast<std::uint32_t>(index * 4U),
                                reply[index])) {
                return RunStatus::memory_fault;
            }
        }
        set_result(kResultSuccess);
        return std::nullopt;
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
    service_sessions_[object - 1U] = {
        object, (hid_user || hid_supervisor) ? ServiceKind::hid : ServiceKind::apt};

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

Kernel::Stop Kernel::dispatch_hid(AddressSpace& memory,
                                  const IpcMessageView& message,
                                  std::uint32_t command_address) noexcept {
    if (message.command_id != 0x0AU || message.normal_parameter_count != 0U ||
        message.translated_word_count != 0U) {
        return RunStatus::unsupported_supervisor_call;
    }

    if (hid_memory_object_ == 0) {
        KernelHandle initial{};
        if (!objects_.create_stateless(KernelObjectType::shared_memory, initial) ||
            !objects_.lookup(initial, hid_memory_object_) || hid_memory_object_ == 0) {
            if (initial) objects_.close(initial);
            return RunStatus::kernel_failure;
        }
        objects_.retain(hid_memory_object_);
        objects_.close(initial);
    }
    for (std::size_t index = 0; index < hid_event_objects_.size(); ++index) {
        if (hid_event_objects_[index] != 0) continue;
        KernelHandle initial{};
        if (!objects_.create_event(true, false, initial) ||
            !objects_.lookup(initial, hid_event_objects_[index]) ||
            hid_event_objects_[index] == 0) {
            if (initial) objects_.close(initial);
            return RunStatus::kernel_failure;
        }
        objects_.retain(hid_event_objects_[index]);
        objects_.close(initial);
    }

    std::array<KernelHandle, 6> handles{};
    if (!objects_.open_handle(hid_memory_object_, handles[0])) {
        return RunStatus::kernel_failure;
    }
    for (std::size_t index = 0; index < hid_event_objects_.size(); ++index) {
        if (!objects_.open_handle(hid_event_objects_[index], handles[index + 1U])) {
            for (const KernelHandle handle : handles) {
                if (handle) objects_.close(handle);
            }
            return RunStatus::kernel_failure;
        }
    }

    // libctru's reply uses a shared-handle descriptor for the memory block and
    // the five event handles. The client closes each handle in hidExit.
    const std::uint32_t reply[] = {
        make_ipc_header(0x0AU, 1U, 7U), kResultSuccess, 0x14000000U,
        handles[0].value, handles[1].value, handles[2].value,
        handles[3].value, handles[4].value, handles[5].value};
    for (std::size_t index = 0; index < std::size(reply); ++index) {
        if (!memory.write32(command_address + static_cast<std::uint32_t>(index * 4U),
                            reply[index])) {
            for (const KernelHandle handle : handles) objects_.close(handle);
            return RunStatus::memory_fault;
        }
    }
    set_result(kResultSuccess);
    return std::nullopt;
}

Kernel::Stop Kernel::query_memory(const AddressSpace& memory) noexcept {
    const MemoryRegionInfo region = memory.query(argument(2));
    std::uint32_t state = region.mapped ? 5U : 0U;  // Private or free.
    for (const HidMapping& mapping : hid_mappings_) {
        if (mapping.active && mapping.base == region.base) {
            state = 6U;  // Shared.
            break;
        }
    }
    constexpr std::uint64_t max_page_aligned_size = 0xFFFFF000U;
    cpu_.set_register(1, region.base);
    cpu_.set_register(2, static_cast<std::uint32_t>(
        std::min(region.size, max_page_aligned_size)));
    cpu_.set_register(3, static_cast<std::uint32_t>(region.permissions));
    cpu_.set_register(4, state);
    cpu_.set_register(5, 0);  // Page flags.
    set_result(kResultSuccess);
    return std::nullopt;
}

Kernel::Stop Kernel::map_memory_block(AddressSpace& memory) noexcept {
    const KernelHandle handle{argument(0)};
    const std::uint32_t address = argument(1);
    const std::uint32_t own_permissions = argument(2);
    const std::uint32_t other_permissions = argument(3);
    KernelObjectId object = 0;
    if (!objects_.lookup(handle, object) || object != hid_memory_object_ ||
        !lookup(handle, KernelObjectType::shared_memory, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (own_permissions > 3U ||
        (other_permissions > 3U && other_permissions != 0x10000000U)) {
        set_result(kResultInvalidPermissions);
        return std::nullopt;
    }
    if ((address % AddressSpace::page_size) != 0) {
        set_result(kResultMisalignedAddress);
        return std::nullopt;
    }
    std::size_t free_mapping = hid_mappings_.size();
    for (std::size_t index = 0; index < hid_mappings_.size(); ++index) {
        if (!hid_mappings_[index].active) {
            free_mapping = index;
            break;
        }
    }
    if (free_mapping == hid_mappings_.size()) {
        set_result(kResultOutOfMemory);
        return std::nullopt;
    }
    const Permission permissions = static_cast<Permission>(own_permissions);
    const AddressSpaceStatus mapped = memory.map(address, kHidSharedMemorySize,
                                                  permissions);
    if (!mapped) {
        set_result(mapped.error.reason == AddressSpaceErrorReason::allocation_failure
                       ? kResultOutOfMemory
                       : kResultInvalidAddress);
        return std::nullopt;
    }

    const Permission writable = Permission::read | Permission::write;
    bool copied = static_cast<bool>(
        memory.protect(address, kHidSharedMemorySize, writable));
    for (std::size_t offset = 0; copied && offset < hid_image_.size(); ++offset) {
        copied = static_cast<bool>(
            memory.write8(address + static_cast<std::uint32_t>(offset),
                          hid_image_[offset]));
    }
    if (!copied || !memory.protect(address, kHidSharedMemorySize, permissions)) {
        memory.unmap(address, kHidSharedMemorySize);
        set_result(kResultInvalidAddress);
        return std::nullopt;
    }
    hid_mappings_[free_mapping] = {address, permissions, true};
    set_result(kResultSuccess);
    return std::nullopt;
}

Kernel::Stop Kernel::unmap_memory_block(AddressSpace& memory) noexcept {
    const KernelHandle handle{argument(0)};
    const std::uint32_t address = argument(1);
    KernelObjectId object = 0;
    if (!objects_.lookup(handle, object) || object != hid_memory_object_ ||
        !lookup(handle, KernelObjectType::shared_memory, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    for (HidMapping& mapping : hid_mappings_) {
        if (!mapping.active || mapping.base != address) continue;
        if (!memory.unmap(address, kHidSharedMemorySize)) {
            set_result(kResultInvalidAddress);
            return std::nullopt;
        }
        mapping = HidMapping{};
        set_result(kResultSuccess);
        return std::nullopt;
    }
    set_result(kResultInvalidAddress);
    return std::nullopt;
}

bool Kernel::publish_hid(AddressSpace& memory,
                         const HidSharedMemory::Image& image) noexcept {
    hid_image_ = image;
    for (HidMapping& mapping : hid_mappings_) {
        if (!mapping.active) continue;
        const Permission writable = Permission::read | Permission::write;
        if (!memory.protect(mapping.base, kHidSharedMemorySize, writable)) return false;
        bool copied = true;
        for (std::size_t offset = 0; offset < image.size(); ++offset) {
            if (!memory.write8(mapping.base + static_cast<std::uint32_t>(offset),
                               image[offset])) {
                copied = false;
                break;
            }
        }
        if (!memory.protect(mapping.base, kHidSharedMemorySize, mapping.permissions) ||
            !copied) return false;
    }
    for (std::size_t index = 0; index < 2U; ++index) {
        if (hid_event_objects_[index] != 0 && !signal(hid_event_objects_[index])) {
            return false;
        }
    }
    return true;
}

Kernel::Stop Kernel::dispatch_apt(AddressSpace& memory,
                                  const IpcMessageView& message,
                                  std::uint32_t command_address) noexcept {
    const auto write_reply = [&](const std::uint32_t* words,
                                 std::size_t count) -> Stop {
        for (std::size_t index = 0; index < count; ++index) {
            const std::uint64_t address =
                static_cast<std::uint64_t>(command_address) + index * 4U;
            if (address >= (std::uint64_t{1} << 32U) ||
                !memory.write32(static_cast<std::uint32_t>(address), words[index])) {
                return RunStatus::memory_fault;
            }
        }
        set_result(kResultSuccess);
        return std::nullopt;
    };

    switch (message.command_id) {
    case 0x01U: {  // APT:GetLockHandle
        if (message.normal_parameter_count != 1U ||
            message.translated_word_count != 0U) {
            return RunStatus::unsupported_supervisor_call;
        }
        KernelHandle lock{};
        if (apt_lock_object_ == 0) {
            if (!objects_.create_mutex(false, 0, lock) ||
                !objects_.lookup(lock, apt_lock_object_) || apt_lock_object_ == 0) {
                if (lock) {
                    objects_.close(lock);
                }
                return RunStatus::kernel_failure;
            }
            objects_.retain(apt_lock_object_);
        } else if (!objects_.open_handle(apt_lock_object_, lock)) {
            return RunStatus::kernel_failure;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x01U, 3U, 2U), kResultSuccess, 0U, 0U, 0U,
            lock.value};
        const Stop status = write_reply(reply, std::size(reply));
        if (status) {
            objects_.close(lock);
        }
        return status;
    }
    case 0x02U: {  // APT:Initialize
        if (message.normal_parameter_count != 2U ||
            message.translated_word_count != 0U ||
            (message.normal_parameters[1] & 7U) > 6U) {
            return RunStatus::unsupported_supervisor_call;
        }
        KernelHandle notification{};
        KernelHandle resume{};
        if (!objects_.create_event(false, false, notification)) {
            return RunStatus::kernel_failure;
        }
        if (!objects_.create_event(false, true, resume)) {
            objects_.close(notification);
            return RunStatus::kernel_failure;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x02U, 1U, 3U), kResultSuccess, 0x04000000U,
            notification.value, resume.value};
        const Stop status = write_reply(reply, std::size(reply));
        if (status) {
            objects_.close(notification);
            objects_.close(resume);
        } else {
            apt_wakeup_pending_ = true;
        }
        return status;
    }
    case 0x03U:  // APT:Enable
    case 0x04U:  // APT:Finalize
    case 0x22U:  // APT:PrepareToCloseApplication
    case 0x43U:  // APT:NotifyToWait
        if (message.normal_parameter_count != 1U ||
            message.translated_word_count != 0U) {
            return RunStatus::unsupported_supervisor_call;
        }
        if (message.command_id == 0x03U &&
            (message.normal_parameters[0] & 7U) > 6U) {
            return RunStatus::unsupported_supervisor_call;
        }
        {
            const std::uint32_t reply[] = {
                make_ipc_header(message.command_id, 1U, 0U), kResultSuccess};
            const Stop status = write_reply(reply, std::size(reply));
            if (!status && message.command_id == 0x04U) {
                apt_wakeup_pending_ = false;
            }
            return status;
        }
    case 0x0EU: {  // APT:GlanceParameter leaves the startup WAKEUP pending.
        if (message.normal_parameter_count != 2U ||
            message.translated_word_count != 0U ||
            message.normal_parameters[1] > 0x1000U) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x0EU, 4U, 4U), kResultSuccess, 0U,
            apt_wakeup_pending_ ? 1U : 0U, 0U, 0U, 0U, 2U, 0U};
        return write_reply(reply, std::size(reply));
    }
    case 0x0DU: {  // APT:ReceiveParameter, one startup wake-up only.
        if (message.normal_parameter_count != 2U ||
            message.translated_word_count != 0U ||
            message.normal_parameters[1] > 0x1000U) {
            return RunStatus::unsupported_supervisor_call;
        }
        if (!apt_wakeup_pending_) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x0DU, 4U, 4U), kResultSuccess, 0U, 1U, 0U,
            0x10U, 0U, 2U, 0U};
        const Stop status = write_reply(reply, std::size(reply));
        if (!status) {
            apt_wakeup_pending_ = false;
        }
        return status;
    }
    case 0x27U: {  // APT:CloseApplication with no parameter or handle.
        if (message.normal_parameter_count != 1U ||
            message.translated_word_count != 4U ||
            message.normal_parameters[0] != 0U ||
            message.translated_parameters[0] != 0U ||
            message.translated_parameters[1] != 0U ||
            message.translated_parameters[2] != 2U ||
            message.translated_parameters[3] != 0U) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x27U, 1U, 0U), kResultSuccess};
        return write_reply(reply, std::size(reply));
    }
    case 0x4BU: {  // APT:AppletUtility, startup transition operations only.
        if (message.normal_parameter_count != 3U ||
            message.translated_word_count != 2U) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint32_t utility_id = message.normal_parameters[0];
        const std::uint32_t input_size = message.normal_parameters[1];
        const std::uint32_t output_size = message.normal_parameters[2];
        const bool sleep_if_shell_closed = utility_id == 4U && input_size == 1U;
        const bool unlock_transition = utility_id == 7U && input_size == 4U;
        if ((!sleep_if_shell_closed && !unlock_transition) || output_size != 1U) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint32_t expected_descriptor =
            (input_size << 14U) | (1U << 10U) | 0x2U;
        if (message.translated_parameters[0] != expected_descriptor) {
            return RunStatus::unsupported_supervisor_call;
        }
        const std::uint64_t input_address = message.translated_parameters[1];
        for (std::uint32_t offset = 0; offset < input_size; ++offset) {
            const std::uint64_t address = input_address + offset;
            std::uint8_t ignored = 0;
            if (address >= (std::uint64_t{1} << 32U) ||
                !memory.read8(static_cast<std::uint32_t>(address), ignored)) {
                return RunStatus::memory_fault;
            }
        }
        const std::uint64_t static_buffers =
            static_cast<std::uint64_t>(cpu_.save_state().thread_pointer) + 0x180U;
        if (static_buffers + 8U > (std::uint64_t{1} << 32U)) {
            return RunStatus::memory_fault;
        }
        std::uint32_t output_descriptor = 0;
        std::uint32_t output_address = 0;
        if (!memory.read32(static_cast<std::uint32_t>(static_buffers),
                           output_descriptor) ||
            !memory.read32(static_cast<std::uint32_t>(static_buffers + 4U),
                           output_address)) {
            return RunStatus::memory_fault;
        }
        if (output_descriptor != ((output_size << 14U) | 0x2U)) {
            return RunStatus::unsupported_supervisor_call;
        }
        if (!memory.write8(output_address, 0U)) {
            return RunStatus::memory_fault;
        }
        const std::uint32_t reply[] = {
            make_ipc_header(0x4BU, 2U, 0U), kResultSuccess, kResultSuccess};
        return write_reply(reply, std::size(reply));
    }
    default:
        return RunStatus::unsupported_supervisor_call;
    }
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
    for (KernelObjectId object = 1; object <= objects_.object_capacity(); ++object) {
        if (!objects_.mutex_owned_by(object, thread.id)) {
            continue;
        }
        if (!objects_.abandon_mutex(object, thread.id) || !handoff_mutex(object)) {
            return RunStatus::kernel_failure;
        }
    }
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

Kernel::Stop Kernel::create_mutex() noexcept {
    const std::uint32_t initially_locked = argument(1);
    if (initially_locked > 1U) {
        return RunStatus::unsupported_supervisor_call;
    }
    KernelHandle handle;
    if (!objects_.create_mutex(initially_locked != 0, threads_[current_].id, handle)) {
        return RunStatus::kernel_failure;
    }
    set_result(kResultSuccess);
    cpu_.set_register(1, handle.value);
    return std::nullopt;
}

Kernel::Stop Kernel::release_mutex() noexcept {
    const KernelHandle handle{argument(0)};
    if (is_pseudo_handle(handle.value)) {
        return RunStatus::unsupported_supervisor_call;
    }
    KernelObjectId object = 0;
    if (!lookup(handle, KernelObjectType::mutex, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    bool became_unlocked = false;
    const KernelObjectResult result =
        objects_.release_mutex(object, threads_[current_].id, became_unlocked);
    if (!result) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    if (became_unlocked && !handoff_mutex(object)) {
        return RunStatus::kernel_failure;
    }
    set_result(kResultSuccess);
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
            if (!wake(*selected, arbiter)) {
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
    KernelObjectType type = KernelObjectType::event;
    if (!objects_.type_of(handle, type) ||
        (type != KernelObjectType::event && type != KernelObjectType::thread &&
         type != KernelObjectType::mutex) ||
        !objects_.lookup(handle, object)) {
        set_result(kResultInvalidHandle);
        return std::nullopt;
    }
    const bool acquired = type == KernelObjectType::mutex
                              ? objects_.try_acquire_mutex(object, threads_[current_].id)
                              : objects_.try_acquire(object);
    if (acquired) {
        set_result(kResultSuccess);
        return std::nullopt;
    }
    return block_current(object, timeout, 0);
}

Kernel::Stop Kernel::wait_synchronization_n(AddressSpace& memory) noexcept {
    const std::uint32_t timeout_low = argument(0);
    const std::uint32_t handles_address = argument(1);
    const std::uint32_t count = argument(2);
    const std::uint32_t wait_all = argument(3);
    const std::uint64_t timeout = join_words(timeout_low, argument(4));
    if (count == 0 || count > max_handles || wait_all > 1U) {
        set_result(kResultInvalidEnum);
        return std::nullopt;
    }
    if (wait_all != 0) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (is_negative(timeout) && timeout != kInfinite) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (handles_address % 4U != 0) {
        set_result(kResultMisalignedAddress);
        return std::nullopt;
    }
    const std::uint64_t handles_end =
        static_cast<std::uint64_t>(handles_address) + 4U * count;
    if (handles_end > (std::uint64_t{1} << 32U)) {
        set_result(kResultInvalidAddress);
        return std::nullopt;
    }

    std::array<KernelObjectId, max_handles> resolved_objects{};
    std::array<KernelObjectType, max_handles> resolved_types{};
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint32_t handle_value = 0;
        if (!memory.read32(handles_address + 4U * index, handle_value)) {
            set_result(kResultInvalidAddress);
            return std::nullopt;
        }
        const KernelHandle handle{handle_value};
        KernelObjectId object = 0;
        KernelObjectType type = KernelObjectType::event;
        if (!objects_.type_of(handle, type) ||
            (type != KernelObjectType::event && type != KernelObjectType::thread &&
             type != KernelObjectType::mutex) ||
            !objects_.lookup(handle, object)) {
            set_result(kResultInvalidHandle);
            return std::nullopt;
        }
        resolved_objects[index] = object;
        resolved_types[index] = type;
    }

    std::array<KernelObjectId, max_handles> objects{};
    std::array<std::uint32_t, max_handles> indices{};
    std::size_t object_count = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        const KernelObjectId object = resolved_objects[index];
        const KernelObjectType type = resolved_types[index];
        const bool acquired =
            type == KernelObjectType::mutex
                ? objects_.try_acquire_mutex(object, threads_[current_].id)
                : objects_.try_acquire(object);
        if (acquired) {
            cpu_.set_register(1, index);
            set_result(kResultSuccess);
            return std::nullopt;
        }
        bool duplicate = false;
        for (std::size_t previous = 0; previous < object_count; ++previous) {
            if (objects[previous] == object) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            objects[object_count] = object;
            indices[object_count] = index;
            ++object_count;
        }
    }
    return block_current_many(objects.data(), indices.data(), object_count,
                              timeout, true);
}

bool Kernel::handoff_mutex(KernelObjectId object) noexcept {
    std::optional<std::size_t> selected;
    if (!find_waiter(object, 0, true, selected)) {
        return false;
    }
    if (!selected) {
        return true;
    }
    if (!objects_.try_acquire_mutex(object, threads_[*selected].id)) {
        return false;
    }
    return wake(*selected, object);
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
    thread.wait_objects[0] = object;
    thread.wait_indices[0] = 0;
    thread.wait_object_count = 1;
    thread.wait_has_index = false;
    return std::nullopt;
}

Kernel::Stop Kernel::block_current_many(const KernelObjectId* objects,
                                        const std::uint32_t* indices,
                                        std::size_t count,
                                        std::uint64_t timeout,
                                        bool returns_index) noexcept {
    if (count == 0 || count > max_handles) {
        return RunStatus::kernel_failure;
    }
    const bool infinite = timeout == kInfinite;
    if (is_negative(timeout) && !infinite) {
        return RunStatus::unsupported_supervisor_call;
    }
    if (timeout == 0) {
        if (returns_index) {
            cpu_.set_register(1, 0xFFFFFFFFU);
        }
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
    thread.waiting_on = objects[0];
    thread.wait_address = 0;
    thread.wait_sequence = next_wait_sequence_++;
    thread.wait_object_count = count;
    for (std::size_t wait = 0; wait < count; ++wait) {
        thread.wait_objects[wait] = objects[wait];
        thread.wait_indices[wait] = indices[wait];
        objects_.retain(objects[wait]);
    }
    thread.wait_has_index = returns_index;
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
