#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace aurora {

// A 32-bit guest handle: a one-based handle slot in the low half and the
// slot's generation in the high half. Zero is never issued, a closed value is
// not issued again until its slot's generation wraps, and no value collides
// with the 0xFFFF8000 pseudo-handles.
struct KernelHandle {
    std::uint32_t value = 0;

    explicit operator bool() const noexcept { return value != 0; }
};

// Internal name of a reference-counted object. Zero means no object.
using KernelObjectId = std::uint32_t;

enum class KernelObjectType : std::uint8_t {
    event = 1,
    thread = 2,
    address_arbiter = 3,
    resource_limit = 4,
    ipc_session = 5,
    mutex = 6,
    shared_memory = 7,
};

enum class KernelObjectStatus : std::uint8_t {
    success,
    invalid_handle,
    wrong_type,
    capacity_exceeded,
    invalid_owner,
};

struct KernelObjectResult {
    KernelObjectStatus status = KernelObjectStatus::success;

    explicit operator bool() const noexcept {
        return status == KernelObjectStatus::success;
    }
};

struct KernelEventWaitResult {
    KernelObjectStatus status = KernelObjectStatus::success;
    bool signaled = false;

    explicit operator bool() const noexcept {
        return status == KernelObjectStatus::success;
    }
};

// Session-owned handles and reference-counted objects for the HLE kernel.
// All storage is allocated by the constructor. Calls must be serialized by the
// session owner; this class does not use host waiters.
class KernelObjectTable final {
public:
    static constexpr std::size_t default_capacity = 256;
    static constexpr std::size_t max_handle_capacity = 0x7FFF;

    explicit KernelObjectTable(std::size_t handle_capacity = default_capacity,
                               std::size_t object_capacity = default_capacity);
    KernelObjectTable(const KernelObjectTable&) = delete;
    KernelObjectTable& operator=(const KernelObjectTable&) = delete;
    KernelObjectTable(KernelObjectTable&&) = delete;
    KernelObjectTable& operator=(KernelObjectTable&&) = delete;

    // The new event is referenced only by the returned handle.
    KernelObjectResult create_event(bool manual_reset, bool initially_signaled,
                                    KernelHandle& out) noexcept;
    // The creator becomes the owner only when the new mutex starts locked.
    // Owner zero is reserved for an unlocked mutex.
    KernelObjectResult create_mutex(bool initially_locked, std::uint64_t owner,
                                    KernelHandle& out) noexcept;
    // For objects without state of their own; referenced only by the handle.
    KernelObjectResult create_stateless(KernelObjectType type,
                                        KernelHandle& out) noexcept;
    // The new thread object holds one reference, owned by the running thread.
    // It is signaled (permanently) once that thread terminates.
    KernelObjectResult create_thread(KernelObjectId& out) noexcept;
    // Adds a handle, and therefore a reference, to a live object.
    KernelObjectResult open_handle(KernelObjectId id, KernelHandle& out) noexcept;

    KernelObjectResult signal_event(KernelHandle handle) noexcept;
    KernelObjectResult reset_event(KernelHandle handle) noexcept;

    // Mutex ownership is recursive. Acquiring an unlocked mutex takes an
    // internal object reference; the final release gives it back.
    bool try_acquire_mutex(KernelObjectId id, std::uint64_t owner) noexcept;
    KernelObjectResult release_mutex(KernelObjectId id, std::uint64_t owner,
                                     bool& became_unlocked) noexcept;
    // Used when a thread exits while owning a mutex. Clears its full recursive
    // lock count and releases the mutex's internal reference.
    KernelObjectResult abandon_mutex(KernelObjectId id, std::uint64_t owner) noexcept;
    bool mutex_owned_by(KernelObjectId id, std::uint64_t owner) const noexcept;
    std::size_t object_capacity() const noexcept;

    // A signaled auto-reset event is consumed by this call. A manual-reset
    // event stays signaled until reset_event or close. This is a poll; a
    // blocked thread must be represented by the kernel scheduler.
    KernelEventWaitResult try_wait_event(KernelHandle handle) noexcept;

    KernelObjectResult type_of(KernelHandle handle,
                               KernelObjectType& out) const noexcept;
    KernelObjectResult lookup(KernelHandle handle, KernelObjectId& out) const noexcept;
    // Releases the handle's reference; other references keep the object alive.
    KernelObjectResult close(KernelHandle handle) noexcept;

    // Object access for holders of a reference. `id` must be live.
    void retain(KernelObjectId id) noexcept;
    void release(KernelObjectId id) noexcept;
    bool try_acquire(KernelObjectId id) noexcept;
    void set_signaled(KernelObjectId id, bool signaled) noexcept;
    // True when one signal satisfies exactly one waiter.
    bool is_oneshot(KernelObjectId id) const noexcept;

    // Discards every handle and object; handle values restart from scratch.
    void clear() noexcept;
    std::size_t live_count() const noexcept;

private:
    struct Object {
        std::uint32_t references = 0;
        KernelObjectType type = KernelObjectType::event;
        bool manual_reset = false;
        bool signaled = false;
        std::uint64_t mutex_owner = 0;
        std::uint32_t mutex_lock_count = 0;
    };

    struct HandleSlot {
        std::uint16_t generation = 1;
        KernelObjectId object = 0;
    };

    KernelObjectResult allocate(KernelObjectType type, bool manual_reset,
                                bool signaled, KernelObjectId& out) noexcept;
    KernelObjectResult allocate_with_handle(KernelObjectType type, bool manual_reset,
                                            bool signaled, KernelHandle& out) noexcept;
    KernelObjectResult find_event(KernelHandle handle,
                                  KernelObjectId& out) const noexcept;
    const Object& object(KernelObjectId id) const noexcept;
    Object& object(KernelObjectId id) noexcept;

    std::vector<HandleSlot> handles_;
    std::vector<Object> objects_;
    std::size_t live_count_ = 0;
};

}  // namespace aurora
