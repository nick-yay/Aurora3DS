#include <aurora/scheduler.hpp>

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

namespace aurora {

bool Scheduler::split_id(ThreadId id, std::uint32_t& slot_index,
                         std::uint32_t& generation) noexcept {
    const auto encoded_slot = static_cast<std::uint32_t>(id);
    const auto encoded_generation = static_cast<std::uint32_t>(id >> 32U);
    if (encoded_slot == 0 || encoded_generation == 0) {
        return false;
    }
    slot_index = encoded_slot - 1U;
    generation = encoded_generation;
    return true;
}

SchedulerStatus Scheduler::find_live(ThreadId id, Slot*& slot) noexcept {
    slot = nullptr;
    std::uint32_t slot_index = 0;
    std::uint32_t generation = 0;
    if (!split_id(id, slot_index, generation) || slot_index >= slots_.size()) {
        return SchedulerStatus::invalid_thread;
    }
    Slot& candidate = slots_[slot_index];
    if (!candidate.allocated || candidate.generation != generation) {
        return SchedulerStatus::invalid_thread;
    }
    slot = &candidate;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::find_live(ThreadId id, const Slot*& slot) const noexcept {
    slot = nullptr;
    std::uint32_t slot_index = 0;
    std::uint32_t generation = 0;
    if (!split_id(id, slot_index, generation) || slot_index >= slots_.size()) {
        return SchedulerStatus::invalid_thread;
    }
    const Slot& candidate = slots_[slot_index];
    if (!candidate.allocated || candidate.generation != generation) {
        return SchedulerStatus::invalid_thread;
    }
    slot = &candidate;
    return SchedulerStatus::success;
}

bool Scheduler::has_ready_sequence() const noexcept {
    return !ready_sequence_exhausted_;
}

std::uint64_t Scheduler::take_ready_sequence() noexcept {
    const std::uint64_t result = next_ready_sequence_;
    if (next_ready_sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        ready_sequence_exhausted_ = true;
    } else {
        ++next_ready_sequence_;
    }
    return result;
}

bool Scheduler::reserve(std::size_t threads) noexcept {
    try {
        slots_.reserve(threads);
        due_slots_.reserve(threads);
    } catch (const std::bad_alloc&) {
        return false;
    } catch (const std::length_error&) {
        return false;
    }
    return true;
}

void Scheduler::clear() noexcept {
    slots_.clear();
    due_slots_.clear();
    current_tick_ = 0;
    next_ready_sequence_ = 1;
    ready_sequence_exhausted_ = false;
}

std::optional<std::uint64_t> Scheduler::next_deadline() const noexcept {
    std::optional<std::uint64_t> earliest;
    for (const Slot& slot : slots_) {
        if (slot.allocated && slot.thread.state == ThreadState::sleeping &&
            (!earliest || slot.thread.wake_deadline < *earliest)) {
            earliest = slot.thread.wake_deadline;
        }
    }
    return earliest;
}

SchedulerStatus Scheduler::advance_toward(std::uint64_t limit,
                                          std::vector<ThreadId>& expired) {
    expired.clear();
    if (limit < current_tick_) {
        return SchedulerStatus::time_reversal;
    }
    try {
        expired.reserve(slots_.size());
    } catch (const std::bad_alloc&) {
        return SchedulerStatus::allocation_failure;
    } catch (const std::length_error&) {
        return SchedulerStatus::allocation_failure;
    }

    const std::optional<std::uint64_t> deadline = next_deadline();
    const SchedulerStatus advanced =
        advance_to(deadline && *deadline < limit ? *deadline : limit);
    if (advanced != SchedulerStatus::success) {
        return advanced;
    }
    for (const std::uint32_t index : due_slots_) {
        expired.push_back(
            (static_cast<ThreadId>(slots_[index].generation) << 32U) | (index + 1U));
    }
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::create_thread(std::uint32_t priority, ThreadId& id) {
    if (!has_ready_sequence()) {
        return SchedulerStatus::sequence_exhausted;
    }

    std::size_t slot_index = slots_.size();
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (!slots_[index].allocated && !slots_[index].retired) {
            slot_index = index;
            break;
        }
    }

    if (slot_index == slots_.size()) {
        if (slots_.size() >= std::numeric_limits<std::uint32_t>::max()) {
            return SchedulerStatus::identifier_exhausted;
        }
        try {
            slots_.emplace_back();
        } catch (const std::bad_alloc&) {
            return SchedulerStatus::allocation_failure;
        } catch (const std::length_error&) {
            return SchedulerStatus::identifier_exhausted;
        }
    }

    Slot& slot = slots_[slot_index];
    slot.allocated = true;
    slot.thread = ThreadRecord{ThreadState::runnable, priority,
                               take_ready_sequence(), 0};
    const auto encoded_slot = static_cast<std::uint32_t>(slot_index) + 1U;
    id = (static_cast<ThreadId>(slot.generation) << 32U) | encoded_slot;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::exit_thread(ThreadId id) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }

    slot->thread.state = ThreadState::dead;
    slot->dead_generation = slot->generation;
    slot->allocated = false;
    if (slot->generation == std::numeric_limits<std::uint32_t>::max()) {
        slot->retired = true;
    } else {
        ++slot->generation;
    }
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::set_priority(ThreadId id,
                                        std::uint32_t priority) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    slot->thread.priority = priority;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::block(ThreadId id) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    if (slot->thread.state != ThreadState::runnable) {
        return SchedulerStatus::invalid_transition;
    }
    slot->thread.state = ThreadState::blocked;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::make_runnable(Slot& slot) noexcept {
    if (!has_ready_sequence()) {
        return SchedulerStatus::sequence_exhausted;
    }
    slot.thread.ready_sequence = take_ready_sequence();
    slot.thread.wake_deadline = 0;
    slot.thread.state = ThreadState::runnable;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::wake(ThreadId id) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    if (slot->thread.state != ThreadState::blocked) {
        return SchedulerStatus::invalid_transition;
    }
    return make_runnable(*slot);
}

SchedulerStatus Scheduler::cancel_wait(ThreadId id) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    if (slot->thread.state != ThreadState::blocked &&
        slot->thread.state != ThreadState::sleeping) {
        return SchedulerStatus::invalid_transition;
    }
    return make_runnable(*slot);
}

SchedulerStatus Scheduler::sleep_for(ThreadId id, std::uint64_t ticks) noexcept {
    if (ticks > std::numeric_limits<std::uint64_t>::max() - current_tick_) {
        return SchedulerStatus::clock_overflow;
    }
    return sleep_until(id, current_tick_ + ticks);
}

SchedulerStatus Scheduler::sleep_until(ThreadId id,
                                       std::uint64_t deadline) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    if (slot->thread.state != ThreadState::runnable) {
        return SchedulerStatus::invalid_transition;
    }
    if (deadline <= current_tick_) {
        return SchedulerStatus::success;
    }
    slot->thread.state = ThreadState::sleeping;
    slot->thread.wake_deadline = deadline;
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::yield(ThreadId id) noexcept {
    Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    if (slot->thread.state != ThreadState::runnable) {
        return SchedulerStatus::invalid_transition;
    }
    if (!has_ready_sequence()) {
        return SchedulerStatus::sequence_exhausted;
    }
    slot->thread.ready_sequence = take_ready_sequence();
    return SchedulerStatus::success;
}

std::optional<ThreadId> Scheduler::choose_next() const noexcept {
    std::optional<ThreadId> selected;
    const Slot* selected_slot = nullptr;

    for (std::size_t index = 0; index < slots_.size(); ++index) {
        const Slot& candidate = slots_[index];
        if (!candidate.allocated || candidate.thread.state != ThreadState::runnable) {
            continue;
        }

        const auto encoded_slot = static_cast<std::uint32_t>(index) + 1U;
        const ThreadId candidate_id =
            (static_cast<ThreadId>(candidate.generation) << 32U) | encoded_slot;
        const bool precedes = selected_slot == nullptr ||
            candidate.thread.priority < selected_slot->thread.priority ||
            (candidate.thread.priority == selected_slot->thread.priority &&
             (candidate.thread.ready_sequence <
                  selected_slot->thread.ready_sequence ||
              (candidate.thread.ready_sequence ==
                   selected_slot->thread.ready_sequence &&
               candidate_id < *selected)));
        if (precedes) {
            selected = candidate_id;
            selected_slot = &candidate;
        }
    }
    return selected;
}

SchedulerStatus Scheduler::advance_by(std::uint64_t ticks) {
    if (ticks > std::numeric_limits<std::uint64_t>::max() - current_tick_) {
        return SchedulerStatus::clock_overflow;
    }
    const std::uint64_t new_tick = current_tick_ + ticks;

    std::size_t due_count = 0;
    for (const Slot& slot : slots_) {
        if (slot.allocated && slot.thread.state == ThreadState::sleeping &&
            slot.thread.wake_deadline <= new_tick) {
            ++due_count;
        }
    }
    if (due_count != 0) {
        if (!has_ready_sequence()) {
            return SchedulerStatus::sequence_exhausted;
        }
        const std::uint64_t available_sequences =
            std::numeric_limits<std::uint64_t>::max() - next_ready_sequence_ + 1U;
        if (due_count > available_sequences) {
            return SchedulerStatus::sequence_exhausted;
        }
    }

    due_slots_.clear();
    try {
        due_slots_.reserve(due_count);
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            const Slot& slot = slots_[index];
            if (slot.allocated && slot.thread.state == ThreadState::sleeping &&
                slot.thread.wake_deadline <= new_tick) {
                due_slots_.push_back(static_cast<std::uint32_t>(index));
            }
        }
    } catch (const std::bad_alloc&) {
        return SchedulerStatus::allocation_failure;
    } catch (const std::length_error&) {
        return SchedulerStatus::allocation_failure;
    }

