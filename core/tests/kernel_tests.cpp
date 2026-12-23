#include <aurora/kernel_memory.hpp>
#include <aurora/kernel_objects.hpp>
#include <aurora/scheduler.hpp>

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using aurora::AddressSpace;
using aurora::GuestMemoryManager;
using aurora::GuestMemoryStatus;
using aurora::KernelHandle;
using aurora::KernelObjectStatus;
using aurora::KernelObjectTable;
using aurora::Permission;
using aurora::Scheduler;
using aurora::SchedulerStatus;
using aurora::ThreadId;
using aurora::ThreadState;

constexpr Permission kReadWrite = Permission::read | Permission::write;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

ThreadId create_thread(Scheduler& scheduler, std::uint32_t priority) {
    ThreadId id = 0;
    check(scheduler.create_thread(priority, id) == SchedulerStatus::success,
          "create thread");
    return id;
}

void test_scheduler_priority_and_yield_order() {
    Scheduler scheduler;
    check(!scheduler.choose_next(), "empty scheduler selects nothing");
    const ThreadId low = create_thread(scheduler, 40);
    const ThreadId first = create_thread(scheduler, 20);
    const ThreadId second = create_thread(scheduler, 20);

    check(scheduler.choose_next() == first, "lower priority value runs first, then FIFO");
    check(scheduler.yield(first) == SchedulerStatus::success, "yield first thread");
    check(scheduler.choose_next() == second, "yield moves a thread behind its peers");
    check(scheduler.set_priority(low, 10) == SchedulerStatus::success, "raise priority");
    check(scheduler.choose_next() == low, "priority change affects selection");
}

void test_scheduler_block_and_wake() {
    Scheduler scheduler;
    const ThreadId first = create_thread(scheduler, 20);
    const ThreadId second = create_thread(scheduler, 20);

    check(scheduler.wake(first) == SchedulerStatus::invalid_transition,
          "a runnable thread cannot be woken");
    check(scheduler.block(first) == SchedulerStatus::success, "block thread");
    check(scheduler.block(first) == SchedulerStatus::invalid_transition,
          "a blocked thread cannot be blocked again");
    check(scheduler.choose_next() == second, "blocked thread is not selected");
    check(scheduler.wake(first) == SchedulerStatus::success, "wake thread");
    check(scheduler.choose_next() == second, "woken thread queues behind ready peers");

    check(scheduler.sleep_for(second, 10) == SchedulerStatus::success, "sleep thread");
    check(scheduler.wake(second) == SchedulerStatus::invalid_transition,
          "wake does not end a sleep");
    check(scheduler.cancel_wait(second) == SchedulerStatus::success,
          "cancel_wait ends a sleep");
    check(scheduler.runnable_count() == 2, "both threads are runnable again");
}

void test_scheduler_virtual_time() {
    Scheduler scheduler;
    const ThreadId late = create_thread(scheduler, 20);
    const ThreadId early = create_thread(scheduler, 20);
    check(scheduler.sleep_until(late, 10) == SchedulerStatus::success, "sleep until 10");
    check(scheduler.sleep_until(early, 5) == SchedulerStatus::success, "sleep until 5");

    check(scheduler.advance_to(4) == SchedulerStatus::success && !scheduler.choose_next(),
          "threads stay asleep before their deadline");
    check(scheduler.advance_to(10) == SchedulerStatus::success, "advance past both deadlines");
    check(scheduler.choose_next() == early, "sleepers wake in deadline order");
    check(scheduler.runnable_count() == 2, "a deadline equal to the current tick is due");

    check(scheduler.advance_to(9) == SchedulerStatus::time_reversal,
          "time cannot move backwards");
    check(scheduler.advance_by(std::numeric_limits<std::uint64_t>::max()) ==
              SchedulerStatus::clock_overflow,
          "clock overflow is rejected");
    check(scheduler.sleep_for(late, std::numeric_limits<std::uint64_t>::max()) ==
              SchedulerStatus::clock_overflow,
          "sleep deadline overflow is rejected");
    check(scheduler.current_tick() == 10 && scheduler.runnable_count() == 2,
          "rejected operations leave time and states unchanged");
}

void test_scheduler_rejects_stale_ids() {
    Scheduler scheduler;
    const ThreadId old_id = create_thread(scheduler, 20);
    check(scheduler.exit_thread(old_id) == SchedulerStatus::success, "exit thread");
    const ThreadId new_id = create_thread(scheduler, 30);
    check(new_id != old_id, "a reused slot gets a new identifier");

    check(scheduler.exit_thread(old_id) == SchedulerStatus::invalid_thread &&
              scheduler.block(old_id) == SchedulerStatus::invalid_thread,
          "a stale identifier cannot affect the new thread");
    ThreadState state = ThreadState::runnable;
    check(scheduler.state_of(old_id, state) == SchedulerStatus::success &&
              state == ThreadState::dead,
          "the exited thread is reported as dead");
    check(scheduler.choose_next() == new_id, "the new thread stays runnable");
    check(scheduler.block(0) == SchedulerStatus::invalid_thread, "zero is never valid");
}

