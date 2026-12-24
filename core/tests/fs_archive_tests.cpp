#include <aurora/fs_archive.hpp>

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

namespace {
void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
}

int main() {
    using aurora::FsStatus;
    aurora::ReadOnlyArchive archive;
    check(archive.add_file("/data/test.bin", {1, 2, 3, 4}) == FsStatus::success,
          "add a file");
    check(archive.add_file("/data/test.bin", {9}) == FsStatus::already_exists,
          "duplicate file does not replace original");
    for (const std::string& bad : {std::string{}, std::string{"/"}, std::string{"data"},
                                   std::string{"/a/"}, std::string{"/a//b"},
                                   std::string{"/./b"}, std::string{"/a/../b"},
                                   std::string{"/a\\b"}, std::string{"/a\0b", 4}}) {
        check(archive.add_file(bad, {}) == FsStatus::invalid_path, "reject invalid paths");
    }
    std::uint64_t length = 99;
    check(archive.file_size("/data/test.bin", length) == FsStatus::success && length == 4,
          "file size reports original bytes");
    check(archive.file_size("/missing", length) == FsStatus::not_found && length == 4,
          "missing file preserves output size");
    std::array<unsigned char, 6> out{9, 9, 9, 9, 9, 9};
    std::size_t read = 77;
    check(archive.read("/data/test.bin", 1, out.data(), out.size(), read) == FsStatus::success &&
              read == 3 && out == std::array<unsigned char, 6>{2, 3, 4, 9, 9, 9},
          "read clips at EOF");
    check(archive.read("/data/test.bin", std::numeric_limits<std::uint64_t>::max(),
                       out.data(), out.size(), read) == FsStatus::success && read == 0,
          "large offsets do not overflow");
    check(archive.read("/data/test.bin", 0, nullptr, 0, read) == FsStatus::success && read == 0,
          "zero-byte read accepts a null buffer");
    read = 77;
    check(archive.read("/data/test.bin", 0, nullptr, 1, read) == FsStatus::invalid_buffer &&
              read == 77, "invalid buffer preserves output count");
    const auto before = out;
    check(archive.read("/missing", 0, out.data(), out.size(), read) == FsStatus::not_found &&
              read == 77 && out == before, "missing read preserves outputs");
    check(archive.add_file("/empty", {}) == FsStatus::success &&
              archive.read("/empty", 0, out.data(), out.size(), read) == FsStatus::success &&
              read == 0, "empty files return EOF");
    std::cout << "Read-only archive tests passed\n";
}
