#include <aurora/kernel.hpp>
#include <aurora/hid.hpp>
#include <aurora/kernel_memory.hpp>
#include <aurora/kernel_objects.hpp>
#include <aurora/scheduler.hpp>

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using aurora::AddressSpace;
using aurora::GuestMemoryManager;
using aurora::GuestMemoryStatus;
using aurora::Kernel;
using aurora::KernelHandle;
using aurora::KernelObjectStatus;
using aurora::KernelObjectTable;
using aurora::Permission;
using aurora::RunResult;
using aurora::RunStatus;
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

void test_scheduler_stops_at_each_deadline() {
    Scheduler scheduler;
    const ThreadId late = create_thread(scheduler, 20);
    const ThreadId early = create_thread(scheduler, 20);
    check(scheduler.sleep_until(late, 10) == SchedulerStatus::success &&
              scheduler.sleep_until(early, 5) == SchedulerStatus::success,
          "sleep both threads");

    std::vector<ThreadId> expired;
    check(scheduler.next_deadline() == 5U, "earliest deadline");
    check(scheduler.advance_toward(20, expired) == SchedulerStatus::success &&
              scheduler.current_tick() == 5 && expired == std::vector<ThreadId>{early},
          "advance stops at the first deadline");
    check(scheduler.advance_toward(8, expired) == SchedulerStatus::success &&
              scheduler.current_tick() == 8 && expired.empty(),
          "advance reaches a limit before the next deadline");
    check(scheduler.advance_toward(20, expired) == SchedulerStatus::success &&
              scheduler.current_tick() == 10 && expired == std::vector<ThreadId>{late} &&
              !scheduler.next_deadline(),
          "advance stops at the last deadline");
}

// Guest programs.

constexpr std::uint32_t kCode = 0x1000;
constexpr std::uint32_t kData = 0x9000;
constexpr std::uint32_t kStack = 0x8000;
constexpr std::uint32_t kThreadA = 0x1400;
constexpr std::uint32_t kThreadB = 0x1800;
constexpr std::uint32_t kThreadC = 0x1C00;
// r10 holds kData in every thread that calls base(). Offsets from it:
constexpr std::uint32_t kEvent = 0x100;
constexpr std::uint32_t kHandle = 0x104;
constexpr std::uint32_t kResults = 0x200;

constexpr std::uint32_t kSrvHandle = 0x300;
constexpr std::uint32_t kAptHandle = 0x304;
constexpr std::uint32_t kAptLockHandle = 0x308;
constexpr std::uint32_t kAptNotificationHandle = 0x30C;
constexpr std::uint32_t kAptResumeHandle = 0x310;
constexpr std::uint32_t kIpcCommandBuffer = Kernel::tls_base + 0x80U;
constexpr std::uint32_t kIpcStaticBufferTable = Kernel::tls_base + 0x180U;
constexpr std::uint32_t kAptTestResults = 0x500;

constexpr std::uint32_t kConnectToPort = 0x2D;
constexpr std::uint32_t kSendSyncRequest = 0x32;
constexpr std::uint32_t kReleaseMutex = 0x14;
constexpr std::uint32_t kWaitAny = 0x25;

constexpr std::uint32_t kTimeout = 0x09401BFEU;
constexpr std::uint32_t kInvalidHandle = 0xD8E007F7U;
constexpr std::uint32_t kInvalidAddress = 0xE0E01BF5U;
constexpr std::uint32_t kOutOfMemory = 0xC860180AU;

constexpr std::uint32_t kControlMemory = 0x01;
constexpr std::uint32_t kExitProcess = 0x03;
constexpr std::uint32_t kCreateThread = 0x08;
constexpr std::uint32_t kExitThread = 0x09;
constexpr std::uint32_t kSleepThread = 0x0A;
constexpr std::uint32_t kGetThreadPriority = 0x0B;
constexpr std::uint32_t kCreateMutex = 0x13;
constexpr std::uint32_t kCreateEvent = 0x17;
constexpr std::uint32_t kSignalEvent = 0x18;
constexpr std::uint32_t kClearEvent = 0x19;
constexpr std::uint32_t kCreateArbiter = 0x21;
constexpr std::uint32_t kArbitrate = 0x22;
constexpr std::uint32_t kCloseHandle = 0x23;
constexpr std::uint32_t kWait = 0x24;
constexpr std::uint32_t kGetTick = 0x28;
constexpr std::uint32_t kGetResourceLimit = 0x38;
constexpr std::uint32_t kGetLimitValues = 0x39;
constexpr std::uint32_t kGetCurrentValues = 0x3A;
constexpr std::uint32_t kBreak = 0x3C;
constexpr std::uint32_t kDebugString = 0x3D;

std::uint32_t immediate(std::uint32_t value) {
    for (std::uint32_t rotation = 0; rotation < 32; rotation += 2) {
        const std::uint32_t byte =
            rotation == 0 ? value : (value << rotation) | (value >> (32 - rotation));
        if (byte <= 0xFF) {
            return ((rotation / 2) << 8) | byte;
        }
    }
    check(false, "immediate is not encodable");
    return 0;
}

struct Guest {
    AddressSpace memory;
    Kernel kernel;
    std::uint32_t cursor = kCode;

    Guest() {
        check(memory.map(kCode, 0x7000,
                         Permission::read | Permission::write | Permission::execute)
                  .success,
              "map code");
        check(memory.map(kData, 0x1000, kReadWrite).success, "map data");
        check(memory.map(Kernel::tls_base, Kernel::tls_bytes, kReadWrite).success, "map TLS");
        for (std::uint32_t index = 0; index < 26; ++index) {
            check(memory.write8(kData + index, static_cast<std::uint8_t>('A' + index)).success,
                  "write letters");
        }
        check(kernel.reset(memory, kCode, kStack), "reset kernel");
    }

    void at(std::uint32_t address) { cursor = address; }
    std::uint32_t emit(std::uint32_t word) {
        check(memory.write32(cursor, word).success, "emit instruction");
        cursor += 4;
        return cursor - 4;
    }
    void mov(std::uint32_t rd, std::uint32_t value) {
        emit(0xE3A00000U | (rd << 12) | immediate(value));
    }
    void mvn(std::uint32_t rd, std::uint32_t value) {
        emit(0xE3E00000U | (rd << 12) | immediate(value));
    }
    void word(std::uint32_t rd, std::uint32_t value) {
        mov(rd, value & 0xFFU);
        for (std::uint32_t shift = 8; shift < 32; shift += 8) {
            emit(0xE3800000U | (rd << 16) | (rd << 12) |
                 immediate(value & (0xFFU << shift)));
        }
    }
    void copy(std::uint32_t rd, std::uint32_t rm) { emit(0xE1A00000U | (rd << 12) | rm); }
    void add(std::uint32_t rd, std::uint32_t rn, std::uint32_t value) {
        emit(0xE2800000U | (rn << 16) | (rd << 12) | immediate(value));
    }
    void ldr(std::uint32_t rd, std::uint32_t offset) { emit(0xE59A0000U | (rd << 12) | offset); }
    void str(std::uint32_t rd, std::uint32_t offset) { emit(0xE58A0000U | (rd << 12) | offset); }
    void branch(std::uint32_t target) {
        emit(0xEA000000U | (((target - cursor - 8) >> 2) & 0x00FFFFFFU));
    }
    std::uint32_t svc(std::uint32_t number) { return emit(0xEF000000U | number); }
    void base() { mov(10, kData); }

    void write_ipc_word(std::uint32_t index, std::uint32_t value) {
        word(10, kIpcCommandBuffer);
        word(11, value);
        str(11, index * 4U);
    }
    void send_ipc(std::uint32_t handle_offset) {
        word(10, kData);
        ldr(0, handle_offset);
        svc(kSendSyncRequest);
    }
    void save_ipc_word(std::uint32_t index, std::uint32_t data_offset) {
        word(10, kIpcCommandBuffer);
        ldr(0, index * 4U);
        word(10, kData);
        str(0, data_offset);
    }
    void set_static_buffer(std::uint32_t slot, std::uint32_t descriptor,
                           std::uint32_t pointer) {
        word(10, kIpcStaticBufferTable);
        word(11, descriptor);
        str(11, slot * 8U);
        word(11, pointer);
        str(11, slot * 8U + 4U);
    }

