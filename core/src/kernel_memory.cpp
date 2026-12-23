#include <aurora/kernel_memory.hpp>

#include <limits>
#include <iterator>
#include <new>

namespace aurora {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32U;
constexpr std::uint8_t kKnownPermissions =
    static_cast<std::uint8_t>(Permission::read) |
    static_cast<std::uint8_t>(Permission::write) |
    static_cast<std::uint8_t>(Permission::execute);

GuestMemoryResult failure(GuestMemoryStatus status,
                          std::uint32_t address = 0,
                          std::uint64_t size = 0) noexcept {
    return {status, address, size, {}};
}

}  // namespace

GuestMemoryManager::GuestMemoryManager(AddressSpace& memory,
                                       std::uint32_t arena_base,
                                       std::uint64_t arena_size) noexcept
    : memory_(memory), arena_base_(arena_base), arena_size_(arena_size),
      valid_(arena_size != 0 &&
             (static_cast<std::uint64_t>(arena_base) % AddressSpace::page_size) == 0 &&
             (arena_size % AddressSpace::page_size) == 0 &&
             arena_size <=
                 kAddressSpaceEnd - static_cast<std::uint64_t>(arena_base)) {}

GuestMemoryResult GuestMemoryManager::allocate(std::uint64_t requested_size,
                                               Permission permissions) noexcept {
    if (!valid_) {
        return failure(GuestMemoryStatus::invalid_arena);
    }
    if (requested_size == 0 ||
        requested_size > std::numeric_limits<std::uint64_t>::max() -
                             (AddressSpace::page_size - 1U)) {
        return failure(GuestMemoryStatus::invalid_size);
    }
    if (!valid_permissions(permissions)) {
        return failure(GuestMemoryStatus::invalid_permissions);
    }

    const std::uint64_t rounded_size =
        ((requested_size + AddressSpace::page_size - 1U) /
         AddressSpace::page_size) * AddressSpace::page_size;
    if (rounded_size > arena_size_ ||
        rounded_size > AddressSpace::max_mapped_bytes - memory_.mapped_bytes()) {
        return failure(GuestMemoryStatus::out_of_space);
    }

    const std::uint64_t arena_end =
        static_cast<std::uint64_t>(arena_base_) + arena_size_;
    std::uint64_t candidate = arena_base_;
    for (;;) {
        if (candidate > arena_end || rounded_size > arena_end - candidate ||
            candidate >= kAddressSpaceEnd) {
            return failure(GuestMemoryStatus::out_of_space);
        }

        const auto next_allocation =
            allocations_.lower_bound(static_cast<std::uint32_t>(candidate));
        if (next_allocation != allocations_.begin()) {
            const auto previous = std::prev(next_allocation);
            const std::uint64_t previous_end =
                static_cast<std::uint64_t>(previous->first) + previous->second;
            if (previous_end > candidate) {
                candidate = previous_end;
                continue;
            }
        }
        if (next_allocation != allocations_.end() &&
            static_cast<std::uint64_t>(next_allocation->first) <
                candidate + rounded_size) {
            candidate = static_cast<std::uint64_t>(next_allocation->first) +
                        next_allocation->second;
            continue;
        }

        std::uint32_t mapped_base = 0;
        std::uint64_t mapped_size = 0;
        if (memory_.find_overlapping_region(static_cast<std::uint32_t>(candidate),
                                            rounded_size, mapped_base,
                                            mapped_size)) {
            candidate = static_cast<std::uint64_t>(mapped_base) + mapped_size;
            continue;
        }
        break;
    }
    const auto address = static_cast<std::uint32_t>(candidate);

    try {
        const auto inserted = allocations_.emplace(address, rounded_size);
        if (!inserted.second) {
            return failure(GuestMemoryStatus::allocation_overlap, address,
                           rounded_size);
        }
        const AddressSpaceStatus mapped = memory_.map(address, rounded_size,
                                                       permissions);
        if (!mapped) {
            allocations_.erase(inserted.first);
            if (mapped.error.reason == AddressSpaceErrorReason::allocation_failure) {
                return failure(GuestMemoryStatus::allocation_failure, address,
                               rounded_size);
            }
            GuestMemoryResult result = failure(GuestMemoryStatus::address_space_error,
                                               address, rounded_size);
            result.memory_error = mapped.error;
            return result;
        }
    } catch (const std::bad_alloc&) {
        return failure(GuestMemoryStatus::allocation_failure, address, rounded_size);
    }

    allocated_bytes_ += rounded_size;
    return {GuestMemoryStatus::success, address, rounded_size, {}};
}

GuestMemoryResult GuestMemoryManager::release(
    std::uint32_t address, std::uint64_t allocation_size) noexcept {
    if (!valid_) {
        return failure(GuestMemoryStatus::invalid_arena);
    }
    if ((static_cast<std::uint64_t>(address) % AddressSpace::page_size) != 0 ||
        allocation_size == 0 ||
        (allocation_size % AddressSpace::page_size) != 0) {
        return failure(GuestMemoryStatus::invalid_size, address, allocation_size);
    }
    const auto allocation = allocations_.find(address);
    if (allocation == allocations_.end() || allocation->second != allocation_size) {
        return failure(GuestMemoryStatus::allocation_not_found, address,
                       allocation_size);
    }
    const AddressSpaceStatus unmapped = memory_.unmap(address, allocation_size);
    if (!unmapped) {
        GuestMemoryResult result = failure(GuestMemoryStatus::address_space_error,
                                           address, allocation_size);
        result.memory_error = unmapped.error;
        return result;
    }
    allocations_.erase(allocation);
    allocated_bytes_ -= allocation_size;
    return {GuestMemoryStatus::success, address, allocation_size, {}};
}

GuestMemoryResult GuestMemoryManager::protect(
    std::uint32_t address, std::uint64_t allocation_size,
    Permission permissions) noexcept {
    if (!valid_) {
        return failure(GuestMemoryStatus::invalid_arena);
    }
    if ((static_cast<std::uint64_t>(address) % AddressSpace::page_size) != 0 ||
        allocation_size == 0 ||
        (allocation_size % AddressSpace::page_size) != 0) {
        return failure(GuestMemoryStatus::invalid_size, address, allocation_size);
    }
    if (!valid_permissions(permissions)) {
        return failure(GuestMemoryStatus::invalid_permissions, address,
                       allocation_size);
    }
    const auto allocation = allocations_.find(address);
    if (allocation == allocations_.end() || allocation->second != allocation_size) {
        return failure(GuestMemoryStatus::allocation_not_found, address,
                       allocation_size);
    }
    const AddressSpaceStatus protected_region =
        memory_.protect(address, allocation_size, permissions);
    if (!protected_region) {
        GuestMemoryResult result = failure(GuestMemoryStatus::address_space_error,
                                           address, allocation_size);
        result.memory_error = protected_region.error;
        return result;
    }
    return {GuestMemoryStatus::success, address, allocation_size, {}};
}

bool GuestMemoryManager::valid() const noexcept {
    return valid_;
}

std::uint64_t GuestMemoryManager::allocated_bytes() const noexcept {
    return allocated_bytes_;
}

std::uint64_t GuestMemoryManager::arena_size() const noexcept {
    return arena_size_;
}

bool GuestMemoryManager::valid_permissions(Permission permissions) noexcept {
    const auto value = static_cast<std::uint8_t>(permissions);
    return value != 0 && (value & static_cast<std::uint8_t>(~kKnownPermissions)) == 0;
}

}  // namespace aurora

