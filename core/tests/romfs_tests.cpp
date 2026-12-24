#include <aurora/romfs.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void put16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
}

void put32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (8U * i));
    }
}

void put64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    put32(bytes, offset, static_cast<std::uint32_t>(value));
    put32(bytes, offset + 4, static_cast<std::uint32_t>(value >> 32U));
}

void write_utf16(Bytes& bytes, std::size_t offset, const std::u16string& value) {
    for (std::size_t i = 0; i < value.size(); ++i) {
        put16(bytes, offset + i * 2, static_cast<std::uint16_t>(value[i]));
    }
}

Bytes make_level3() {
    constexpr std::uint32_t header = 0x28;
    constexpr std::uint32_t dir_hash_offset = header;
    constexpr std::uint32_t dir_hash_size = 4;
    constexpr std::uint32_t dir_meta_offset = dir_hash_offset + dir_hash_size;
    constexpr std::uint32_t dir_meta_size = 56;
    constexpr std::uint32_t file_hash_offset = dir_meta_offset + dir_meta_size;
    constexpr std::uint32_t file_hash_size = 4;
    constexpr std::uint32_t file_meta_offset = file_hash_offset + file_hash_size;
    constexpr std::uint32_t file_meta_size = 100;
    constexpr std::uint32_t data_offset = 0xD0;

    Bytes image(data_offset + 9, 0);
    put32(image, 0x00, header);
    put32(image, 0x04, dir_hash_offset);
    put32(image, 0x08, dir_hash_size);
    put32(image, 0x0C, dir_meta_offset);
    put32(image, 0x10, dir_meta_size);
    put32(image, 0x14, file_hash_offset);
    put32(image, 0x18, file_hash_size);
    put32(image, 0x1C, file_meta_offset);
    put32(image, 0x20, file_meta_size);
    put32(image, 0x24, data_offset);

    // Root directory, with one child directory and one root-level file.
    const std::size_t root = dir_meta_offset;
    put32(image, root + 0, 0);
    put32(image, root + 4, 0xFFFFFFFFU);
    put32(image, root + 8, 24);
    put32(image, root + 12, 0);
    put32(image, root + 16, 0xFFFFFFFFU);
    put32(image, root + 20, 0);

    const std::size_t subdir = root + 24;
    put32(image, subdir + 0, 0);
    put32(image, subdir + 4, 0xFFFFFFFFU);
    put32(image, subdir + 8, 0xFFFFFFFFU);
    put32(image, subdir + 12, 52);
    put32(image, subdir + 16, 0xFFFFFFFFU);
    put32(image, subdir + 20, 6);
    write_utf16(image, subdir + 24, u"sub");

    const std::size_t root_file = file_meta_offset;
    put32(image, root_file + 0, 0);
    put32(image, root_file + 4, 0xFFFFFFFFU);
    put64(image, root_file + 8, 0);
    put64(image, root_file + 16, 5);
    put32(image, root_file + 24, 0xFFFFFFFFU);
    put32(image, root_file + 28, 18);
    write_utf16(image, root_file + 32, u"hello.txt");

    const std::size_t nested_file = root_file + 52;
    put32(image, nested_file + 0, 24);
    put32(image, nested_file + 4, 0xFFFFFFFFU);
    put64(image, nested_file + 8, 5);
    put64(image, nested_file + 16, 4);
    put32(image, nested_file + 24, 0xFFFFFFFFU);
    put32(image, nested_file + 28, 16);
    write_utf16(image, nested_file + 32, u"caf\u00E9.bin");

    const std::uint8_t contents[] = {'h', 'e', 'l', 'l', 'o', 'd', 'a', 't', 'a'};
    std::copy(std::begin(contents), std::end(contents), image.begin() + data_offset);
    return image;
}

}  // namespace

int main() {
    using aurora::RomFsImage;
    using aurora::RomFsStatus;
    RomFsImage romfs;
    check(romfs.mount(make_level3()) == RomFsStatus::success,
          "mount a synthetic plaintext Level 3 image");
    check(romfs.mounted() && romfs.file_count() == 2,
          "mount indexes all reachable files");

    std::uint64_t size = 99;
    check(romfs.file_size("/hello.txt", size) == RomFsStatus::success && size == 5,
          "root file size");
    check(romfs.file_size(u8"/sub/caf\u00E9.bin", size) == RomFsStatus::success && size == 4,
          "nested UTF-8 path resolves UTF-16 metadata");

    char output[8] = {'?', '?', '?', '?', '?', '?', '?', '?'};
    std::size_t read = 99;
    check(romfs.read(u8"/sub/caf\u00E9.bin", 1, output, sizeof(output), read) ==
              RomFsStatus::success && read == 3 &&
              std::string(output, output + 3) == "ata" && output[3] == '?',
          "read clips to file end and preserves trailing destination");
    check(romfs.read("/hello.txt", std::numeric_limits<std::uint64_t>::max(),
                     output, sizeof(output), read) == RomFsStatus::success && read == 0,
          "large offset returns EOF without overflow");
    check(romfs.read("/hello.txt", 0, nullptr, 0, read) == RomFsStatus::success && read == 0,
          "zero-byte read permits null destination");
    read = 77;
    const std::string original(output, sizeof(output));
    check(romfs.read("/hello.txt", 0, nullptr, 1, read) == RomFsStatus::invalid_buffer &&
              read == 77 && std::string(output, sizeof(output)) == original,
          "invalid buffer preserves outputs");
    size = 99;
    check(romfs.file_size("/../hello.txt", size) == RomFsStatus::invalid_path && size == 99,
          "path traversal is rejected");
    check(romfs.file_size("/" + std::string(5000, 'x'), size) == RomFsStatus::invalid_path &&
              size == 99,
          "oversized query path is rejected before lookup");
    check(romfs.file_size("/missing", size) == RomFsStatus::not_found && size == 99,
          "missing path preserves output size");

    Bytes malformed = make_level3();
    put32(malformed, 0x24, 0xFFFFFFFFU);
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image && romfs.mounted(),
          "failed mount preserves previous valid image");
    check(romfs.file_size("/hello.txt", size) == RomFsStatus::success && size == 5,
          "old image remains readable after failed mount");

    malformed = make_level3();
    put32(malformed, 0x2C + 24 + 4, 24);  // Child's sibling points to itself.
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "directory sibling cycle is rejected");
    malformed = make_level3();
    put32(malformed, 0x68 + 4, 0);  // Root file's sibling points to itself.
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "file sibling cycle is rejected");
    malformed = make_level3();
    put64(malformed, 0x68 + 8, std::numeric_limits<std::uint64_t>::max());
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "file data range overflow is rejected");
    malformed = make_level3();
    put32(malformed, 0x68 + 28, 6);
    write_utf16(malformed, 0x68 + 32, u"sub");
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "file and directory path collision is rejected");
    malformed = make_level3();
    put32(malformed, 0x68 + 28, 2050);
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "oversized metadata name is rejected");
    malformed = make_level3();
    put16(malformed, 0x68 + 32, 0xD800);
    check(romfs.mount(std::move(malformed)) == RomFsStatus::invalid_image,
          "unpaired UTF-16 surrogate is rejected");
    check(romfs.mount(Bytes(12, 0)) == RomFsStatus::invalid_image,
          "truncated header is rejected");

    romfs.unmount();
    check(!romfs.mounted() && romfs.file_count() == 0,
          "unmount releases image and index");
    std::cout << "RomFS Level 3 tests passed\n";
}