    void create(std::uint32_t priority, std::uint32_t entry, std::uint32_t argument = 0) {
        mov(0, priority);
        mov(1, entry);
        mov(2, argument);
        mov(3, kStack);
        mvn(4, 1);  // -2
        svc(kCreateThread);
    }
    void event(std::uint32_t reset_type) {
        mov(1, reset_type);
        svc(kCreateEvent);
        str(1, kEvent);
    }
    void event_call(std::uint32_t number) {
        ldr(0, kEvent);
        svc(number);
    }
    // Waits on the handle stored at `offset`; a negative timeout is infinite.
    void wait(std::int32_t nanoseconds, std::uint32_t offset = kEvent) {
        ldr(0, offset);
        if (nanoseconds < 0) {
            mvn(2, 0);
            mvn(3, 0);
        } else {
            mov(2, static_cast<std::uint32_t>(nanoseconds));
            mov(3, 0);
        }
        svc(kWait);
    }
    void control_memory(std::uint32_t operation, std::uint32_t address,
                        std::uint32_t size, std::uint32_t permissions = 3) {
        word(0, operation);
        word(1, address);
        mov(2, 0);
        word(3, size);
        mov(4, permissions);
        svc(kControlMemory);
    }
    // Uses the arbiter stored at kHandle.
    void arbitrate(std::uint32_t type, std::uint32_t address, std::uint32_t value,
                   std::uint32_t nanoseconds = 0) {
        ldr(0, kHandle);
        word(1, address);
        mov(2, type);
        word(3, value);
        mov(4, nanoseconds);
        mov(5, 0);
        svc(kArbitrate);
    }
    void print(char letter) {
        mov(0, kData);
        add(0, 0, static_cast<std::uint32_t>(letter - 'A'));
        mov(1, 1);
        svc(kDebugString);
    }
    void sleep(std::uint32_t nanoseconds) {
        mov(0, nanoseconds);
        mov(1, 0);
        svc(kSleepThread);
    }

    RunResult run(std::size_t budget = 100000) { return kernel.run(memory, budget); }
    std::uint32_t data(std::uint32_t offset) {
        std::uint32_t value = 0;
        check(memory.read32(kData + offset, value).success, "read data");
        return value;
    }
    std::uint32_t reg(std::size_t index) { return kernel.visible_state().registers[index]; }
    std::string printed() {
        std::string letters;
        for (const char character : kernel.debug_output()) {
            if (character != '\n') {
                letters.push_back(character);
            }
        }
        return letters;
    }
};

void test_main_thread_and_priority() {
    Guest guest;
    const auto initial = guest.kernel.visible_state();
    check(initial.registers[13] == kStack && initial.program_counter == kCode &&
              initial.cpsr == 0 && initial.registers[0] == 0,
          "main thread state");

    guest.create(0x3F, kThreadA);
    guest.create(0x20, kThreadB, 0x55);
    guest.print('M');
    guest.svc(kExitThread);
    guest.at(kThreadA);
    guest.print('L');
    guest.svc(kExitThread);
    guest.at(kThreadB);
    guest.base();
    guest.str(0, kResults);
    guest.str(13, kResults + 4);
    guest.print('H');
    guest.svc(kExitThread);

    const RunResult result = guest.run();
    check(result.status == RunStatus::process_exited, "last thread exit ends the process");
    check(guest.printed() == "HML", "threads run by priority");
    check(guest.data(kResults) == 0x55 && guest.data(kResults + 4) == kStack,
          "new thread receives its argument and stack");
    const RunResult again = guest.run();
    check(again.status == RunStatus::process_exited && again.steps_executed == 0,
          "a stopped process stays stopped");
}

void build_oneshot(Guest& guest) {
    guest.base();
    guest.event(0);
    guest.create(0x28, kThreadA);
    guest.create(0x20, kThreadB);
    guest.create(0x28, kThreadC);
    guest.event_call(kSignalEvent);
    guest.print('M');
    guest.event_call(kSignalEvent);
    guest.print('N');
    guest.event_call(kSignalEvent);
    guest.print('O');
    guest.svc(kExitProcess);
    const std::uint32_t entries[] = {kThreadA, kThreadB, kThreadC};
    for (std::size_t index = 0; index < 3; ++index) {
        guest.at(entries[index]);
        guest.base();
        guest.wait(-1);
        guest.str(0, kResults + 4 * static_cast<std::uint32_t>(index));
        guest.print("ABC"[index]);
        guest.svc(kExitThread);
    }
}

void test_oneshot_preempts_one_waiter() {
    Guest guest;
    build_oneshot(guest);
    check(guest.run().status == RunStatus::process_exited, "oneshot run");
    check(guest.printed() == "BMANCO",
          "each signal wakes the most urgent, then first, waiter and preempts");
    check(guest.data(kResults) == 0 && guest.data(kResults + 4) == 0 &&
              guest.data(kResults + 8) == 0,
          "signaled waits succeed");
}

void test_sticky_and_clear() {
    Guest guest;
    guest.base();
    guest.event(1);
    guest.create(0x28, kThreadA);
    guest.create(0x20, kThreadB);
    guest.event_call(kSignalEvent);
    guest.print('M');
    guest.wait(0);
    guest.str(0, kResults);
    guest.event_call(kClearEvent);
    guest.str(0, kResults + 4);
    guest.wait(0);
    guest.str(0, kResults + 8);
    guest.svc(kExitProcess);
    for (const std::uint32_t entry : {kThreadA, kThreadB}) {
        guest.at(entry);
        guest.base();
        guest.wait(-1);
        guest.print(entry == kThreadA ? 'A' : 'B');
        guest.svc(kExitThread);
    }
    check(guest.run().status == RunStatus::process_exited, "sticky run");
    check(guest.printed() == "BAM", "a sticky signal wakes every waiter");
    check(guest.data(kResults) == 0 && guest.data(kResults + 4) == 0 &&
              guest.data(kResults + 8) == kTimeout,
          "a sticky event stays signaled until cleared");
}

void test_zero_timeout_poll() {
    Guest guest;
    guest.base();
    guest.event(0);
    guest.wait(0);
    guest.str(0, kResults);
    guest.event_call(kSignalEvent);
    guest.wait(0);
    guest.str(0, kResults + 4);
    guest.wait(0);
    guest.str(0, kResults + 8);
    guest.svc(kExitProcess);
    check(guest.run().status == RunStatus::process_exited, "poll run");
    check(guest.data(kResults) == kTimeout && guest.data(kResults + 4) == 0 &&
              guest.data(kResults + 8) == kTimeout,
          "polls never block and consume a oneshot signal");
}

// 100 ns is 27 ticks, counted after the wait SVC. The signaling SVC is the
// last instruction before the deadline when 25 fillers precede it.
void test_signal_and_timeout_on_the_same_tick() {
    for (const int fillers : {25, 26}) {
        Guest guest;
        guest.base();
        guest.event(0);
        guest.create(0x20, kThreadA);
        guest.ldr(0, kEvent);
        for (int index = 0; index < fillers; ++index) {
            guest.copy(7, 7);
        }
        guest.svc(kSignalEvent);
        guest.wait(0);
        guest.str(0, kResults + 4);
        guest.svc(kExitProcess);
        guest.at(kThreadA);
        guest.base();
        guest.wait(100);
        guest.str(0, kResults);
        guest.svc(kExitThread);

        check(guest.run().status == RunStatus::process_exited, "race run");
        if (fillers == 25) {
            check(guest.data(kResults) == 0, "the signal wins on the deadline tick");
            check(guest.data(kResults + 4) == kTimeout, "the waiter consumed the signal");
        } else {
            check(guest.data(kResults) == kTimeout, "a later signal loses");
            check(guest.data(kResults + 4) == 0, "an expired waiter consumes nothing");
        }
    }
}

