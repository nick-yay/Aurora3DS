#pragma once

#include <aurora/address_space.hpp>

#include <cstdint>
#include <map>

namespace aurora {

enum class GuestMemoryStatus {
    success,
    invalid_arena,
    invalid_size,
    invalid_permissions,
    out_of_space,
    allocation_overlap,
    allocation_not_found,
    address_space_error,
    allocation_failure,
};

struct GuestMemoryResult {
    GuestMemoryStatus status = GuestMemoryStatus::invalid_arena;
    std::uint32_t address = 0;
    std::uint64_t size = 0;
    AddressSpaceError memory_error{};

    explicit operator bool() const noexcept {
        return status == GuestMemoryStatus::success;
    }
};

// Deterministic first-fit allocator for a caller-selected guest virtual arena.
// It does not define a Nintendo 3DS memory map; the owner supplies an arena
// appropriate to its current experiment or future, evidence-based profile.
class GuestMemoryManager final {
public:
    GuestMemoryManager(AddressSpace& memory, std::uint32_t arena_base,
                       std::uint64_t arena_size) noexcept;
    GuestMemoryManager(const GuestMemoryManager&) = delete;
    GuestMemoryManager& operator=(const GuestMemoryManager&) = delete;
    GuestMemoryManager(GuestMemoryManager&&) = delete;
    GuestMemoryManager& operator=(GuestMemoryManager&&) = delete;

    GuestMemoryResult allocate(std::uint64_t requested_size,
                               Permission permissions) noexcept;
    GuestMemoryResult release(std::uint32_t address,
                              std::uint64_t allocation_size) noexcept;
    GuestMemoryResult protect(std::uint32_t address,
                              std::uint64_t allocation_size,
                              Permission permissions) noexcept;

    bool valid() const noexcept;
    std::uint64_t allocated_bytes() const noexcept;
    std::uint64_t arena_size() const noexcept;

private:
    static bool valid_permissions(Permission permissions) noexcept;

    AddressSpace& memory_;
    std::uint32_t arena_base_;
    std::uint64_t arena_size_;
    bool valid_;
    std::uint64_t allocated_bytes_ = 0;
    std::map<std::uint32_t, std::uint64_t> allocations_;
};

}  // namespace aurora

