#include <aurora/address_space.hpp>

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using aurora::AddressSpace;
using aurora::AddressSpaceAccessKind;
using aurora::AddressSpaceErrorReason;
using aurora::Permission;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void test_little_endian_and_page_crossing() {
    AddressSpace memory;
    const Permission rwx = Permission::read | Permission::write | Permission::execute;
    check(memory.map(0x1000, 0x2000, rwx).success, "map two sparse pages");
    check(memory.mapped_bytes() == 0x2000, "mapped byte count tracks backing storage");
    check(memory.write32(0x1FFE, 0xA1B2C3D4U).success,
          "unaligned write can cross a page inside one region");

    std::uint32_t word = 0;
    check(memory.read32(0x1FFE, word).success && word == 0xA1B2C3D4U,
          "cross-page read returns little-endian data");
    std::uint16_t halfword = 0;
    check(memory.read16(0x1FFE, halfword).success && halfword == 0xC3D4U,
          "read16 returns the low halfword");
    std::uint8_t byte = 0;
    check(memory.read8(0x2000, byte).success && byte == 0xB2U,
          "read8 sees the byte after the page boundary");
    check(memory.write16(0x2001, 0xE5F6U).success, "write16 accepts unaligned data");
    check(memory.read16(0x2001, halfword).success && halfword == 0xE5F6U,
          "write16 is little-endian");
    check(memory.write8(0x1000, 0x7AU).success, "write8 succeeds in writable memory");
}

void test_adjacent_region_validation_is_atomic() {
    AddressSpace memory;
    check(memory.map(0x4000, 0x1000, Permission::read | Permission::write).success,
          "map writable left region");
    check(memory.map(0x5000, 0x1000, Permission::read).success,
          "map adjacent read-only region");

    std::uint32_t value = 0x12345678U;
    const auto read = memory.read32(0x4FFE, value);
    check(read.success && value == 0, "read can span two adjacent readable regions");

    const auto denied = memory.write32(0x4FFE, 0xAABBCCDDU);
    check(!denied.success, "write validates permissions across both regions");
    check(denied.error.access == AddressSpaceAccessKind::write &&
              denied.error.address == 0x5000 && denied.error.size == 4 &&
              denied.error.reason == AddressSpaceErrorReason::permission_denied,
          "cross-region permission error identifies the failing address and request");
    std::uint16_t left_bytes = 0xFFFFU;
    check(memory.read16(0x4FFE, left_bytes).success && left_bytes == 0,
          "failed cross-region write leaves earlier bytes unchanged");

    value = 0x87654321U;
    const auto gap = memory.read32(0x5FFE, value);
    check(!gap.success && gap.error.reason == AddressSpaceErrorReason::unmapped &&
              gap.error.address == 0x6000,
          "cross-region read detects an unmapped gap before copying output");
    check(value == 0x87654321U, "failed read preserves its output parameter");
}

void test_permissions_fetch_and_protect() {
    AddressSpace memory;
    check(memory.map(0x8000, 0x1000, Permission::execute).success,
          "map execute-only memory");
    std::uint32_t instruction = 0xCAFEBABEU;
    check(memory.fetch32(0x8000, instruction).success && instruction == 0,
          "fetch32 uses execute permission and returns mapped contents");
    instruction = 0xCAFEBABEU;
    const auto denied_read = memory.read32(0x8000, instruction);
    check(!denied_read.success &&
              denied_read.error.reason == AddressSpaceErrorReason::permission_denied,
          "execute permission does not imply read permission");
    check(instruction == 0xCAFEBABEU, "permission-denied read leaves output unchanged");
    const auto unaligned = memory.fetch32(0x8002, instruction);
    check(!unaligned.success &&
              unaligned.error.reason == AddressSpaceErrorReason::unaligned_instruction_fetch,
          "instruction fetch requires word alignment");

    check(memory.protect(0x8000, 0x1000, Permission::read | Permission::write).success,
          "protect changes permissions on an exact region");
    check(!memory.fetch32(0x8000, instruction).success,
          "fetch fails after execute permission is removed");
    check(memory.write32(0x8000, 0x11223344U).success,
          "write succeeds after writable protection is applied");
    check(memory.protect(0x8000, 0x1000, Permission::read).success,
          "protect can remove write permission");
    check(!memory.write8(0x8000, 0x55).success,
          "write fails after write permission is removed");
}