void test_close_during_wait() {
    Guest guest;
    guest.base();
    guest.event(0);
    guest.create(0x20, kThreadA);
    guest.event_call(kCloseHandle);
    guest.str(0, kResults + 4);
    guest.event_call(kSignalEvent);
    guest.str(0, kResults + 8);
    guest.mov(1, 0);
    guest.svc(kCreateEvent);
    guest.str(1, kHandle);
    guest.sleep(1000);
    guest.svc(kExitProcess);
    guest.at(kThreadA);
    guest.base();
    guest.wait(100);
    guest.str(0, kResults);
    guest.svc(kExitThread);

    check(guest.run().status == RunStatus::process_exited, "close run");
    check(guest.data(kResults + 4) == 0 && guest.data(kResults + 8) == kInvalidHandle,
          "a closed handle is invalid");
    check(guest.data(kHandle) != guest.data(kEvent) && guest.data(kHandle) != 0,
          "a closed handle value is not reused immediately");
    check(guest.data(kResults) == kTimeout, "the wait survives the close");

    Guest stuck;
    stuck.base();
    stuck.event(0);
    stuck.create(0x20, kThreadA);
    stuck.event_call(kCloseHandle);
    stuck.svc(kExitThread);
    stuck.at(kThreadA);
    stuck.base();
    stuck.wait(-1);
    check(stuck.run().status == RunStatus::deadlock, "an orphaned infinite wait deadlocks");
}

void test_wait_on_threads() {
    Guest guest;
    guest.base();
    guest.create(0x20, kThreadA);  // Exits at once.
    guest.str(1, kHandle);
    guest.create(0x3F, kThreadB);  // Reuses the scheduler slot.
    guest.str(1, kHandle + 4);
    guest.wait(0, kHandle);
    guest.str(0, kResults);
    guest.wait(0, kHandle + 4);
    guest.str(0, kResults + 4);
    guest.wait(-1, kHandle + 4);
    guest.str(0, kResults + 8);
    guest.print('M');
    guest.svc(kExitProcess);
    guest.at(kThreadA);
    guest.svc(kExitThread);
    guest.at(kThreadB);
    guest.print('B');
    guest.svc(kExitThread);

    check(guest.run().status == RunStatus::process_exited, "join run");
    check(guest.data(kResults) == 0, "waiting on an exited thread succeeds");
    check(guest.data(kResults + 4) == kTimeout && guest.data(kResults + 8) == 0 &&
              guest.printed() == "BM",
          "a join wakes when the thread exits");
}

void test_invalid_handles() {
    Guest guest;
    guest.base();
    guest.create(0x3F, kThreadA);
    guest.str(1, kHandle);
    const std::uint32_t calls[] = {kSignalEvent, kClearEvent, kCloseHandle};
    for (std::uint32_t index = 0; index < 3; ++index) {
        guest.mov(0, 0);
        guest.svc(calls[index]);
        guest.str(0, kResults + 4 * index);
    }
    guest.mov(5, 0);
    guest.str(5, kEvent);
    guest.wait(0);
    guest.str(0, kResults + 12);
    guest.ldr(0, kHandle);
    guest.svc(kSignalEvent);
    guest.str(0, kResults + 16);
    guest.mvn(0, 0x7F00);
    guest.emit(0xE24000FFU);  // SUB r0, r0, #0xFF -> 0xFFFF8000
    guest.copy(6, 0);
    const std::uint32_t pseudo = guest.svc(kCloseHandle);

    const RunResult result = guest.run();
    check(guest.reg(6) == 0xFFFF8000U, "pseudo-handle value");
    check(result.status == RunStatus::unsupported_supervisor_call && result.address == pseudo,
          "pseudo-handles are unsupported");
    for (std::uint32_t index = 0; index < 5; ++index) {
        check(guest.data(kResults + 4 * index) == kInvalidHandle, "invalid handle result");
    }
}

void test_deadlock() {
    Guest guest;
    guest.base();
    guest.event(0);
    guest.ldr(0, kEvent);
    guest.mvn(2, 0);
    guest.mvn(3, 0);
    const std::uint32_t blocking = guest.svc(kWait);
    const RunResult result = guest.run();
    check(result.status == RunStatus::deadlock && result.address == blocking &&
              result.steps_executed == 8 && guest.kernel.current_tick() == 8,
          "waiting forever with nothing to signal is a deadlock");
}

void test_sleep_yield_and_time() {
    Guest guest;
    guest.create(0x30, kThreadA);
    guest.print('M');
    guest.sleep(0);
    guest.print('N');
    guest.sleep(1000);  // 269 ticks.
    guest.svc(kGetTick);
    guest.svc(kExitProcess);
    guest.at(kThreadA);
    guest.print('A');
    guest.sleep(0);
    guest.svc(kExitThread);
    check(guest.run().status == RunStatus::process_exited, "sleep run");
    check(guest.printed() == "MAN", "SleepThread(0) yields to equal priority");
    check(guest.reg(0) == guest.kernel.current_tick() - 2 && guest.reg(1) == 0 &&
              guest.reg(0) > 269 && guest.reg(0) < 300,
          "sleep advances the clock and GetSystemTick reads it");

    Guest longest;
    longest.mvn(0, 0);
    longest.mvn(1, 0x80000000U);
    longest.svc(kSleepThread);
    check(longest.run(3).status == RunStatus::step_limit_reached &&
              longest.kernel.current_tick() == 3U + 2472895395379634345ULL,
          "the longest sleep converts to ticks without overflow");
}

void test_thread_and_handle_limits() {
    Guest threads;
    threads.mov(7, 0);
    const std::uint32_t loop = threads.cursor;
    threads.create(0x3F, kThreadA);
    threads.add(7, 7, 1);
    threads.branch(loop);
    check(threads.run().status == RunStatus::kernel_failure &&
              threads.reg(7) == Kernel::max_threads - 1,
          "thread limit");

    Guest handles;
    handles.mov(7, 0);
    const std::uint32_t again = handles.cursor;
    handles.mov(1, 0);
    handles.svc(kCreateEvent);
    handles.add(7, 7, 1);
    handles.branch(again);
    check(handles.run().status == RunStatus::kernel_failure &&
              handles.reg(7) == Kernel::max_handles,
          "handle limit");
}

void test_debug_output() {
    for (const std::uint32_t bad : {0x8000U, 0x9FFFU}) {
        Guest guest;
        guest.print('A');
        guest.mov(0, bad & ~0xFFU);
        guest.add(0, 0, bad & 0xFFU);
        guest.mov(1, 2);
        const std::uint32_t call = guest.svc(kDebugString);
        const RunResult result = guest.run();
        check(result.status == RunStatus::memory_fault && result.address == call &&
                  result.steps_executed == 8 && guest.kernel.debug_output() == "A\n",
              "an unreadable range appends nothing");
    }

    Guest guest;
    guest.mov(0, kData);
    guest.mov(1, 1000);
    for (int index = 0; index < 6; ++index) {
        guest.svc(kDebugString);
        guest.mov(0, kData);
    }
    guest.svc(kExitProcess);
    check(guest.run().status == RunStatus::process_exited &&
              guest.kernel.debug_output().size() == Kernel::max_debug_bytes,
          "debug output is truncated");
}

void test_stop_statuses() {
    const auto stops = [](void (*build)(Guest&), RunStatus status, std::size_t steps,
                          const char* message) {
        Guest guest;
        build(guest);
        const RunResult result = guest.run();
        check(result.status == status && result.steps_executed == steps, message);
    };
    stops([](Guest& g) { g.svc(0x7F); }, RunStatus::unsupported_supervisor_call, 1,
          "unknown SVC");
    stops([](Guest& g) { g.mvn(1, 0); g.svc(kSleepThread); },
          RunStatus::unsupported_supervisor_call, 2, "negative sleep");
    stops([](Guest& g) { g.mov(1, 2); g.svc(kCreateEvent); },
          RunStatus::unsupported_supervisor_call, 2, "pulse event");
    stops([](Guest& g) { g.mvn(2, 1); g.mvn(3, 0); g.svc(kWait); },
          RunStatus::unsupported_supervisor_call, 3, "negative timeout");
    stops([](Guest& g) { g.mov(0, 0x30); g.mov(1, kThreadA); g.add(1, 1, 1);
                         g.mov(4, 0); g.svc(kCreateThread); },
          RunStatus::unsupported_supervisor_call, 5, "Thumb entry");
    stops([](Guest& g) { g.svc(kBreak); }, RunStatus::guest_break, 1, "break");
    stops([](Guest& g) { g.mov(0, 0); g.emit(0xE7F000F0U); },
          RunStatus::unsupported_instruction, 1, "unsupported instruction");
    stops([](Guest& g) { g.base(); g.ldr(0, 0xFFF); },
          RunStatus::memory_fault, 1, "memory fault");
    // A skipped SVC is an ordinary instruction.
    stops([](Guest& g) { g.emit(0x0F000001U); g.svc(kExitProcess); },
          RunStatus::process_exited, 2, "conditional SVC");

    Guest guest;
    guest.base();
    guest.create(0x40, kThreadA);
    guest.str(0, kResults);
    guest.mov(0, 0x30);
    guest.mov(4, 1);
    guest.svc(kCreateThread);
    guest.str(0, kResults + 4);
    guest.svc(kExitThread);
    check(guest.run().status == RunStatus::process_exited, "argument errors continue");
    check(guest.data(kResults) == 0xE0E01BFDU && guest.data(kResults + 4) == 0xD9001BEAU,
          "CreateThread argument errors");
}

