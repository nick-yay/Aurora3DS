#include <aurora/fs_archive.hpp>

#include <algorithm>
#include <cstring>
#include <utility>

namespace aurora {

bool ReadOnlyArchive::valid_path(const std::string& path) noexcept {
    if (path.size() < 2 || path.front() != '/' || path.back() == '/') return false;
    std::size_t start = 1;
    for (std::size_t i = 1; i <= path.size(); ++i) {
        if (i != path.size() && path[i] != '/') {
            if (path[i] == '\\' || path[i] == '\0') return false;
            continue;
        }
        const std::size_t length = i - start;
        if (length == 0 || (length == 1 && path[start] == '.') ||
            (length == 2 && path[start] == '.' && path[start + 1] == '.')) return false;
        start = i + 1;
    }
    return true;
}

FsStatus ReadOnlyArchive::add_file(const std::string& path, std::vector<std::uint8_t> bytes) {
    if (!valid_path(path)) return FsStatus::invalid_path;
    return files_.emplace(path, std::move(bytes)).second ? FsStatus::success : FsStatus::already_exists;
}

FsStatus ReadOnlyArchive::file_size(const std::string& path, std::uint64_t& size) const noexcept {
    if (!valid_path(path)) return FsStatus::invalid_path;
    const auto file = files_.find(path);
    if (file == files_.end()) return FsStatus::not_found;
    size = file->second.size();
    return FsStatus::success;
}

FsStatus ReadOnlyArchive::read(const std::string& path, std::uint64_t offset,
                               void* destination, std::size_t size,
                               std::size_t& read_size) const noexcept {
    if (!valid_path(path)) return FsStatus::invalid_path;
    if (size != 0 && destination == nullptr) return FsStatus::invalid_buffer;
    const auto file = files_.find(path);
    if (file == files_.end()) return FsStatus::not_found;
    if (offset >= file->second.size()) {
        read_size = 0;
        return FsStatus::success;
    }
    const auto start = static_cast<std::size_t>(offset);
    const auto count = std::min(size, file->second.size() - start);
    if (count != 0) std::memcpy(destination, file->second.data() + start, count);
    read_size = count;
    return FsStatus::success;
}

}  // namespace aurora