void test_mapping_boundaries_and_overlap() {
    AddressSpace memory;
    const Permission rw = Permission::read | Permission::write;
    check(memory.map(0x10000, 0x2000, rw).success, "map two pages");
    const auto overlap = memory.map(0x11000, 0x1000, rw);
    check(!overlap.success && overlap.error.reason == AddressSpaceErrorReason::overlap,
          "map rejects an overlapping aligned region");

    const auto partial_protect = memory.protect(0x10000, 0x1000, Permission::read);
    check(!partial_protect.success &&
              partial_protect.error.reason == AddressSpaceErrorReason::region_boundary_mismatch,
          "protect rejects a partial-region request");
    const auto partial_unmap = memory.unmap(0x10000, 0x1000);
    check(!partial_unmap.success &&
              partial_unmap.error.reason == AddressSpaceErrorReason::region_boundary_mismatch,
          "unmap rejects a partial-region request");

    check(memory.map(0x12000, 0x1000, rw).success,
          "adjacent mapping is permitted after an existing region");
    check(memory.protect(0x10000, 0x2000, Permission::read).success,
          "protect accepts exact region boundaries");
    check(memory.unmap(0x10000, 0x2000).success, "unmap accepts exact region boundaries");
    check(memory.mapped_bytes() == 0x1000, "unmap updates mapped byte count");

    const auto unaligned_base = memory.map(0x12001, 0x1000, rw);
    check(!unaligned_base.success &&
              unaligned_base.error.reason == AddressSpaceErrorReason::unaligned_address,
          "map rejects an unaligned base");
    const auto unaligned_size = memory.map(0x13000, 0x1001, rw);
    check(!unaligned_size.success &&
              unaligned_size.error.reason == AddressSpaceErrorReason::unaligned_size,
          "map rejects an unaligned size");
}

void test_high_addresses_overflow_and_capacity() {
    AddressSpace memory;
    const Permission rwx = Permission::read | Permission::write | Permission::execute;
    check(memory.map(0x80000000U, 0x1000, rwx).success,
          "map a high sparse address without allocating the preceding range");
    check(memory.map(0xFFFFF000U, 0x1000, rwx).success,
          "map the final page of the 32-bit address space");
    check(memory.write32(0xFFFFFFFCU, 0x76543210U).success,
          "access the last aligned word at the top of the address space");
    std::uint32_t value = 0;
    check(memory.read32(0xFFFFFFFCU, value).success && value == 0x76543210U,
          "read the top-of-space word");

    value = 0xCAFEBABEU;
    const auto overflow_read = memory.read32(0xFFFFFFFEU, value);
    check(!overflow_read.success &&
              overflow_read.error.reason == AddressSpaceErrorReason::address_overflow,
          "read detects a 32-bit address-end overflow using a 64-bit end");
    check(value == 0xCAFEBABEU, "overflow read leaves output unchanged");
    const auto overflow_write = memory.write32(0xFFFFFFFEU, 0xFFFFFFFFU);
    check(!overflow_write.success &&
              overflow_write.error.reason == AddressSpaceErrorReason::address_overflow,
          "write detects a 32-bit address-end overflow");
    check(memory.read32(0xFFFFFFFCU, value).success && value == 0x76543210U,
          "overflow write leaves top-of-space memory unchanged");

    const auto mapping_overflow = memory.map(
        0x1000U, std::numeric_limits<std::uint64_t>::max() -
                     (AddressSpace::page_size - 1U),
        Permission::read);
    check(!mapping_overflow.success &&
              mapping_overflow.error.reason == AddressSpaceErrorReason::address_overflow,
          "map detects address-end overflow without wrapping its 64-bit size");

    const auto too_large = memory.map(0, AddressSpace::max_mapped_bytes + AddressSpace::page_size,
                                      Permission::read);
    check(!too_large.success &&
              too_large.error.reason == AddressSpaceErrorReason::capacity_exceeded,
          "map enforces the aggregate backing-store limit before allocation");
    const auto bad_permissions = memory.map(0x90000000U, 0x1000,
                                            static_cast<Permission>(0x80U));
    check(!bad_permissions.success &&
              bad_permissions.error.reason == AddressSpaceErrorReason::invalid_permissions,
          "map rejects unknown permission bits");
}

}  // namespace

int main() {
    test_little_endian_and_page_crossing();
    test_adjacent_region_validation_is_atomic();
    test_permissions_fetch_and_protect();
    test_mapping_boundaries_and_overlap();
    test_high_addresses_overflow_and_capacity();
    std::cout << "All Aurora3DS address-space tests passed.\n";
    return EXIT_SUCCESS;
}
