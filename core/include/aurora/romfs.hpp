#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace aurora {

enum class RomFsStatus {
    success,
    invalid_image,
    invalid_path,
    not_found,
    invalid_buffer,
    allocation_failure,
};

// Reader for a plaintext RomFS Level 3 image. It does not decode IVFC,
// decrypt NCCH content, or verify hash-tree integrity.
class RomFsImage final {
public:
    static constexpr std::size_t max_image_bytes = 256U * 1024U * 1024U;

    // Mount is transactional. A bad image leaves the previous image mounted.
    RomFsStatus mount(std::vector<std::uint8_t> level3) noexcept;
    void unmount() noexcept;
    bool mounted() const noexcept { return mounted_; }
    std::size_t file_count() const noexcept { return files_.size(); }

    RomFsStatus file_size(const std::string& path, std::uint64_t& size) const noexcept;
    // Reads a file by absolute UTF-8 path. At or beyond EOF, returns success
    // and zero bytes. On error, read_size and destination remain unchanged.
    RomFsStatus read(const std::string& path, std::uint64_t offset,
                     void* destination, std::size_t size,
                     std::size_t& read_size) const noexcept;

private:
    struct FileRange {
        std::uint64_t offset;
        std::uint64_t size;
    };

    RomFsStatus build_index();
    static bool valid_path(const std::string& path) noexcept;

    std::vector<std::uint8_t> image_;
    std::map<std::string, FileRange> files_;
    bool mounted_ = false;
};

}  // namespace aurora
