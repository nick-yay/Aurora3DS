#include <aurora/kernel_objects.hpp>

#include <algorithm>
#include <limits>

namespace aurora {

KernelObjectTable::KernelObjectTable(std::size_t handle_capacity,
                                     std::size_t object_capacity)
    : handles_(std::min(handle_capacity, std::size_t{max_handle_capacity})),
      objects_(object_capacity) {}

const KernelObjectTable::Object& KernelObjectTable::object(
    KernelObjectId id) const noexcept {
    return objects_[id - 1U];
}

KernelObjectTable::Object& KernelObjectTable::object(KernelObjectId id) noexcept {
    return objects_[id - 1U];
}

KernelObjectResult KernelObjectTable::allocate(KernelObjectType type,
                                               bool manual_reset, bool signaled,
                                               KernelObjectId& out) noexcept {
    for (std::size_t index = 0; index < objects_.size(); ++index) {
        if (objects_[index].references == 0) {
            objects_[index] = Object{1, type, manual_reset, signaled};
            ++live_count_;
            out = static_cast<KernelObjectId>(index + 1U);
            return {};
        }
    }
    return {KernelObjectStatus::capacity_exceeded};
}

KernelObjectResult KernelObjectTable::create_event(bool manual_reset,
                                                   bool initially_signaled,
                                                   KernelHandle& out) noexcept {
    return allocate_with_handle(KernelObjectType::event, manual_reset,
                                initially_signaled, out);
}

KernelObjectResult KernelObjectTable::create_mutex(bool initially_locked,
                                                   std::uint64_t owner,
                                                   KernelHandle& out) noexcept {
    if (initially_locked && owner == 0) {
        return {KernelObjectStatus::invalid_owner};
    }
    const KernelObjectResult created =
        allocate_with_handle(KernelObjectType::mutex, false, false, out);
    if (!created || !initially_locked) {
        return created;
    }
    KernelObjectId id = 0;
    if (!lookup(out, id)) {
        return {KernelObjectStatus::invalid_handle};
    }
    Object& target = object(id);
    target.mutex_owner = owner;
    target.mutex_lock_count = 1;
    retain(id);  // The lock keeps the object alive if its handle is closed.
    return {};
}

KernelObjectResult KernelObjectTable::create_stateless(KernelObjectType type,
                                                       KernelHandle& out) noexcept {
    return allocate_with_handle(type, false, false, out);
}

KernelObjectResult KernelObjectTable::allocate_with_handle(KernelObjectType type,
                                                           bool manual_reset,
                                                           bool signaled,
                                                           KernelHandle& out) noexcept {
    KernelObjectId id = 0;
    KernelObjectResult result = allocate(type, manual_reset, signaled, id);
    if (!result) {
        return result;
    }
    result = open_handle(id, out);
    release(id);
    return result;
}

KernelObjectResult KernelObjectTable::create_thread(KernelObjectId& out) noexcept {
    return allocate(KernelObjectType::thread, true, false, out);
}

KernelObjectResult KernelObjectTable::open_handle(KernelObjectId id,
                                                  KernelHandle& out) noexcept {
    for (std::size_t index = 0; index < handles_.size(); ++index) {
        HandleSlot& slot = handles_[index];
        if (slot.object == 0) {
            slot.object = id;
            retain(id);
            out.value = (static_cast<std::uint32_t>(slot.generation) << 16U) |
                        static_cast<std::uint32_t>(index + 1U);
            return {};
        }
    }
    return {KernelObjectStatus::capacity_exceeded};
}

KernelObjectResult KernelObjectTable::lookup(KernelHandle handle,
                                             KernelObjectId& out) const noexcept {
    const std::uint32_t encoded_slot = handle.value & 0xFFFFU;
    if (encoded_slot == 0 || encoded_slot > handles_.size()) {
        return {KernelObjectStatus::invalid_handle};
    }
    const HandleSlot& slot = handles_[encoded_slot - 1U];
    if (slot.object == 0 || slot.generation != handle.value >> 16U) {
        return {KernelObjectStatus::invalid_handle};
    }
    out = slot.object;
    return {};
}

KernelObjectResult KernelObjectTable::find_event(KernelHandle handle,
                                                 KernelObjectId& out) const noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = lookup(handle, id);
    if (!found) {
        return found;
    }
    if (object(id).type != KernelObjectType::event) {
        return {KernelObjectStatus::wrong_type};
    }
    out = id;
    return {};
}

KernelObjectResult KernelObjectTable::signal_event(KernelHandle handle) noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = find_event(handle, id);
    if (found) {
        set_signaled(id, true);
    }
    return found;
}

KernelObjectResult KernelObjectTable::reset_event(KernelHandle handle) noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = find_event(handle, id);
    if (found) {
        set_signaled(id, false);
    }
    return found;
}

