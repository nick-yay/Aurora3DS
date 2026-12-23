#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace aurora {

// Kernel handles are opaque guest-independent tokens. The low 32 bits encode
// a one-based slot index and the high 32 bits encode that slot's generation.
// Android/HLE boundaries should translate these tokens if a guest ABI needs a
// narrower handle representation.
struct KernelHandle {
    std::uint64_t value = 0;

    explicit operator bool() const noexcept { return value != 0; }
};

enum class KernelObjectType : std::uint8_t {
    event = 1,
};

enum class KernelObjectStatus : std::uint8_t {
    success,
    invalid_handle,
    wrong_type,
    capacity_exceeded,
    allocation_failure,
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

// Session-owned table for deterministic HLE kernel objects. Calls must be
// serialized by the session owner; this class does not use host waiters.
// Closing a handle invalidates its token before the slot can be reused.
class KernelObjectTable final {
public:
    KernelObjectTable() = default;
    KernelObjectTable(const KernelObjectTable&) = delete;
    KernelObjectTable& operator=(const KernelObjectTable&) = delete;
    KernelObjectTable(KernelObjectTable&&) = delete;
    KernelObjectTable& operator=(KernelObjectTable&&) = delete;

    KernelObjectResult create_event(bool manual_reset, bool initially_signaled,
                                    KernelHandle& out) noexcept;
    KernelObjectResult signal_event(KernelHandle handle) noexcept;
    KernelObjectResult reset_event(KernelHandle handle) noexcept;

    // A signaled auto-reset event is consumed by this call. A manual-reset
    // event stays signaled until reset_event or close. This is a poll; a
    // blocked thread must be represented by the kernel scheduler.
    KernelEventWaitResult try_wait_event(KernelHandle handle) noexcept;

    KernelObjectResult type_of(KernelHandle handle,
                               KernelObjectType& out) const noexcept;
    KernelObjectResult close(KernelHandle handle) noexcept;
    std::size_t live_count() const noexcept;

private:
    struct Slot {
        std::uint32_t generation = 1;
        KernelObjectType type = KernelObjectType::event;
        bool occupied = false;
        bool retired = false;
        bool event_manual_reset = false;
        bool event_signaled = false;
    };

    static KernelObjectResult success() noexcept;
    static KernelObjectResult failure(KernelObjectStatus status) noexcept;
    bool decode(KernelHandle handle, std::size_t& index,
                std::uint32_t& generation) const noexcept;
    KernelObjectResult find(KernelHandle handle, KernelObjectType expected,
                            Slot*& slot) noexcept;
    KernelObjectResult find(KernelHandle handle, KernelObjectType expected,
                            const Slot*& slot) const noexcept;

    std::vector<Slot> slots_;
    std::size_t live_count_ = 0;
};

}  // namespace aurora

