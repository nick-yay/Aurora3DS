#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace aurora {

// Host-independent, read-only virtual archive. This is a storage primitive,
// not a parser for 3DS ROMFS images or an implementation of FS:USER IPC.
// It is a flat path map and does not validate file/directory conflicts.
enum class FsStatus { success, invalid_path, already_exists, not_found, invalid_buffer };

class ReadOnlyArchive final {
public:
    // Paths are absolute, slash-separated byte strings. Empty components,
    // dot segments, backslashes, and embedded NULs are rejected.
    FsStatus add_file(const std::string& path, std::vector<std::uint8_t> bytes);
    FsStatus file_size(const std::string& path, std::uint64_t& size) const noexcept;
    // At or past EOF, succeeds with zero bytes. On error, read_size and the
    // destination are unchanged; a null destination is valid only for size 0.
    FsStatus read(const std::string& path, std::uint64_t offset, void* destination,
                  std::size_t size, std::size_t& read_size) const noexcept;

private:
    static bool valid_path(const std::string& path) noexcept;
    std::map<std::string, std::vector<std::uint8_t>> files_;
};

}  // namespace aurora