void test_event_reset_modes() {
    KernelObjectTable table;
    KernelHandle automatic;
    KernelHandle manual;
    check(static_cast<bool>(table.create_event(false, true, automatic)), "create auto event");
    check(static_cast<bool>(table.create_event(true, false, manual)), "create manual event");

    check(table.try_wait_event(automatic).signaled, "initial signal is observed");
    check(!table.try_wait_event(automatic).signaled, "auto-reset wait consumes the signal");

    check(!table.try_wait_event(manual).signaled, "event starts unsignaled");
    check(static_cast<bool>(table.signal_event(manual)), "signal manual event");
    check(table.try_wait_event(manual).signaled && table.try_wait_event(manual).signaled,
          "manual-reset signal survives waits");
    check(static_cast<bool>(table.reset_event(manual)), "reset manual event");
    check(!table.try_wait_event(manual).signaled, "reset clears the signal");
}

void test_closed_handles_stay_invalid() {
    KernelObjectTable table;
    KernelHandle old_handle;
    KernelHandle new_handle;
    check(static_cast<bool>(table.create_event(true, false, old_handle)), "create event");
    check(static_cast<bool>(table.close(old_handle)), "close event");
    check(table.live_count() == 0, "close updates the live count");
    check(static_cast<bool>(table.create_event(true, false, new_handle)), "reuse slot");
    check(new_handle.value != old_handle.value, "a reused slot gets a new handle");

    check(table.signal_event(old_handle).status == KernelObjectStatus::invalid_handle &&
              table.close(old_handle).status == KernelObjectStatus::invalid_handle,
          "a stale handle is rejected");
    check(!table.try_wait_event(new_handle).signaled && table.live_count() == 1,
          "a stale handle does not affect the new event");
    check(table.close(KernelHandle{}).status == KernelObjectStatus::invalid_handle,
          "the null handle is rejected");
}

void test_guest_memory_first_fit() {
    AddressSpace memory;
    check(memory.map(0x11000, 0x1000, Permission::read).success, "map foreign region");
    GuestMemoryManager manager(memory, 0x10000, 0x5000);

    const auto first = manager.allocate(1, kReadWrite);
    check(first && first.address == 0x10000 && first.size == 0x1000,
          "size is rounded up to a page");
    check(memory.write32(0x10000, 0xA1B2C3D4U).success, "allocated page is writable");
    const auto second = manager.allocate(0x2000, kReadWrite);
    check(second && second.address == 0x12000, "allocation skips a foreign mapping");
    const auto third = manager.allocate(0x1000, kReadWrite);
    check(third && third.address == 0x14000, "last arena page is usable");
    check(manager.allocate(1, kReadWrite).status == GuestMemoryStatus::out_of_space,
          "full arena is reported");

    check(manager.release(0x12000, 0x1000).status ==
              GuestMemoryStatus::allocation_not_found,
          "partial release is rejected");
    check(manager.release(0x11000, 0x1000).status ==
              GuestMemoryStatus::allocation_not_found,
          "foreign mapping cannot be released");
    check(manager.allocated_bytes() == 0x4000, "rejected releases keep accounting");

    check(static_cast<bool>(manager.release(0x10000, 0x1000)), "release first page");
    const auto reused = manager.allocate(0x1000, kReadWrite);
    check(reused && reused.address == 0x10000, "first hole is reused");
    std::uint32_t value = 1;
    check(memory.read32(0x10000, value).success && value == 0, "reused page is zeroed");

    check(static_cast<bool>(manager.protect(0x10000, 0x1000, Permission::read)),
          "protect allocation");
    check(!memory.write32(0x10000, 1).success, "protection is enforced");
}

void test_guest_memory_limits() {
    AddressSpace memory;
    GuestMemoryManager top(memory, 0xFFFFF000U, 0x1000);
    const auto last_page = top.allocate(0x1000, kReadWrite);
    check(last_page && last_page.address == 0xFFFFF000U,
          "arena may end at the address space limit");
    check(top.allocate(1, kReadWrite).status == GuestMemoryStatus::out_of_space,
          "search does not wrap past the address space limit");

    GuestMemoryManager overflowing(memory, 0xFFFFF000U, 0x2000);
    GuestMemoryManager unaligned(memory, 0x10001, 0x1000);
    check(!overflowing.valid() && !unaligned.valid(), "invalid arenas are rejected");
    check(overflowing.allocate(1, kReadWrite).status == GuestMemoryStatus::invalid_arena,
          "an invalid arena cannot allocate");

    GuestMemoryManager large(memory, 0x10000000U, 2U * AddressSpace::max_mapped_bytes);
    check(large.allocate(0, kReadWrite).status == GuestMemoryStatus::invalid_size &&
              large.allocate(std::numeric_limits<std::uint64_t>::max(), kReadWrite).status ==
                  GuestMemoryStatus::invalid_size,
          "zero and overflowing sizes are rejected");
    check(large.allocate(AddressSpace::max_mapped_bytes, kReadWrite).status ==
              GuestMemoryStatus::out_of_space,
          "backing limit includes memory mapped by others");
    check(memory.mapped_bytes() == 0x1000, "failed allocations map nothing");
}

}  // namespace

int main() {
    test_scheduler_priority_and_yield_order();
    test_scheduler_block_and_wake();
    test_scheduler_virtual_time();
    test_scheduler_rejects_stale_ids();
    test_event_reset_modes();
    test_closed_handles_stay_invalid();
    test_guest_memory_first_fit();
    test_guest_memory_limits();
    std::cout << "All aurora_kernel tests passed.\n";
    return EXIT_SUCCESS;
}
