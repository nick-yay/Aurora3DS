#include <aurora/kernel_objects.hpp>

#include <limits>
#include <new>
#include <stdexcept>

namespace aurora {

KernelObjectResult KernelObjectTable::success() noexcept {
    return {KernelObjectStatus::success};
}

KernelObjectResult KernelObjectTable::failure(KernelObjectStatus status) noexcept {
    return {status};
}

bool KernelObjectTable::decode(KernelHandle handle, std::size_t& index,
                               std::uint32_t& generation) const noexcept {
    if (!handle) {
        return false;
    }

    const std::uint32_t encoded_index =
        static_cast<std::uint32_t>(handle.value & 0xFFFFFFFFULL);
    generation = static_cast<std::uint32_t>(handle.value >> 32U);
    if (encoded_index == 0 || generation == 0) {
        return false;
    }

    index = static_cast<std::size_t>(encoded_index - 1U);
    return index < slots_.size();
}

KernelObjectResult KernelObjectTable::find(KernelHandle handle,
                                           KernelObjectType expected,
                                           Slot*& slot) noexcept {
    std::size_t index = 0;
    std::uint32_t generation = 0;
    if (!decode(handle, index, generation)) {
        return failure(KernelObjectStatus::invalid_handle);
    }

    Slot& candidate = slots_[index];
    if (!candidate.occupied || candidate.generation != generation) {
        return failure(KernelObjectStatus::invalid_handle);
    }
    if (candidate.type != expected) {
        return failure(KernelObjectStatus::wrong_type);
    }

    slot = &candidate;
    return success();
}

KernelObjectResult KernelObjectTable::find(KernelHandle handle,
                                           KernelObjectType expected,
                                           const Slot*& slot) const noexcept {
    std::size_t index = 0;
    std::uint32_t generation = 0;
    if (!decode(handle, index, generation)) {
        return failure(KernelObjectStatus::invalid_handle);
    }

    const Slot& candidate = slots_[index];
    if (!candidate.occupied || candidate.generation != generation) {
        return failure(KernelObjectStatus::invalid_handle);
    }
    if (candidate.type != expected) {
        return failure(KernelObjectStatus::wrong_type);
    }

    slot = &candidate;
    return success();
}

KernelObjectResult KernelObjectTable::create_event(bool manual_reset,
                                                   bool initially_signaled,
                                                   KernelHandle& out) noexcept {
    std::size_t index = 0;
    for (; index < slots_.size(); ++index) {
        if (!slots_[index].occupied && !slots_[index].retired) {
            Slot& slot = slots_[index];
            slot.type = KernelObjectType::event;
            slot.occupied = true;
            slot.event_manual_reset = manual_reset;
            slot.event_signaled = initially_signaled;
            ++live_count_;

            const std::uint64_t low = static_cast<std::uint64_t>(index + 1U);
            out.value = (static_cast<std::uint64_t>(slot.generation) << 32U) | low;
            return success();
        }
    }

    if (slots_.size() >=
        static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        return failure(KernelObjectStatus::capacity_exceeded);
    }

    try {
        slots_.emplace_back();
    } catch (const std::bad_alloc&) {
        return failure(KernelObjectStatus::allocation_failure);
    } catch (const std::length_error&) {
        return failure(KernelObjectStatus::capacity_exceeded);
    }

    Slot& slot = slots_.back();
    slot.type = KernelObjectType::event;
    slot.occupied = true;
    slot.event_manual_reset = manual_reset;
    slot.event_signaled = initially_signaled;
    ++live_count_;

    const std::uint64_t low = static_cast<std::uint64_t>(slots_.size());
    out.value = (static_cast<std::uint64_t>(slot.generation) << 32U) | low;
    return success();
}

KernelObjectResult KernelObjectTable::signal_event(KernelHandle handle) noexcept {
    Slot* slot = nullptr;
    const KernelObjectResult found = find(handle, KernelObjectType::event, slot);
    if (!found) {
        return found;
    }
    slot->event_signaled = true;
    return success();
}

KernelObjectResult KernelObjectTable::reset_event(KernelHandle handle) noexcept {
    Slot* slot = nullptr;
    const KernelObjectResult found = find(handle, KernelObjectType::event, slot);
    if (!found) {
        return found;
    }
    slot->event_signaled = false;
    return success();
}

KernelEventWaitResult KernelObjectTable::try_wait_event(KernelHandle handle) noexcept {
    Slot* slot = nullptr;
    const KernelObjectResult found = find(handle, KernelObjectType::event, slot);
    if (!found) {
        return {found.status, false};
    }

    const bool signaled = slot->event_signaled;
    if (signaled && !slot->event_manual_reset) {
        slot->event_signaled = false;
    }
    return {KernelObjectStatus::success, signaled};
}

KernelObjectResult KernelObjectTable::type_of(KernelHandle handle,
                                              KernelObjectType& out) const noexcept {
    std::size_t index = 0;
    std::uint32_t generation = 0;
    if (!decode(handle, index, generation)) {
        return failure(KernelObjectStatus::invalid_handle);
    }

    const Slot& slot = slots_[index];
    if (!slot.occupied || slot.generation != generation) {
        return failure(KernelObjectStatus::invalid_handle);
    }
    out = slot.type;
    return success();
}

KernelObjectResult KernelObjectTable::close(KernelHandle handle) noexcept {
    std::size_t index = 0;
    std::uint32_t generation = 0;
    if (!decode(handle, index, generation)) {
        return failure(KernelObjectStatus::invalid_handle);
    }

    Slot& slot = slots_[index];
    if (!slot.occupied || slot.generation != generation) {
        return failure(KernelObjectStatus::invalid_handle);
    }

    slot.occupied = false;
    slot.event_manual_reset = false;
    slot.event_signaled = false;
    if (slot.generation == std::numeric_limits<std::uint32_t>::max()) {
        slot.retired = true;
    } else {
        ++slot.generation;
    }
    --live_count_;
    return success();
}

std::size_t KernelObjectTable::live_count() const noexcept {
    return live_count_;
}

}  // namespace aurora

