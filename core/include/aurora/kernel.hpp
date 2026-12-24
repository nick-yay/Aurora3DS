#pragma once

#include <aurora/address_space.hpp>
#include <aurora/core.hpp>
#include <aurora/ipc.hpp>
#include <aurora/hid.hpp>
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
// kernel never keeps a reference that a program reload could invalidate. All
// calls on one kernel must pass the same memory, with the TLS area mapped.
class Kernel final {
public:
    static constexpr std::uint64_t ticks_per_second = 268111856;
    static constexpr std::uint32_t main_thread_priority = 0x30;
    static constexpr std::size_t max_threads = 32;
    static constexpr std::size_t max_handles = 256;
    static constexpr std::size_t max_debug_bytes = 4096;
    static constexpr std::size_t max_heaps = 64;
    static constexpr std::size_t max_hid_mappings = 8;
    static constexpr std::uint64_t max_guest_commit_bytes =
        AddressSpace::max_mapped_bytes - max_hid_mappings * AddressSpace::page_size;
    // One block per thread slot, writable by the guest.
    static constexpr std::uint32_t tls_base = 0x1FF82000;
    static constexpr std::uint32_t tls_block_bytes = 0x200;
    static constexpr std::uint32_t tls_bytes = max_threads * tls_block_bytes;

    Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;
    Kernel(Kernel&&) = delete;
    Kernel& operator=(Kernel&&) = delete;

    // Discards every thread, handle, and message, unmaps memory allocated by
    // the guest, rewinds the clock, and creates the main thread. Returns false
    // if host memory is exhausted or the TLS area is not writable.
    bool reset(AddressSpace& memory, std::uint32_t entry_point,
               std::uint32_t stack_top) noexcept;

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
    // Publishes an updated HID page to every mapped shared-memory view and
    // signals both PAD events.
    bool publish_hid(AddressSpace& memory, const HidSharedMemory::Image& image) noexcept;

private:
    // Indexed by the scheduler slot of `id`. The context of the current thread
    // lives in cpu_ until another thread is switched in.
    struct Thread {
        CpuState context{};
        ThreadId id = 0;
        KernelObjectId object = 0;  // Zero marks a free entry.
        KernelObjectId waiting_on = 0;
        std::uint32_t wait_address = 0;  // Used only by address arbiter waits.
        std::uint64_t wait_sequence = 0;
        std::array<KernelObjectId, max_handles> wait_objects{};
        std::array<std::uint32_t, max_handles> wait_indices{};
        std::size_t wait_object_count = 0;
        std::uint32_t wait_output_index = 0;
        bool wait_has_index = false;
    };

    // A region mapped by ControlMemory.
    struct Heap {
        std::uint32_t base = 0;
        std::uint32_t size = 0;
    };

    enum class ServiceKind : std::uint8_t { srv, apt, hid };
    struct ServiceSession {
        KernelObjectId object = 0;
        ServiceKind service = ServiceKind::srv;
    };

    struct HidMapping {
        std::uint32_t base = 0;
        bool active = false;
    };

    // An empty value means that execution continues.
    using Stop = std::optional<RunStatus>;

    Stop supervisor_call(AddressSpace& memory, std::uint32_t number) noexcept;
    Stop connect_to_port(AddressSpace& memory) noexcept;
    Stop send_sync_request(AddressSpace& memory) noexcept;
    Stop dispatch_srq(AddressSpace& memory, const IpcMessageView& message,
                      std::uint32_t command_address) noexcept;
    Stop dispatch_apt(AddressSpace& memory, const IpcMessageView& message,
                      std::uint32_t command_address) noexcept;
    Stop dispatch_hid(AddressSpace& memory, const IpcMessageView& message,
                      std::uint32_t command_address) noexcept;
    Stop query_memory(const AddressSpace& memory) noexcept;
    Stop map_memory_block(AddressSpace& memory) noexcept;
    Stop unmap_memory_block(AddressSpace& memory) noexcept;
    std::uint64_t committed_bytes(const AddressSpace& memory) const noexcept;
    Stop control_memory(AddressSpace& memory) noexcept;
    Stop create_thread(AddressSpace& memory) noexcept;
    Stop exit_thread() noexcept;
    Stop sleep_thread() noexcept;
    Stop get_thread_priority() noexcept;
    Stop create_event() noexcept;
    Stop create_address_arbiter() noexcept;
    Stop arbitrate_address(const AddressSpace& memory) noexcept;
    Stop get_resource_limit() noexcept;
    Stop get_resource_limit_values(AddressSpace& memory, bool current) noexcept;
    Stop handle_call(std::uint32_t number) noexcept;
    Stop create_mutex() noexcept;
    Stop release_mutex() noexcept;
    Stop wait_synchronization() noexcept;
    Stop wait_synchronization_n(AddressSpace& memory) noexcept;
    Stop output_debug_string(const AddressSpace& memory) noexcept;
    Stop schedule() noexcept;
    Stop block_current(KernelObjectId object, std::uint64_t timeout,
                       std::uint32_t address) noexcept;
    Stop block_current_many(const KernelObjectId* objects,
                            const std::uint32_t* indices, std::size_t count,
                            std::uint64_t timeout, bool returns_index) noexcept;

    bool prepare_tls(AddressSpace& memory, std::size_t index) noexcept;
    bool find_waiter(KernelObjectId object, std::uint32_t address, bool by_priority,
                     std::optional<std::size_t>& out) noexcept;
    bool lookup(KernelHandle handle, KernelObjectType type,
                KernelObjectId& out) const noexcept;
    bool signal(KernelObjectId object) noexcept;
    bool has_hid_event_waiter() const noexcept;
    bool handoff_mutex(KernelObjectId object) noexcept;
    bool wake(std::size_t index, KernelObjectId object) noexcept;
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
    std::vector<Heap> heaps_;
    std::array<ServiceSession, max_handles + 2U * max_threads> service_sessions_{};
    // APT keeps the process-wide lock and startup parameter across the fresh
    // service sessions that libctru opens for each command.
    KernelObjectId apt_lock_object_ = 0;
    bool apt_wakeup_pending_ = false;
    KernelObjectId hid_memory_object_ = 0;
    std::array<KernelObjectId, 5> hid_event_objects_{};
    std::array<HidMapping, max_hid_mappings> hid_mappings_{};
    HidSharedMemory::Image hid_image_{};
    std::string debug_output_;
    std::size_t current_ = 0;
    std::size_t live_threads_ = 0;
    std::uint64_t next_wait_sequence_ = 0;
    bool active_ = false;
    bool waiting_for_input_ = false;
    // Repeated by run once the process has stopped.
    RunResult stopped_{RunStatus::kernel_failure, 0, 0, 0};
};

}  // namespace aurora