void test_thread_local_storage() {
    constexpr std::uint32_t read_tls = 0xEE1D0F70U;  // MRC p15, 0, r0, c13, c0, 3
    Guest guest;
    guest.base();
    guest.create(0x20, kThreadA);
    guest.create(0x20, kThreadA);  // Reuses the slot of the exited thread.
    guest.emit(read_tls);
    guest.str(0, kResults);
    guest.svc(kExitProcess);
    guest.at(kThreadA);
    guest.base();
    guest.emit(read_tls);
    guest.str(0, kResults + 4);
    guest.emit(0xE5901000U);  // LDR r1, [r0]
    guest.str(1, kResults + 8);
    guest.mvn(1, 0);
    guest.emit(0xE5801000U);  // STR r1, [r0]
    guest.svc(kExitThread);
    check(guest.run().status == RunStatus::process_exited, "TLS run");
    check(guest.data(kResults) == Kernel::tls_base &&
              guest.data(kResults + 4) == Kernel::tls_base + Kernel::tls_block_bytes,
          "each thread has its own TLS block");
    check(guest.data(kResults + 8) == 0, "a reused TLS block is zeroed");
}

void test_control_memory() {
    constexpr std::uint32_t heap = 0x08000000U;
    constexpr std::uint32_t linear = 0x30000000U;
    Guest guest;
    const std::uint64_t initially_mapped = guest.memory.mapped_bytes();
    guest.base();
    const auto store = [&guest](std::uint32_t index) {
        guest.str(0, kResults + 8 * index);
        guest.str(1, kResults + 8 * index + 4);
    };
    guest.control_memory(3, heap, 0x2000);
    store(0);
    guest.emit(0xE5811000U);  // STR r1, [r1]
    guest.control_memory(3, heap + 0x1000U, 0x1000);
    store(1);
    guest.control_memory(3, 0x0DFFF000U, 0x2000);
    store(2);
    guest.control_memory(0x10003U, 0, 0x1000);
    store(3);
    guest.control_memory(0x10003U, 0, 0x1000);
    store(4);
    guest.control_memory(3, heap + 0x10000U, 0x04000000U);
    store(5);
    guest.control_memory(1, heap, 0x2000);
    store(6);
    guest.control_memory(3, heap, 0x1000, 1);
    store(7);
    guest.svc(kExitProcess);
    check(guest.run().status == RunStatus::process_exited, "memory run");
    const auto result = [&guest](std::uint32_t index) {
        return guest.data(kResults + 8 * index);
    };
    const auto address = [&guest](std::uint32_t index) {
        return guest.data(kResults + 8 * index + 4);
    };
    check(result(0) == 0 && address(0) == heap, "heap allocation");
    check(result(1) == kInvalidAddress && result(2) == kInvalidAddress,
          "overlapping and out-of-area allocations fail");
    check(result(3) == 0 && address(3) == linear && result(4) == 0 &&
              address(4) == linear + 0x1000U,
          "linear allocations choose free addresses");
    check(result(5) == kOutOfMemory, "the memory limit is enforced");
    check(result(6) == 0 && result(7) == 0, "a freed heap can be allocated again");
    std::uint32_t value = 1;
    check(guest.memory.read32(heap, value).success && value == 0 &&
              !guest.memory.write32(heap, 1).success,
          "a new heap is zeroed and has the requested permissions");

    check(guest.kernel.reset(guest.memory, kCode, kStack) &&
              guest.memory.mapped_bytes() == initially_mapped,
          "reset unmaps the guest's allocations");

    Guest partial;
    partial.control_memory(3, heap, 0x2000);
    partial.control_memory(1, heap, 0x1000);
    check(partial.run().status == RunStatus::unsupported_supervisor_call,
          "partial release is unsupported");
}

void test_thread_priority_query() {
    Guest guest;
    guest.base();
    guest.create(0x3F, kThreadA);
    guest.svc(kGetThreadPriority);
    guest.str(0, kResults);
    guest.str(1, kResults + 4);
    guest.word(1, 0xFFFF8000U);
    guest.svc(kGetThreadPriority);
    guest.str(1, kResults + 8);
    guest.mov(1, 0);
    guest.svc(kGetThreadPriority);
    guest.str(0, kResults + 12);
    guest.svc(kExitProcess);
    check(guest.run().status == RunStatus::process_exited, "priority run");
    check(guest.data(kResults) == 0 && guest.data(kResults + 4) == 0x3F &&
              guest.data(kResults + 8) == Kernel::main_thread_priority &&
              guest.data(kResults + 12) == kInvalidHandle,
          "GetThreadPriority");
}

void test_resource_limits() {
    Guest guest;
    guest.base();
    guest.word(1, 0xFFFF8001U);
    guest.svc(kGetResourceLimit);
    guest.str(1, kHandle);
    guest.mov(5, 1);  // RESLIMIT_COMMIT
    guest.str(5, kHandle + 4);
    const auto query = [&guest](std::uint32_t call, std::uint32_t offset) {
        guest.add(0, 10, offset);
        guest.ldr(1, kHandle);
        guest.word(2, kData + kHandle + 4);
        guest.mov(3, 1);
        guest.svc(call);
    };
    query(kGetLimitValues, kResults);
    query(kGetCurrentValues, kResults + 8);
    guest.wait(0, kHandle);
    guest.str(0, kResults + 16);
    guest.ldr(0, kHandle);
    guest.svc(kCloseHandle);
    guest.str(0, kResults + 20);
    query(kGetLimitValues, kResults);
    guest.str(0, kResults + 24);
    guest.svc(kExitProcess);
    check(guest.run().status == RunStatus::process_exited, "resource limit run");
    check(guest.data(kResults) == AddressSpace::max_mapped_bytes &&
              guest.data(kResults + 4) == 0 &&
              guest.data(kResults + 8) == guest.memory.mapped_bytes(),
          "committed memory and its limit");
    check(guest.data(kResults + 16) == kInvalidHandle && guest.data(kResults + 20) == 0 &&
              guest.data(kResults + 24) == kInvalidHandle,
          "a resource limit can be closed but not waited on");
}

void test_address_arbiter() {
    constexpr std::uint32_t word = kData + 0x300;
    constexpr std::uint32_t other = kData + 0x304;
    constexpr std::uint32_t minus_one = 0xFFFFFFFFU;
    Guest guest;
    guest.base();
    guest.svc(kCreateArbiter);
    guest.str(1, kHandle);
    guest.arbitrate(1, word, 0);  // 0 < 0 is false.
    guest.str(0, kResults);
    guest.mvn(5, 0);
    guest.str(5, 0x300);
    guest.str(5, 0x304);
    guest.create(0x28, kThreadA);
    guest.create(0x20, kThreadB);
    guest.create(0x20, kThreadC);
    guest.arbitrate(0, word, 1);
    guest.print('M');
    guest.arbitrate(0, word, minus_one);
    guest.print('N');
    guest.arbitrate(0, other, minus_one);
    guest.print('O');
    guest.arbitrate(3, word, 0, 100);
    guest.str(0, kResults + 4);
    guest.arbitrate(3, word, 0, 0);
    guest.str(0, kResults + 8);
    guest.arbitrate(1, word + 1, 0);
    guest.str(0, kResults + 12);
    guest.arbitrate(1, 0x8000, 0);
    guest.str(0, kResults + 16);
    guest.arbitrate(5, word, 0);
    guest.str(0, kResults + 20);
    guest.mov(6, 0);
    guest.str(6, kHandle);
    guest.arbitrate(1, word, 0);
    guest.str(0, kResults + 24);
    guest.svc(kExitProcess);
    const std::uint32_t entries[] = {kThreadA, kThreadB, kThreadC};
    for (std::size_t index = 0; index < 3; ++index) {
        guest.at(entries[index]);
        guest.base();
        guest.arbitrate(1, index == 2 ? other : word, 0);
        guest.print("ABC"[index]);
        guest.svc(kExitThread);
    }
    check(guest.run().status == RunStatus::process_exited, "arbiter run");
    check(guest.printed() == "BMANCO",
          "a signal wakes the most urgent waiters of its own address");
    check(guest.data(kResults) == 0, "a false comparison does not wait");
    check(guest.data(kResults + 4) == kTimeout && guest.data(kResults + 8) == kTimeout,
          "arbiter waits time out");
    check(guest.data(kResults + 12) == 0xD8E007F1U &&
              guest.data(kResults + 16) == kInvalidAddress &&
              guest.data(kResults + 20) == 0xD8E007EDU &&
              guest.data(kResults + 24) == kInvalidHandle,
          "arbiter argument errors");
}