bool KernelObjectTable::try_acquire_mutex(KernelObjectId id,
                                          std::uint64_t owner) noexcept {
    if (id == 0 || id > objects_.size() || owner == 0) {
        return false;
    }
    Object& target = object(id);
    if (target.references == 0 || target.type != KernelObjectType::mutex) {
        return false;
    }
    if (target.mutex_owner == owner) {
        if (target.mutex_lock_count == std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }
        ++target.mutex_lock_count;
        return true;
    }
    if (target.mutex_owner != 0) {
        return false;
    }
    target.mutex_owner = owner;
    target.mutex_lock_count = 1;
    retain(id);  // Keep a locked mutex alive after the last handle closes.
    return true;
}

KernelObjectResult KernelObjectTable::release_mutex(KernelObjectId id,
                                                    std::uint64_t owner,
                                                    bool& became_unlocked) noexcept {
    became_unlocked = false;
    if (id == 0 || id > objects_.size() || object(id).references == 0) {
        return {KernelObjectStatus::invalid_handle};
    }
    Object& target = object(id);
    if (target.type != KernelObjectType::mutex) {
        return {KernelObjectStatus::wrong_type};
    }
    if (owner == 0 || target.mutex_owner != owner || target.mutex_lock_count == 0) {
        return {KernelObjectStatus::invalid_owner};
    }
    if (--target.mutex_lock_count == 0) {
        target.mutex_owner = 0;
        became_unlocked = true;
        release(id);  // Release the reference taken by the first acquisition.
    }
    return {};
}

KernelObjectResult KernelObjectTable::abandon_mutex(KernelObjectId id,
                                                    std::uint64_t owner) noexcept {
    if (id == 0 || id > objects_.size() || object(id).references == 0) {
        return {KernelObjectStatus::invalid_handle};
    }
    Object& target = object(id);
    if (target.type != KernelObjectType::mutex) {
        return {KernelObjectStatus::wrong_type};
    }
    if (owner == 0 || target.mutex_owner != owner || target.mutex_lock_count == 0) {
        return {KernelObjectStatus::invalid_owner};
    }
    target.mutex_owner = 0;
    target.mutex_lock_count = 0;
    release(id);
    return {};
}

bool KernelObjectTable::mutex_owned_by(KernelObjectId id,
                                       std::uint64_t owner) const noexcept {
    if (id == 0 || id > objects_.size() || owner == 0) {
        return false;
    }
    const Object& target = object(id);
    return target.references != 0 && target.type == KernelObjectType::mutex &&
           target.mutex_owner == owner && target.mutex_lock_count != 0;
}

std::size_t KernelObjectTable::object_capacity() const noexcept {
    return objects_.size();
}

KernelEventWaitResult KernelObjectTable::try_wait_event(KernelHandle handle) noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = find_event(handle, id);
    if (!found) {
        return {found.status, false};
    }
    return {KernelObjectStatus::success, try_acquire(id)};
}

KernelObjectResult KernelObjectTable::type_of(KernelHandle handle,
                                              KernelObjectType& out) const noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = lookup(handle, id);
    if (found) {
        out = object(id).type;
    }
    return found;
}

KernelObjectResult KernelObjectTable::close(KernelHandle handle) noexcept {
    KernelObjectId id = 0;
    const KernelObjectResult found = lookup(handle, id);
    if (!found) {
        return found;
    }
    HandleSlot& slot = handles_[(handle.value & 0xFFFFU) - 1U];
    slot.object = 0;
    if (++slot.generation == 0) {
        slot.generation = 1;
    }
    release(id);
    return {};
}

void KernelObjectTable::retain(KernelObjectId id) noexcept {
    ++object(id).references;
}

void KernelObjectTable::release(KernelObjectId id) noexcept {
    if (--object(id).references == 0) {
        --live_count_;
    }
}

bool KernelObjectTable::try_acquire(KernelObjectId id) noexcept {
    Object& target = object(id);
    const bool signaled = target.signaled;
    if (signaled && !target.manual_reset) {
        target.signaled = false;
    }
    return signaled;
}

void KernelObjectTable::set_signaled(KernelObjectId id, bool signaled) noexcept {
    object(id).signaled = signaled;
}

bool KernelObjectTable::is_oneshot(KernelObjectId id) const noexcept {
    return !object(id).manual_reset;
}

void KernelObjectTable::clear() noexcept {
    std::fill(handles_.begin(), handles_.end(), HandleSlot{});
    std::fill(objects_.begin(), objects_.end(), Object{});
    live_count_ = 0;
}

std::size_t KernelObjectTable::live_count() const noexcept {
    return live_count_;
}

}  // namespace aurora