    std::sort(due_slots_.begin(), due_slots_.end(), [this](std::uint32_t left,
                                                           std::uint32_t right) {
        const Slot& left_slot = slots_[left];
        const Slot& right_slot = slots_[right];
        if (left_slot.thread.wake_deadline != right_slot.thread.wake_deadline) {
            return left_slot.thread.wake_deadline < right_slot.thread.wake_deadline;
        }
        return left < right;
    });

    current_tick_ = new_tick;
    for (const std::uint32_t index : due_slots_) {
        Slot& slot = slots_[index];
        slot.thread.ready_sequence = take_ready_sequence();
        slot.thread.wake_deadline = 0;
        slot.thread.state = ThreadState::runnable;
    }
    return SchedulerStatus::success;
}

SchedulerStatus Scheduler::advance_to(std::uint64_t tick) {
    if (tick < current_tick_) {
        return SchedulerStatus::time_reversal;
    }
    return advance_by(tick - current_tick_);
}

SchedulerStatus Scheduler::state_of(ThreadId id, ThreadState& state) const noexcept {
    const Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found == SchedulerStatus::success) {
        state = slot->thread.state;
        return SchedulerStatus::success;
    }

    std::uint32_t slot_index = 0;
    std::uint32_t generation = 0;
    if (split_id(id, slot_index, generation) && slot_index < slots_.size() &&
        slots_[slot_index].dead_generation == generation) {
        state = ThreadState::dead;
        return SchedulerStatus::success;
    }
    return SchedulerStatus::invalid_thread;
}

SchedulerStatus Scheduler::priority_of(ThreadId id,
                                       std::uint32_t& priority) const noexcept {
    const Slot* slot = nullptr;
    const SchedulerStatus found = find_live(id, slot);
    if (found != SchedulerStatus::success) {
        return found;
    }
    priority = slot->thread.priority;
    return SchedulerStatus::success;
}

std::uint64_t Scheduler::current_tick() const noexcept {
    return current_tick_;
}

std::size_t Scheduler::runnable_count() const noexcept {
    std::size_t count = 0;
    for (const Slot& slot : slots_) {
        if (slot.allocated && slot.thread.state == ThreadState::runnable) {
            ++count;
        }
    }
    return count;
}

}  // namespace aurora

