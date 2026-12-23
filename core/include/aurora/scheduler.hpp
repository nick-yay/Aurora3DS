#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace aurora {

// A generation-tagged identifier. The low 32 bits encode slot + 1 and the
// high 32 bits encode the slot generation; zero is never a valid identifier.
using ThreadId = std::uint64_t;

enum class ThreadState : std::uint8_t {
    runnable,
    blocked,
    sleeping,
    dead,
};

enum class SchedulerStatus : std::uint8_t {
    success,
    invalid_thread,
    invalid_transition,
    time_reversal,
    clock_overflow,
    identifier_exhausted,
    sequence_exhausted,
    allocation_failure,
};

// Deterministic single-owner scheduler foundation. Priorities use the common
// kernel convention that a lower numeric value runs first. Equal-priority
// threads run in ready-sequence order. This class does not create host threads.
class Scheduler final {
public:
    Scheduler() = default;

    // Preallocates room for `threads` live threads, so that creating and waking
    // up to that many never allocates. Returns false on allocation failure.
    bool reserve(std::size_t threads) noexcept;
    // Discards every thread and rewinds the clock, keeping reserved storage.
    void clear() noexcept;

    // New threads begin runnable. `id` is unchanged on failure.
    SchedulerStatus create_thread(std::uint32_t priority, ThreadId& id);
    SchedulerStatus exit_thread(ThreadId id) noexcept;
    SchedulerStatus set_priority(ThreadId id, std::uint32_t priority) noexcept;

    SchedulerStatus block(ThreadId id) noexcept;
    SchedulerStatus wake(ThreadId id) noexcept;
    SchedulerStatus cancel_wait(ThreadId id) noexcept;
    SchedulerStatus sleep_for(ThreadId id, std::uint64_t ticks) noexcept;
    SchedulerStatus sleep_until(ThreadId id, std::uint64_t deadline) noexcept;

    // Yield moves a runnable thread behind already-ready threads of the same
    // priority. Selection itself is read-only; the caller changes state or
    // yields the selected thread when its execution slice ends.
    SchedulerStatus yield(ThreadId id) noexcept;
    std::optional<ThreadId> choose_next() const noexcept;

    // Virtual time is monotonic. Advancing wakes all due sleepers atomically;
    // an overflow or sequence exhaustion leaves both time and thread states
    // unchanged.
    SchedulerStatus advance_by(std::uint64_t ticks);
    SchedulerStatus advance_to(std::uint64_t tick);
    // Advances toward `limit` but stops at the first deadline on the way.
    // `expired` receives the sleepers woken there, or is left empty.
    SchedulerStatus advance_toward(std::uint64_t limit,
                                   std::vector<ThreadId>& expired);
    // Earliest deadline among sleeping threads.
    std::optional<std::uint64_t> next_deadline() const noexcept;

    SchedulerStatus state_of(ThreadId id, ThreadState& state) const noexcept;
    SchedulerStatus priority_of(ThreadId id, std::uint32_t& priority) const noexcept;
    std::uint64_t current_tick() const noexcept;
    std::size_t runnable_count() const noexcept;

private:
    struct ThreadRecord {
        ThreadState state = ThreadState::dead;
        std::uint32_t priority = 0;
        std::uint64_t ready_sequence = 0;
        std::uint64_t wake_deadline = 0;
    };

    struct Slot {
        std::uint32_t generation = 1;
        std::uint32_t dead_generation = 0;
        bool allocated = false;
        bool retired = false;
        ThreadRecord thread{};
    };

    static bool split_id(ThreadId id, std::uint32_t& slot_index,
                         std::uint32_t& generation) noexcept;
    SchedulerStatus find_live(ThreadId id, Slot*& slot) noexcept;
    SchedulerStatus find_live(ThreadId id, const Slot*& slot) const noexcept;
    bool has_ready_sequence() const noexcept;
    std::uint64_t take_ready_sequence() noexcept;
    SchedulerStatus make_runnable(Slot& slot) noexcept;

    std::vector<Slot> slots_;
    std::vector<std::uint32_t> due_slots_;  // Woken by the last advance.
    std::uint64_t current_tick_ = 0;
    std::uint64_t next_ready_sequence_ = 1;
    bool ready_sequence_exhausted_ = false;
};

}  // namespace aurora

