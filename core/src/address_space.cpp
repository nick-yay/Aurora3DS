#include <aurora/address_space.hpp>

#include <algorithm>
#include <iterator>
#include <new>
#include <utility>

namespace aurora {
namespace {

constexpr std::uint64_t address_limit = std::uint64_t{1} << 32U;
constexpr std::uint8_t known_permission_bits =
    static_cast<std::uint8_t>(Permission::read) |
    static_cast<std::uint8_t>(Permission::write) |
    static_cast<std::uint8_t>(Permission::execute);

bool includes(Permission granted, Permission required) noexcept {
    const auto granted_bits = static_cast<std::uint8_t>(granted);
    const auto required_bits = static_cast<std::uint8_t>(required);
    return (granted_bits & required_bits) == required_bits;
}

}  // namespace

AddressSpaceStatus AddressSpace::make_success() noexcept {
    return AddressSpaceStatus{true, AddressSpaceError{}};
}

AddressSpaceStatus AddressSpace::make_failure(AddressSpaceAccessKind access,
                                              std::uint32_t address,
                                              std::uint64_t size,
                                              AddressSpaceErrorReason reason) noexcept {
    return AddressSpaceStatus{false, AddressSpaceError{access, address, size, reason}};
}

bool AddressSpace::valid_permissions(Permission permissions) noexcept {
    return (static_cast<std::uint8_t>(permissions) &
            static_cast<std::uint8_t>(~known_permission_bits)) == 0;
}

AddressSpaceStatus AddressSpace::validate_region_request(std::uint32_t base,
                                                          std::uint64_t size,
                                                          AddressSpaceAccessKind access) const noexcept {
    if (size == 0) {
        return make_failure(access, base, size, AddressSpaceErrorReason::invalid_size);
    }
    if ((base % page_size) != 0) {
        return make_failure(access, base, size, AddressSpaceErrorReason::unaligned_address);
    }
    if ((size % page_size) != 0) {
        return make_failure(access, base, size, AddressSpaceErrorReason::unaligned_size);
    }
    if (size > address_limit - static_cast<std::uint64_t>(base)) {
        return make_failure(access, base, size, AddressSpaceErrorReason::address_overflow);
    }
    return make_success();
}

AddressSpaceStatus AddressSpace::map(std::uint32_t base, std::uint64_t size,
                                     Permission permissions) {
    const AddressSpaceStatus shape =
        validate_region_request(base, size, AddressSpaceAccessKind::map);
    if (!shape) {
        return shape;
    }
    if (!valid_permissions(permissions)) {
        return make_failure(AddressSpaceAccessKind::map, base, size,
                            AddressSpaceErrorReason::invalid_permissions);
    }
    if (size > max_mapped_bytes - mapped_bytes_) {
        return make_failure(AddressSpaceAccessKind::map, base, size,
                            AddressSpaceErrorReason::capacity_exceeded);
    }

    const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
    const auto next = regions_.lower_bound(base);
    if (next != regions_.end() && static_cast<std::uint64_t>(next->first) < end) {
        return make_failure(AddressSpaceAccessKind::map, base, size,
                            AddressSpaceErrorReason::overlap);
    }
    if (next != regions_.begin()) {
        const auto previous = std::prev(next);
        if (static_cast<std::uint64_t>(previous->first) + previous->second.size > base) {
            return make_failure(AddressSpaceAccessKind::map, base, size,
                                AddressSpaceErrorReason::overlap);
        }
    }

    try {
        Region region;
        region.size = size;
        region.permissions = permissions;
        region.bytes.resize(static_cast<std::size_t>(size), 0);
        regions_.emplace(base, std::move(region));
        mapped_bytes_ += size;
    } catch (const std::bad_alloc&) {
        return make_failure(AddressSpaceAccessKind::map, base, size,
                            AddressSpaceErrorReason::allocation_failure);
    }
    return make_success();
}

bool AddressSpace::find_overlapping_region(
    std::uint32_t base, std::uint64_t size, std::uint32_t& region_base,
    std::uint64_t& region_size) const noexcept {
    if (size == 0 || size > address_limit - static_cast<std::uint64_t>(base)) {
        return false;
    }

    const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
    const auto next = regions_.lower_bound(base);
    if (next != regions_.end() && static_cast<std::uint64_t>(next->first) < end) {
        region_base = next->first;
        region_size = next->second.size;
        return true;
    }
    if (next != regions_.begin()) {
        const auto previous = std::prev(next);
        const std::uint64_t previous_end =
            static_cast<std::uint64_t>(previous->first) + previous->second.size;
        if (previous_end > base) {
            region_base = previous->first;
            region_size = previous->second.size;
            return true;
        }
    }
    return false;
}

MemoryRegionInfo AddressSpace::query(std::uint32_t address) const noexcept {
    const auto next = regions_.upper_bound(address);
    std::uint64_t gap_base = 0;
    if (next != regions_.begin()) {
        const auto previous = std::prev(next);
        gap_base = std::uint64_t{previous->first} + previous->second.size;
        if (address < gap_base) {
            return {previous->first, previous->second.size,
                    previous->second.permissions, true};
        }
    }
    const std::uint64_t gap_end = next == regions_.end() ? address_limit : next->first;
    return {static_cast<std::uint32_t>(gap_base), gap_end - gap_base,
            Permission::none, false};
}

bool AddressSpace::update_region(std::uint32_t base, const std::uint8_t* bytes,
                                 std::size_t size) noexcept {
    const auto region = regions_.find(base);
    if (region == regions_.end() || size > region->second.size ||
        (size != 0 && bytes == nullptr)) {
        return false;
    }
    if (size != 0) std::copy_n(bytes, size, region->second.bytes.begin());
    return true;
}

AddressSpaceStatus AddressSpace::unmap(std::uint32_t base, std::uint64_t size) noexcept {
    const AddressSpaceStatus shape =
        validate_region_request(base, size, AddressSpaceAccessKind::unmap);
    if (!shape) {
        return shape;
    }
    const auto found = regions_.find(base);
    if (found == regions_.end()) {
        const auto after = regions_.upper_bound(base);
        if (after != regions_.begin()) {
            const auto previous = std::prev(after);
            if (static_cast<std::uint64_t>(base) <
                static_cast<std::uint64_t>(previous->first) + previous->second.size) {
                return make_failure(AddressSpaceAccessKind::unmap, base, size,
                                    AddressSpaceErrorReason::region_boundary_mismatch);
            }
        }
        return make_failure(AddressSpaceAccessKind::unmap, base, size,
                            AddressSpaceErrorReason::region_not_found);
    }
    if (found->second.size != size) {
        return make_failure(AddressSpaceAccessKind::unmap, base, size,
                            AddressSpaceErrorReason::region_boundary_mismatch);
    }
    mapped_bytes_ -= found->second.size;
    regions_.erase(found);
    return make_success();
}

AddressSpaceStatus AddressSpace::protect(std::uint32_t base, std::uint64_t size,
                                         Permission permissions) noexcept {
    const AddressSpaceStatus shape =
        validate_region_request(base, size, AddressSpaceAccessKind::protect);
    if (!shape) {
        return shape;
    }
    if (!valid_permissions(permissions)) {
        return make_failure(AddressSpaceAccessKind::protect, base, size,
                            AddressSpaceErrorReason::invalid_permissions);
    }
    const auto found = regions_.find(base);
    if (found == regions_.end()) {
        const auto after = regions_.upper_bound(base);
        if (after != regions_.begin()) {
            const auto previous = std::prev(after);
            if (static_cast<std::uint64_t>(base) <
                static_cast<std::uint64_t>(previous->first) + previous->second.size) {
                return make_failure(AddressSpaceAccessKind::protect, base, size,
                                    AddressSpaceErrorReason::region_boundary_mismatch);
            }
        }
        return make_failure(AddressSpaceAccessKind::protect, base, size,
                            AddressSpaceErrorReason::region_not_found);
    }
    if (found->second.size != size) {
        return make_failure(AddressSpaceAccessKind::protect, base, size,
                            AddressSpaceErrorReason::region_boundary_mismatch);
    }
    found->second.permissions = permissions;
    return make_success();
}

AddressSpaceStatus AddressSpace::validate_access(std::uint32_t address,
                                                 std::uint64_t size,
                                                 Permission required,
                                                 AddressSpaceAccessKind access) const noexcept {
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + size;
    if (end > address_limit) {
        return make_failure(access, address, size, AddressSpaceErrorReason::address_overflow);
    }

    std::uint64_t cursor = begin;
    while (cursor < end) {
        const auto current_address = static_cast<std::uint32_t>(cursor);
        auto region = regions_.upper_bound(current_address);
        if (region == regions_.begin()) {
            return make_failure(access, current_address, size, AddressSpaceErrorReason::unmapped);
        }
        --region;
        const std::uint64_t region_begin = region->first;
        const std::uint64_t region_end = region_begin + region->second.size;
        if (cursor >= region_end) {
            return make_failure(access, current_address, size, AddressSpaceErrorReason::unmapped);
        }
        if (!includes(region->second.permissions, required)) {
            return make_failure(access, current_address, size,
                                AddressSpaceErrorReason::permission_denied);
        }
        cursor = std::min(end, region_end);
    }
    return make_success();
}

AddressSpaceStatus AddressSpace::read_scalar(std::uint32_t address, std::uint8_t size,
                                             std::uint32_t& value, Permission required,
                                             AddressSpaceAccessKind access) const noexcept {
    const AddressSpaceStatus valid = validate_access(address, size, required, access);
    if (!valid) {
        return valid;
    }

    std::uint32_t result = 0;
    for (std::uint8_t offset = 0; offset < size; ++offset) {
        const auto current_address = static_cast<std::uint32_t>(address + offset);
        auto region = regions_.upper_bound(current_address);
        --region;
        const auto region_offset = static_cast<std::size_t>(
            static_cast<std::uint64_t>(current_address) - region->first);
        result |= static_cast<std::uint32_t>(region->second.bytes[region_offset]) <<
                  (static_cast<unsigned>(offset) * 8U);
    }
    value = result;
    return make_success();
}

AddressSpaceStatus AddressSpace::write_scalar(std::uint32_t address, std::uint8_t size,
                                              std::uint32_t value) noexcept {
    const AddressSpaceStatus valid =
        validate_access(address, size, Permission::write, AddressSpaceAccessKind::write);
    if (!valid) {
        return valid;
    }

    for (std::uint8_t offset = 0; offset < size; ++offset) {
        const auto current_address = static_cast<std::uint32_t>(address + offset);
        auto region = regions_.upper_bound(current_address);
        --region;
        const auto region_offset = static_cast<std::size_t>(
            static_cast<std::uint64_t>(current_address) - region->first);
        region->second.bytes[region_offset] = static_cast<std::uint8_t>(
            value >> (static_cast<unsigned>(offset) * 8U));
    }
    return make_success();
}

AddressSpaceStatus AddressSpace::read8(std::uint32_t address, std::uint8_t& value) const noexcept {
    std::uint32_t result = 0;
    const AddressSpaceStatus status =
        read_scalar(address, 1, result, Permission::read, AddressSpaceAccessKind::read);
    if (status) {
        value = static_cast<std::uint8_t>(result);
    }
    return status;
}

AddressSpaceStatus AddressSpace::read16(std::uint32_t address, std::uint16_t& value) const noexcept {
    std::uint32_t result = 0;
    const AddressSpaceStatus status =
        read_scalar(address, 2, result, Permission::read, AddressSpaceAccessKind::read);
    if (status) {
        value = static_cast<std::uint16_t>(result);
    }
    return status;
}

AddressSpaceStatus AddressSpace::read32(std::uint32_t address, std::uint32_t& value) const noexcept {
    return read_scalar(address, 4, value, Permission::read, AddressSpaceAccessKind::read);
}

AddressSpaceStatus AddressSpace::write8(std::uint32_t address, std::uint8_t value) noexcept {
    return write_scalar(address, 1, value);
}

AddressSpaceStatus AddressSpace::write16(std::uint32_t address, std::uint16_t value) noexcept {
    return write_scalar(address, 2, value);
}

AddressSpaceStatus AddressSpace::write32(std::uint32_t address, std::uint32_t value) noexcept {
    return write_scalar(address, 4, value);
}

AddressSpaceStatus AddressSpace::fetch32(std::uint32_t address,
                                         std::uint32_t& instruction) const noexcept {
    if ((address & 3U) != 0) {
        return make_failure(AddressSpaceAccessKind::fetch, address, 4,
                            AddressSpaceErrorReason::unaligned_instruction_fetch);
    }
    return read_scalar(address, 4, instruction, Permission::execute,
                       AddressSpaceAccessKind::fetch);
}

bool AddressSpace::can_write(std::uint32_t address, std::uint64_t size) const noexcept {
    return static_cast<bool>(validate_access(address, size, Permission::write,
                                             AddressSpaceAccessKind::write));
}

std::uint64_t AddressSpace::mapped_bytes() const noexcept {
    return mapped_bytes_;
}

}  // namespace aurora
