#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace aurora {

enum class Permission : std::uint8_t {
    none = 0,
    read = 1U << 0U,
    write = 1U << 1U,
    execute = 1U << 2U,
};

constexpr Permission operator|(Permission left, Permission right) noexcept {
    return static_cast<Permission>(static_cast<std::uint8_t>(left) |
                                   static_cast<std::uint8_t>(right));
}

constexpr Permission operator&(Permission left, Permission right) noexcept {
    return static_cast<Permission>(static_cast<std::uint8_t>(left) &
                                   static_cast<std::uint8_t>(right));
}

enum class AddressSpaceAccessKind {
    map,
    unmap,
    protect,
    read,
    write,
    fetch,
};

enum class AddressSpaceErrorReason {
    none,
    invalid_size,
    unaligned_address,
    unaligned_size,
    address_overflow,
    overlap,
    region_not_found,
    region_boundary_mismatch,
    permission_denied,
    unmapped,
    unaligned_instruction_fetch,
    capacity_exceeded,
    invalid_permissions,
    allocation_failure,
};

struct AddressSpaceError {
    AddressSpaceAccessKind access = AddressSpaceAccessKind::read;
    std::uint32_t address = 0;
    std::uint64_t size = 0;
    AddressSpaceErrorReason reason = AddressSpaceErrorReason::none;
};

// Every operation returns its own status; the address space keeps no hidden
// last-error state. A failed read leaves its output unchanged, and a failed
// write leaves all mapped bytes unchanged.
struct AddressSpaceStatus {
    bool success = true;
    AddressSpaceError error{};

    explicit operator bool() const noexcept { return success; }
};

struct MemoryRegionInfo {
    std::uint32_t base;
    std::uint64_t size;
    Permission permissions;
    bool mapped;
};

// Sparse generic memory with 4 KiB aligned, non-overlapping regions and a
// 64 MiB aggregate backing-store limit. Region creation, removal, and
// permission changes apply to whole regions only: unmap/protect must name the
// exact base and size previously passed to map. Accesses may span adjacent
// regions when every byte has the required permission. This is a memory
// primitive and does not define or claim compatibility with a 3DS memory map.
class AddressSpace final {
public:
    static constexpr std::uint64_t page_size = 4096;
    static constexpr std::uint64_t max_mapped_bytes = 64U * 1024U * 1024U;

    AddressSpace() = default;
    // A session owns this mapping; cloning needs an explicit transactional API.
    AddressSpace(const AddressSpace&) = delete;
    AddressSpace& operator=(const AddressSpace&) = delete;
    AddressSpace(AddressSpace&& other)
        : mapped_bytes_(other.mapped_bytes_) {
        regions_.swap(other.regions_);
        other.mapped_bytes_ = 0;
    }
    AddressSpace& operator=(AddressSpace&& other) {
        if (this != &other) {
            regions_.clear();
            regions_.swap(other.regions_);
            mapped_bytes_ = other.mapped_bytes_;
            other.mapped_bytes_ = 0;
        }
        return *this;
    }

    AddressSpaceStatus map(std::uint32_t base, std::uint64_t size,
                           Permission permissions);
    bool find_overlapping_region(std::uint32_t base, std::uint64_t size,
                                 std::uint32_t& region_base,
                                 std::uint64_t& region_size) const noexcept;
    // Returns the region or maximal unmapped gap containing address.
    MemoryRegionInfo query(std::uint32_t address) const noexcept;
    // Host updates to an existing region start at its exact base. Guest
    // permissions are unaffected; an oversized update leaves data unchanged.
    bool update_region(std::uint32_t base, const std::uint8_t* bytes,
                       std::size_t size) noexcept;
    AddressSpaceStatus unmap(std::uint32_t base, std::uint64_t size) noexcept;
    AddressSpaceStatus protect(std::uint32_t base, std::uint64_t size,
                               Permission permissions) noexcept;

    AddressSpaceStatus read8(std::uint32_t address, std::uint8_t& value) const noexcept;
    AddressSpaceStatus read16(std::uint32_t address, std::uint16_t& value) const noexcept;
    AddressSpaceStatus read32(std::uint32_t address, std::uint32_t& value) const noexcept;
    AddressSpaceStatus write8(std::uint32_t address, std::uint8_t value) noexcept;
    AddressSpaceStatus write16(std::uint32_t address, std::uint16_t value) noexcept;
    AddressSpaceStatus write32(std::uint32_t address, std::uint32_t value) noexcept;
    AddressSpaceStatus fetch32(std::uint32_t address, std::uint32_t& instruction) const noexcept;

    // Lets multi-word stores validate the whole range before changing memory.
    bool can_write(std::uint32_t address, std::uint64_t size) const noexcept;

    std::uint64_t mapped_bytes() const noexcept;

private:
    struct Region {
        std::uint64_t size = 0;
        Permission permissions = Permission::none;
        std::vector<std::uint8_t> bytes;
    };

    using RegionMap = std::map<std::uint32_t, Region>;

    static AddressSpaceStatus make_success() noexcept;
    static AddressSpaceStatus make_failure(AddressSpaceAccessKind access,
                                           std::uint32_t address,
                                           std::uint64_t size,
                                           AddressSpaceErrorReason reason) noexcept;
    static bool valid_permissions(Permission permissions) noexcept;

    AddressSpaceStatus validate_region_request(std::uint32_t base, std::uint64_t size,
                                               AddressSpaceAccessKind access) const noexcept;
    AddressSpaceStatus validate_access(std::uint32_t address, std::uint64_t size,
                                       Permission required,
                                       AddressSpaceAccessKind access) const noexcept;
    AddressSpaceStatus read_scalar(std::uint32_t address, std::uint8_t size,
                                   std::uint32_t& value, Permission required,
                                   AddressSpaceAccessKind access) const noexcept;
    AddressSpaceStatus write_scalar(std::uint32_t address, std::uint8_t size,
                                    std::uint32_t value) noexcept;

    RegionMap regions_;
    std::uint64_t mapped_bytes_ = 0;
};

}  // namespace aurora