void test_srv_and_apt_ipc_startup_commands() {
    constexpr std::uint32_t app_id = 0x101U;
    constexpr std::uint32_t port_name = 0x80U;
    constexpr std::uint32_t result = kAptTestResults;
    Guest guest;
    check(guest.memory.map(kData + 0x1000U, 0x1000U, kReadWrite).success,
          "map space for APT static buffers");
    check(guest.memory.write8(kData + 0x600U, 0xFFU).success &&
              guest.memory.write32(kData + 0x604U, 0x10U).success,
          "seed APT AppletUtility input and output buffers");

    const char srv_name[] = "srv:";
    for (std::size_t index = 0; index < sizeof(srv_name); ++index) {
        check(guest.memory.write8(kData + port_name + static_cast<std::uint32_t>(index),
                                  static_cast<std::uint8_t>(srv_name[index]))
                  .success,
              "write SRV port name");
    }
    guest.word(0, kData + kSrvHandle);
    guest.word(1, kData + port_name);
    guest.svc(kConnectToPort);
    guest.copy(2, 1);  // The libctru wrapper stores the returned handle from r1.
    guest.word(10, kData);
    guest.str(0, result);
    guest.str(2, kSrvHandle);

    guest.write_ipc_word(0, aurora::make_ipc_header(1, 0, 2));  // srv:RegisterClient
    guest.write_ipc_word(1, 0x20U);  // IPC_Desc_CurProcessId
    guest.write_ipc_word(2, 0U);
    guest.send_ipc(kSrvHandle);
    guest.save_ipc_word(0, result + 4U);
    guest.save_ipc_word(1, result + 8U);

    guest.write_ipc_word(0, aurora::make_ipc_header(5, 4, 0));  // srv:GetServiceHandle
    guest.write_ipc_word(1, 0x3A545041U);  // "APT:"
    guest.write_ipc_word(2, 0x55U);        // "U"
    guest.write_ipc_word(3, 5U);
    guest.write_ipc_word(4, 0U);
    guest.send_ipc(kSrvHandle);
    guest.save_ipc_word(0, result + 0x0CU);
    guest.save_ipc_word(1, result + 0x10U);
    guest.save_ipc_word(2, result + 0x14U);
    guest.save_ipc_word(3, result + 0x18U);
    guest.save_ipc_word(3, kAptHandle);

    guest.write_ipc_word(0, aurora::make_ipc_header(1, 1, 0));  // APT:GetLockHandle
    guest.write_ipc_word(1, 0U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(0, result + 0x1CU);
    guest.save_ipc_word(1, result + 0x20U);
    guest.save_ipc_word(2, result + 0x24U);
    guest.save_ipc_word(3, result + 0x28U);
    guest.save_ipc_word(4, result + 0x2CU);
    guest.save_ipc_word(5, result + 0x30U);
    guest.save_ipc_word(5, kAptLockHandle);

    guest.word(10, kData);
    guest.ldr(0, kAptLockHandle);
    guest.mov(2, 0U);
    guest.mov(3, 0U);
    guest.svc(kWait);  // aptSendCommand waits on this mutex.
    guest.word(10, kData);
    guest.str(0, result + 0x34U);
    guest.word(10, kData);
    guest.ldr(0, kAptLockHandle);
    guest.svc(kReleaseMutex);
    guest.word(10, kData);
    guest.str(0, result + 0x38U);

    guest.write_ipc_word(0, aurora::make_ipc_header(2, 2, 0));  // APT:Initialize
    guest.write_ipc_word(1, app_id);
    guest.write_ipc_word(2, 0U);  // APTPOS_APP, no special attribute flags
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(0, result + 0x3CU);
    guest.save_ipc_word(1, result + 0x40U);
    guest.save_ipc_word(2, result + 0x44U);
    guest.save_ipc_word(3, result + 0x48U);
    guest.save_ipc_word(4, result + 0x4CU);
    guest.save_ipc_word(3, kAptNotificationHandle);
    guest.save_ipc_word(4, kAptResumeHandle);

    guest.word(10, kData);
    guest.ldr(0, kAptNotificationHandle);
    guest.mov(2, 0U);
    guest.mov(3, 0U);
    guest.svc(kWait);
    guest.word(10, kData);
    guest.str(0, result + 0x50U);
    guest.word(10, kData);
    guest.ldr(0, kAptResumeHandle);
    guest.mov(2, 0U);
    guest.mov(3, 0U);
    guest.svc(kWait);
    guest.word(10, kData);
    guest.str(0, result + 0x54U);

    guest.write_ipc_word(0, aurora::make_ipc_header(3, 1, 0));  // APT:Enable
    guest.write_ipc_word(1, 0U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(1, result + 0x58U);

    guest.write_ipc_word(0, aurora::make_ipc_header(0x43, 1, 0));  // APT:NotifyToWait
    guest.write_ipc_word(1, app_id);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(1, result + 0x5CU);

    guest.set_static_buffer(0, (0x1000U << 14U) | 2U, kData + 0x700U);
    guest.write_ipc_word(0, aurora::make_ipc_header(0x0E, 2, 0));  // APT:GlanceParameter
    guest.write_ipc_word(1, app_id);
    guest.write_ipc_word(2, 0x1000U);
    guest.send_ipc(kAptHandle);
    for (std::uint32_t index = 0; index < 9U; ++index) {
        guest.save_ipc_word(index, result + 0x60U + index * 4U);
    }

    guest.set_static_buffer(0, (0x1000U << 14U) | 2U, kData + 0x700U);
    guest.write_ipc_word(0, aurora::make_ipc_header(0x0D, 2, 0));  // APT:ReceiveParameter
    guest.write_ipc_word(1, app_id);
    guest.write_ipc_word(2, 0x1000U);
    guest.send_ipc(kAptHandle);
    for (std::uint32_t index = 0; index < 9U; ++index) {
        guest.save_ipc_word(index, result + 0x84U + index * 4U);
    }

    guest.set_static_buffer(0, (1U << 14U) | 2U, kData + 0x600U);
    guest.write_ipc_word(0, aurora::make_ipc_header(0x4B, 3, 2));  // APT:AppletUtility
    guest.write_ipc_word(1, 4U);   // SleepIfShellClosed
    guest.write_ipc_word(2, 1U);
    guest.write_ipc_word(3, 1U);
    guest.write_ipc_word(4, (1U << 14U) | (1U << 10U) | 2U);
    guest.write_ipc_word(5, kData + 0x600U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(0, result + 0xA8U);
    guest.save_ipc_word(1, result + 0xACU);
    guest.save_ipc_word(2, result + 0xB0U);

    guest.write_ipc_word(0, aurora::make_ipc_header(0x4B, 3, 2));
    guest.write_ipc_word(1, 7U);   // UnlockTransition
    guest.write_ipc_word(2, 4U);
    guest.write_ipc_word(3, 1U);
    guest.write_ipc_word(4, (4U << 14U) | (1U << 10U) | 2U);
    guest.write_ipc_word(5, kData + 0x604U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(0, result + 0xB4U);
    guest.save_ipc_word(1, result + 0xB8U);
    guest.save_ipc_word(2, result + 0xBCU);

    guest.write_ipc_word(0, aurora::make_ipc_header(0x22, 1, 0));  // PrepareToCloseApplication
    guest.write_ipc_word(1, 1U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(1, result + 0xC0U);

    guest.write_ipc_word(0, aurora::make_ipc_header(0x27, 1, 4));  // CloseApplication
    guest.write_ipc_word(1, 0U);
    guest.write_ipc_word(2, 0U);  // IPC_Desc_SharedHandles(1)
    guest.write_ipc_word(3, 0U);
    guest.write_ipc_word(4, 2U);  // IPC_Desc_StaticBuffer(0, 0)
    guest.write_ipc_word(5, 0U);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(1, result + 0xC4U);

    guest.write_ipc_word(0, aurora::make_ipc_header(4, 1, 0));  // APT:Finalize
    guest.write_ipc_word(1, app_id);
    guest.send_ipc(kAptHandle);
    guest.save_ipc_word(1, result + 0xC8U);
    guest.svc(kExitProcess);

    const RunResult execution = guest.run();
    if (execution.status != RunStatus::process_exited) {
        std::cerr << "APT IPC stop status=" << static_cast<int>(execution.status)
                  << " pc=0x" << std::hex << guest.kernel.visible_state().program_counter
                  << " r0=0x" << guest.reg(0) << " r1=0x" << guest.reg(1)
                  << std::dec << " steps=" << execution.steps_executed << '\n';
    }
    check(execution.status == RunStatus::process_exited,
          "SRV and APT command sequence completes through guest IPC");
    check(guest.data(result) == 0 && guest.data(kSrvHandle) != 0,
          "ConnectToPort returns a live SRV session");
    check(guest.data(result + 4U) == aurora::make_ipc_header(1, 1, 0) &&
              guest.data(result + 8U) == 0,
          "srv:RegisterClient returns a successful reply");
    check(guest.data(result + 0x0CU) == aurora::make_ipc_header(5, 1, 2) &&
              guest.data(result + 0x10U) == 0 && guest.data(result + 0x14U) == 0x10U &&
              guest.data(result + 0x18U) == guest.data(kAptHandle) &&
              guest.data(kAptHandle) != 0 && guest.data(kAptHandle) != guest.data(kSrvHandle),
          "srv:GetServiceHandle returns an APT session with a move-handle descriptor");
    check(guest.data(result + 0x1CU) == aurora::make_ipc_header(1, 3, 2) &&
              guest.data(result + 0x20U) == 0 && guest.data(result + 0x2CU) == 0 &&
              guest.data(result + 0x30U) == guest.data(kAptLockHandle) &&
              guest.data(kAptLockHandle) != 0,
          "APT:GetLockHandle returns its shared mutex handle");
    check(guest.data(result + 0x34U) == 0 && guest.data(result + 0x38U) == 0,
          "APT lock handle works with WaitSynchronization and ReleaseMutex");
    check(guest.data(result + 0x3CU) == aurora::make_ipc_header(2, 1, 3) &&
              guest.data(result + 0x40U) == 0 &&
              guest.data(result + 0x44U) == 0x04000000U &&
              guest.data(result + 0x48U) == guest.data(kAptNotificationHandle) &&
              guest.data(result + 0x4CU) == guest.data(kAptResumeHandle) &&
              guest.data(kAptNotificationHandle) != 0 &&
              guest.data(kAptResumeHandle) != 0 &&
              guest.data(kAptNotificationHandle) != guest.data(kAptResumeHandle),
          "APT:Initialize returns the descriptor and two distinct event handles");
    check(guest.data(result + 0x50U) == kTimeout && guest.data(result + 0x54U) == 0,
          "APT notification starts unsignaled and resume starts signaled");
    check(guest.data(result + 0x58U) == 0 && guest.data(result + 0x5CU) == 0,
          "APT:Enable and NotifyToWait return success");
    check(guest.data(result + 0x60U) == aurora::make_ipc_header(0x0E, 4, 4) &&
              guest.data(result + 0x64U) == 0 && guest.data(result + 0x68U) == 0 &&
              guest.data(result + 0x6CU) == 1U && guest.data(result + 0x70U) == 0 &&
              guest.data(result + 0x74U) == 0 && guest.data(result + 0x78U) == 0 &&
              guest.data(result + 0x7CU) == 2U && guest.data(result + 0x80U) == 0,
          "APT:GlanceParameter exposes the pending startup WAKEUP without consuming it");
    check(guest.data(result + 0x84U) == aurora::make_ipc_header(0x0D, 4, 4) &&
              guest.data(result + 0x88U) == 0 && guest.data(result + 0x8CU) == 0 &&
              guest.data(result + 0x90U) == 1U && guest.data(result + 0x94U) == 0 &&
              guest.data(result + 0x98U) == 0x10U && guest.data(result + 0x9CU) == 0 &&
              guest.data(result + 0xA0U) == 2U && guest.data(result + 0xA4U) == 0,
          "APT:ReceiveParameter provides the startup WAKEUP and an empty static buffer");
    check(guest.data(result + 0xA8U) == aurora::make_ipc_header(0x4B, 2, 0) &&
              guest.data(result + 0xACU) == 0 && guest.data(result + 0xB0U) == 0 &&
              guest.data(result + 0xB4U) == aurora::make_ipc_header(0x4B, 2, 0) &&
              guest.data(result + 0xB8U) == 0 && guest.data(result + 0xBCU) == 0,
          "APT startup AppletUtility static-buffer descriptors are accepted");
    std::uint8_t applet_utility_output = 0xFFU;
    check(guest.memory.read8(kData + 0x600U, applet_utility_output).success &&
              applet_utility_output == 0 && guest.data(result + 0xC0U) == 0 &&
              guest.data(result + 0xC4U) == 0 && guest.data(result + 0xC8U) == 0,
          "APT prepare-close, zero-data close, and finalize return success");
}

void test_apt_rejects_unmapped_utility_input() {
    Guest guest;
    constexpr std::uint32_t port_name = 0x80U;
    const char name[] = "srv:";
    for (std::size_t index = 0; index < sizeof(name); ++index) {
        check(guest.memory.write8(kData + port_name + static_cast<std::uint32_t>(index),
                                  static_cast<std::uint8_t>(name[index])).success,
              "write SRV port name for malformed APT request");
    }
    check(guest.memory.write8(kData + 0x600U, 0xFFU).success,
          "seed APT output byte for malformed request");
    guest.word(0, kData + kSrvHandle);
    guest.word(1, kData + port_name);
    guest.svc(kConnectToPort);
    guest.copy(2, 1);
    guest.word(10, kData);
    guest.str(2, kSrvHandle);
    guest.write_ipc_word(0, aurora::make_ipc_header(5, 4, 0));
    guest.write_ipc_word(1, 0x3A545041U);
    guest.write_ipc_word(2, 0x55U);
    guest.write_ipc_word(3, 5U);
    guest.write_ipc_word(4, 0U);
    guest.send_ipc(kSrvHandle);
    guest.save_ipc_word(3, kAptHandle);
    guest.set_static_buffer(0, (1U << 14U) | 2U, kData + 0x600U);
    guest.write_ipc_word(0, aurora::make_ipc_header(0x4B, 3, 2));
    guest.write_ipc_word(1, 4U);
    guest.write_ipc_word(2, 1U);
    guest.write_ipc_word(3, 1U);
    guest.write_ipc_word(4, (1U << 14U) | (1U << 10U) | 2U);
    guest.write_ipc_word(5, 0x8000U);  // Unmapped input address.
    guest.send_ipc(kAptHandle);
    const RunResult result = guest.run();
    std::uint8_t output = 0;
    check(result.status == RunStatus::memory_fault &&
              guest.memory.read8(kData + 0x600U, output).success && output == 0xFFU,
          "APT AppletUtility rejects unreadable input without changing output");
}

void test_hid_service_maps_memory_and_signals_events() {
    constexpr std::uint32_t result = kAptTestResults + 0x100U;
    constexpr std::uint32_t srv_handle = result;
    constexpr std::uint32_t hid_handle = result + 4U;
    constexpr std::uint32_t map_address = 0x10000000U;
    constexpr std::uint32_t pad0_handle_offset = 0x24U;
    constexpr std::uint32_t pad1_handle_offset = 0x28U;
    constexpr std::uint32_t wait0_result_offset = 0x70U;
    constexpr std::uint32_t wait1_result_offset = 0x74U;
    constexpr std::uint32_t mapped_pad_offset = 0x78U;
    constexpr std::uint32_t mapped_touch_offset = 0x7CU;

    Guest guest;
    constexpr std::uint32_t port_name = 0x80U;
    constexpr char srv_name[] = "srv:";
    for (std::size_t index = 0; index < sizeof(srv_name); ++index) {
        check(guest.memory.write8(kData + port_name + static_cast<std::uint32_t>(index),
                                  static_cast<std::uint8_t>(srv_name[index])).success,
              "write SRV port name for HID service");
    }
    guest.word(0, kData + srv_handle);
    guest.word(1, kData + port_name);
    guest.svc(kConnectToPort);
    guest.copy(2, 1);
    guest.word(10, kData);
    guest.str(2, srv_handle);

    guest.write_ipc_word(0, aurora::make_ipc_header(1, 0, 2));
    guest.write_ipc_word(1, 0x20U);
    guest.write_ipc_word(2, 0U);
    guest.send_ipc(srv_handle);

    guest.write_ipc_word(0, aurora::make_ipc_header(5, 4, 0));
    guest.write_ipc_word(1, 0x3A646968U);  // "hid:"
    guest.write_ipc_word(2, 0x52455355U);  // "USER"
    guest.write_ipc_word(3, 8U);
    guest.write_ipc_word(4, 0U);
    guest.send_ipc(srv_handle);
    guest.save_ipc_word(3, hid_handle);
    guest.save_ipc_word(0, result + 8U);
    guest.save_ipc_word(1, result + 0x0CU);
    guest.save_ipc_word(2, result + 0x10U);

    guest.write_ipc_word(0, aurora::make_ipc_header(0x0AU, 0U, 0U));
    guest.send_ipc(hid_handle);
    for (std::uint32_t index = 0; index < 9U; ++index) {
        guest.save_ipc_word(index, result + 0x14U + index * 4U);
    }

    // Invalid alignment and permissions must fail before creating a mapping.
    guest.word(10, kData);
    guest.ldr(0, result + 0x20U);
    guest.word(1, map_address + 1U);
    guest.mov(2, 3U);
    guest.mov(3, 3U);
    guest.svc(0x1FU);
    guest.word(10, kData);
    guest.str(0, result + 0x3CU);
    guest.word(10, kData);
    guest.ldr(0, result + 0x20U);
    guest.word(1, map_address);
    guest.mov(2, 3U);  // Writable view is disallowed.
    guest.mov(3, 3U);
    guest.svc(0x1FU);
    guest.word(10, kData);
    guest.str(0, result + 0x40U);

    guest.word(10, kData);
    guest.ldr(0, result + 0x20U);
    guest.word(1, map_address);
    guest.mov(2, 1U);
    guest.word(3, 0x10000000U);
    guest.svc(0x1FU);  // MapMemoryBlock
    guest.word(10, kData);
    guest.str(0, result + 0x44U);

    const std::uint32_t loop = guest.cursor;
    guest.branch(loop);
    const std::uint32_t wait_code = guest.cursor;
    guest.wait(-1, result + pad0_handle_offset);
    guest.word(10, kData);
    guest.str(0, wait0_result_offset);
    guest.wait(-1, result + pad1_handle_offset);
    guest.word(10, kData);
    guest.str(0, wait1_result_offset);
    guest.word(10, map_address + 0x28U);
    guest.ldr(0, 0U);
    guest.word(10, kData);
    guest.str(0, mapped_pad_offset);
    guest.word(10, map_address + 0xC8U);
    guest.ldr(0, 0U);
    guest.word(10, kData);
    guest.str(0, mapped_touch_offset);
    guest.word(10, kData);
    guest.ldr(0, result + 0x20U);
    guest.word(1, map_address);
    guest.svc(0x20U);  // UnmapMemoryBlock
    guest.word(10, kData);
    guest.str(0, result + 0x48U);
    guest.svc(kExitProcess);

    guest.at(loop);
    guest.branch(wait_code);
    const RunResult waiting = guest.run(100000);
    if (waiting.status != RunStatus::waiting_for_input) {
        std::cerr << "HID wait status=" << static_cast<int>(waiting.status)
                  << " address=0x" << std::hex << waiting.address
                  << " instruction=0x" << waiting.instruction << std::dec
                  << " steps=" << waiting.steps_executed << '\n';
    }
    check(waiting.status == RunStatus::waiting_for_input,
          "guest HID event wait suspends for new input");
    const std::uint32_t suspended_pc = guest.kernel.visible_state().program_counter;
    const RunResult still_waiting = guest.run(100000);
    check(still_waiting.status == RunStatus::waiting_for_input &&
              still_waiting.steps_executed == 0 &&
              guest.kernel.visible_state().program_counter == suspended_pc,
          "repeated runs preserve a guest suspended on HID input");
    check(guest.data(result + 8U) == aurora::make_ipc_header(5, 1, 2) &&
              guest.data(result + 0x0CU) == 0 && guest.data(result + 0x10U) == 0x10U &&
              guest.data(hid_handle) != 0,
          "srv:GetServiceHandle opens hid:USER with move-handle reply");
    check(guest.data(result + 0x14U) == aurora::make_ipc_header(0x0AU, 1U, 7U) &&
              guest.data(result + 0x18U) == 0 && guest.data(result + 0x1CU) == 0x14000000U,
          "HID:GetIPCHandles returns the expected result and descriptor");
    const std::uint32_t memory_handle = guest.data(result + 0x20U);
    const std::uint32_t pad0_handle = guest.data(result + 0x24U);
    const std::uint32_t pad1_handle = guest.data(result + 0x28U);
    check(memory_handle != 0 && pad0_handle != 0 && pad1_handle != 0 &&
              guest.data(result + 0x2CU) != 0 && guest.data(result + 0x30U) != 0 &&
              guest.data(result + 0x34U) != 0,
          "HID returns shared memory and five event handles");
    check(guest.data(result + 0x3CU) != 0 && guest.data(result + 0x40U) != 0 &&
              guest.data(result + 0x44U) == 0,
          "MapMemoryBlock rejects bad address and permissions then accepts a valid mapping");
    std::uint32_t initial_hid_word = 1U;
    check(guest.memory.read32(map_address, initial_hid_word).success && initial_hid_word == 0,
          "mapped HID shared memory is readable by the guest");
    check(!guest.memory.write32(map_address, 1U), "guest cannot write into the HID map");

    aurora::HidSharedMemory hid;
    aurora::HidInput input{};
    input.buttons = 1U;
    input.touching = true;
    input.touch_x = 123;
    input.touch_y = 45;
    hid.sample(input, 99U);
    check(guest.kernel.publish_hid(guest.memory, hid.image()),
          "publish HID sample updates mapped guest memory and event handles");
    check(guest.run(100000).status == RunStatus::process_exited,
          "guest waits on both HID events and unmaps the memory block");
    check(guest.data(wait0_result_offset) == 0 && guest.data(wait1_result_offset) == 0 &&
              guest.data(mapped_pad_offset) == 1U &&
              guest.data(mapped_touch_offset) == 0x002D007BU,
          "PAD events wake and mapped HID memory exposes the published sample");
    std::uint32_t unmapped = 0;
    check(guest.data(result + 0x48U) == 0 &&
              !guest.memory.read32(map_address, unmapped),
          "UnmapMemoryBlock removes the guest mapping");
}

void test_wait_synchronization_n_wait_any() {
    constexpr std::uint32_t handles = 0x340U;
    Guest guest;
    guest.base();
    guest.event(0U);
    guest.mov(1, 0U);
    guest.svc(kCreateEvent);
    guest.str(1, kEvent + 4U);
    guest.ldr(0, kEvent);
    guest.str(0, handles);
    guest.ldr(0, kEvent + 4U);
    guest.str(0, handles + 4U);
    guest.ldr(0, kEvent + 4U);
    guest.svc(kSignalEvent);

    guest.mov(0, 0U);  // Timeout low.
    guest.word(1, kData + handles);
    guest.mov(2, 2U);
    guest.mov(3, 0U);  // wait-any
    guest.mov(4, 0U);
    guest.svc(kWaitAny);
    guest.copy(0, 1);  // The raw SVC returns the selected index in r1.
    guest.word(10, kData);
    guest.str(0, kResults);
    guest.svc(kExitProcess);

    check(guest.run().status == RunStatus::process_exited,
          "WaitSynchronizationN accepts a signaled handle in a guest handle array");
    check(guest.data(kResults) == 1U,
          "WaitSynchronizationN returns the original index of the signaled handle");

    Guest blocked;
    blocked.base();
    blocked.event(0U);
    blocked.mov(1, 0U);
    blocked.svc(kCreateEvent);
    blocked.str(1, kEvent + 4U);
    blocked.ldr(0, kEvent);
    blocked.str(0, handles);
    blocked.ldr(0, kEvent + 4U);
    blocked.str(0, handles + 4U);
    blocked.create(0x3FU, kThreadA);
    blocked.mvn(0, 0U);
    blocked.word(1, kData + handles);
    blocked.mov(2, 2U);
    blocked.mov(3, 0U);
    blocked.mvn(4, 0U);
    blocked.svc(kWaitAny);
    blocked.copy(0, 1);
    blocked.str(0, kResults);
    blocked.svc(kExitProcess);
    blocked.at(kThreadA);
    blocked.base();
    blocked.ldr(0, kEvent + 4U);
    blocked.svc(kSignalEvent);
    blocked.svc(kExitThread);

    check(blocked.run().status == RunStatus::process_exited &&
              blocked.data(kResults) == 1U,
          "WaitSynchronizationN wakes on the highest-priority signaled waiter");
}

void test_mutex_handoff_to_waiting_thread() {
    Guest guest;
    guest.base();
    guest.mov(1, 1U);  // CreateMutex(initially_locked = true).
    guest.svc(kCreateMutex);
    guest.str(1, kHandle);
    guest.create(0x20U, kThreadA);
    guest.ldr(0, kHandle);
    guest.svc(kReleaseMutex);
    guest.str(0, kResults + 4U);
    guest.svc(kExitProcess);

    guest.at(kThreadA);
    guest.base();
    guest.ldr(0, kHandle);
    guest.mvn(2, 0U);
    guest.mvn(3, 0U);
    guest.svc(kWait);
    guest.str(0, kResults);
    guest.ldr(0, kHandle);
    guest.svc(kReleaseMutex);
    guest.str(0, kResults + 8U);
    guest.svc(kExitThread);

    check(guest.run().status == RunStatus::process_exited,
          "a thread blocks on an initially locked mutex and is handed ownership");
    check(guest.data(kResults) == 0 && guest.data(kResults + 4U) == 0 &&
              guest.data(kResults + 8U) == 0,
          "mutex wait, owner release, and waiter release all succeed");
}

void test_apt_lock_shared_between_sessions() {
    constexpr std::uint32_t second_session = 0x314U;
    constexpr std::uint32_t second_lock = 0x318U;
    Guest guest;
    const char srv_name[] = "srv:";
    for (std::size_t i = 0; i < sizeof(srv_name); ++i) {
        check(guest.memory.write8(kData + 0x80U + static_cast<std::uint32_t>(i),
                                  static_cast<std::uint8_t>(srv_name[i])).success,
              "write SRV name for shared APT lock test");
    }
    guest.word(1, kData + 0x80U);
    guest.svc(kConnectToPort);
    guest.word(10, kData);
    guest.str(1, kSrvHandle);

    for (const auto session : {kAptHandle, second_session}) {
        guest.write_ipc_word(0, aurora::make_ipc_header(5, 4, 0));
        guest.write_ipc_word(1, 0x3A545041U);  // APT:U
        guest.write_ipc_word(2, 0x55U);
        guest.write_ipc_word(3, 5U);
        guest.write_ipc_word(4, 0U);
        guest.send_ipc(kSrvHandle);
        guest.save_ipc_word(3, session);
    }
    for (const auto pair : {std::pair{kAptHandle, kAptLockHandle},
                            std::pair{second_session, second_lock}}) {
        guest.write_ipc_word(0, aurora::make_ipc_header(1, 1, 0));
        guest.write_ipc_word(1, 0U);
        guest.send_ipc(pair.first);
        guest.save_ipc_word(5, pair.second);
    }

    guest.base();
    guest.wait(0, kAptLockHandle);
    guest.str(0, kResults);
    guest.create(0x20U, kThreadC);  // Higher priority: it blocks before main resumes.
    guest.print('M');
    guest.ldr(0, kAptLockHandle);
    guest.svc(kReleaseMutex);
    guest.str(0, kResults + 4U);
    guest.svc(kExitProcess);

    guest.at(kThreadC);
    guest.base();
    guest.print('B');
    guest.wait(-1, second_lock);
    guest.str(0, kResults + 8U);
    guest.print('A');
    guest.ldr(0, second_lock);
    guest.svc(kReleaseMutex);
    guest.str(0, kResults + 12U);
    guest.svc(kExitThread);

    check(guest.run().status == RunStatus::process_exited,
          "shared APT lock contention exits cleanly");
    check(guest.data(kAptHandle) != 0 && guest.data(second_session) != 0 &&
              guest.data(kAptHandle) != guest.data(second_session) &&
              guest.data(kAptLockHandle) != 0 && guest.data(second_lock) != 0 &&
              guest.data(kAptLockHandle) != guest.data(second_lock),
          "separate APT sessions return distinct lock handles");
    check(guest.printed() == "BMA" && guest.data(kResults) == 0 &&
              guest.data(kResults + 4U) == 0 && guest.data(kResults + 8U) == 0 &&
              guest.data(kResults + 12U) == 0,
          "distinct APT lock handles contend and transfer ownership between threads");
}

void test_budget_splitting() {
    Guest whole;
    Guest split;
    for (Guest* guest : {&whole, &split}) {
        guest->base();
        guest->event(0);
        guest->create(0x20, kThreadA);
        guest->create(0x30, kThreadB);
        guest->sleep(200);
        guest->event_call(kSignalEvent);
        guest->wait(-1);  // Consumed by A, so only B can release this.
        guest->svc(kGetTick);
        guest->str(0, kResults + 4);
        guest->svc(kExitProcess);
        guest->at(kThreadA);
        guest->base();
        guest->wait(10);
        guest->wait(102400);
        guest->str(0, kResults);
        guest->print('A');
        guest->svc(kExitThread);
        guest->at(kThreadB);
        guest->base();
        guest->sleep(0);
        guest->print('B');
        guest->sleep(255);
        guest->event_call(kSignalEvent);
        guest->svc(kExitThread);
    }

    std::size_t whole_steps = 0;
    RunResult last{};
    do {
        last = whole.run(1000);
        whole_steps += last.steps_executed;
    } while (last.status == RunStatus::step_limit_reached);
    std::size_t split_steps = 0;
    RunResult step{};
    do {
        step = split.run(1);
        split_steps += step.steps_executed;
    } while (step.status == RunStatus::step_limit_reached);

    check(last.status == RunStatus::process_exited && step.status == last.status &&
              step.address == last.address && split_steps == whole_steps,
          "budget does not change the result");
    check(whole.kernel.current_tick() == split.kernel.current_tick() &&
              whole.kernel.current_tick() > whole_steps &&
              whole.kernel.debug_output() == split.kernel.debug_output() &&
              whole.printed() == "BA" &&
              whole.data(kResults + 4) == split.data(kResults + 4) &&
              whole.kernel.visible_state().registers ==
                  split.kernel.visible_state().registers,
          "budget does not change time or guest state");
}

}  // namespace

int main() {
    test_scheduler_stops_at_each_deadline();
    test_main_thread_and_priority();
    test_oneshot_preempts_one_waiter();
    test_sticky_and_clear();
    test_zero_timeout_poll();
    test_signal_and_timeout_on_the_same_tick();
    test_close_during_wait();
    test_wait_on_threads();
    test_invalid_handles();
    test_deadlock();
    test_sleep_yield_and_time();
    test_thread_and_handle_limits();
    test_debug_output();
    test_stop_statuses();
    test_thread_local_storage();
    test_control_memory();
    test_thread_priority_query();
    test_resource_limits();
    test_address_arbiter();
    test_srv_and_apt_ipc_startup_commands();
    test_apt_rejects_unmapped_utility_input();
    test_hid_service_maps_memory_and_signals_events();
    test_wait_synchronization_n_wait_any();
    test_mutex_handoff_to_waiting_thread();
    test_apt_lock_shared_between_sessions();
    test_budget_splitting();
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
