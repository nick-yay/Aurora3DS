#include <aurora/romfs.hpp>

#include <algorithm>
#include <cstring>
#include <map>
#include <new>
#include <set>
#include <utility>
#include <vector>

namespace aurora {
namespace {

constexpr std::uint32_t kHeaderSize = 0x28;
constexpr std::uint32_t kNoEntry = 0xFFFFFFFFU;
constexpr std::uint32_t kDirectoryHeaderSize = 0x18;
constexpr std::uint32_t kFileHeaderSize = 0x20;
constexpr std::size_t kMaxNameBytes = 2048;
constexpr std::size_t kMaxPathBytes = 4096;
constexpr std::size_t kMaxIndexedEntries = 262144;
constexpr std::size_t kMaxRetainedPathBytes = 32U * 1024U * 1024U;

bool range_fits(std::uint64_t offset, std::uint64_t size,
                std::uint64_t limit) noexcept {
    return offset <= limit && size <= limit - offset;
}

bool read_u32(const std::vector<std::uint8_t>& bytes, std::uint64_t offset,
              std::uint32_t& value) noexcept {
    if (!range_fits(offset, 4, bytes.size())) return false;
    value = static_cast<std::uint32_t>(bytes[offset]) |
            (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
            (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
            (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
    return true;
}

bool read_u64(const std::vector<std::uint8_t>& bytes, std::uint64_t offset,
              std::uint64_t& value) noexcept {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    if (!read_u32(bytes, offset, low) || !read_u32(bytes, offset + 4, high)) return false;
    value = low | (static_cast<std::uint64_t>(high) << 32U);
    return true;
}

std::uint64_t padded_name_size(std::uint32_t byte_count) noexcept {
    return (static_cast<std::uint64_t>(byte_count) + 3U) & ~std::uint64_t{3};
}

bool append_utf8(std::string& output, std::uint32_t codepoint) {
    if (codepoint == 0 || codepoint == '/' || codepoint == '\\') return false;
    if (codepoint <= 0x7FU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFU) {
        output.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        output.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0x10FFFFU) {
        output.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        return false;
    }
    return true;
}

bool decode_name(const std::vector<std::uint8_t>& bytes, std::uint64_t offset,
                 std::uint32_t byte_count, std::string& output) {
    if ((byte_count & 1U) != 0 || byte_count > kMaxNameBytes ||
        !range_fits(offset, byte_count, bytes.size())) {
        return false;
    }
    std::string decoded;
    decoded.reserve(byte_count);
    for (std::uint32_t position = 0; position < byte_count; position += 2U) {
        const std::uint32_t first = bytes[offset + position] |
            (static_cast<std::uint32_t>(bytes[offset + position + 1U]) << 8U);
        std::uint32_t codepoint = first;
        if (first >= 0xD800U && first <= 0xDBFFU) {
            if (position + 4U > byte_count) return false;
            const std::uint32_t second = bytes[offset + position + 2U] |
                (static_cast<std::uint32_t>(bytes[offset + position + 3U]) << 8U);
            if (second < 0xDC00U || second > 0xDFFFU) return false;
            codepoint = 0x10000U + ((first - 0xD800U) << 10U) + (second - 0xDC00U);
            position += 2U;
        } else if (first >= 0xDC00U && first <= 0xDFFFU) {
            return false;
        }
        if (!append_utf8(decoded, codepoint)) return false;
    }
    if (decoded.empty() || decoded == "." || decoded == "..") return false;
    output = std::move(decoded);
    return true;
}

bool decode_record_name(const std::vector<std::uint8_t>& bytes,
                        std::uint64_t table_end, std::uint64_t record,
                        std::uint32_t fixed_size, std::uint32_t name_length,
                        std::string& output, std::uint64_t& record_end) {
    if (record > table_end || fixed_size > table_end - record) return false;
    const std::uint64_t name_offset = record + fixed_size;
    const std::uint64_t padded_size = padded_name_size(name_length);
    if (padded_size > table_end - name_offset ||
        !decode_name(bytes, name_offset, name_length, output)) return false;
    record_end = name_offset + padded_size;
    return true;
}

bool record_overlaps(std::map<std::uint64_t, std::uint64_t>& ranges,
                     std::uint64_t begin, std::uint64_t end) {
    const auto next = ranges.lower_bound(begin);
    if (next != ranges.end() && next->first < end) return true;
    if (next != ranges.begin() && std::prev(next)->second > begin) return true;
    ranges.emplace_hint(next, begin, end);
    return false;
}

}  // namespace

RomFsStatus RomFsImage::mount(std::vector<std::uint8_t> level3) noexcept {
    if (level3.size() > max_image_bytes) return RomFsStatus::invalid_image;
    try {
        RomFsImage candidate;
        candidate.image_ = std::move(level3);
        const RomFsStatus status = candidate.build_index();
        if (status != RomFsStatus::success) return status;
        image_.swap(candidate.image_);
        files_.swap(candidate.files_);
        mounted_ = true;
        return RomFsStatus::success;
    } catch (...) {
        return RomFsStatus::allocation_failure;
    }
}

void RomFsImage::unmount() noexcept {
    std::vector<std::uint8_t>().swap(image_);
    files_.clear();
    mounted_ = false;
}

RomFsStatus RomFsImage::build_index() {
    if (image_.size() < kHeaderSize) return RomFsStatus::invalid_image;
    std::uint32_t header_size = 0;
    std::uint32_t dir_hash_offset = 0;
    std::uint32_t dir_hash_size = 0;
    std::uint32_t dir_meta_offset = 0;
    std::uint32_t dir_meta_size = 0;
    std::uint32_t file_hash_offset = 0;
    std::uint32_t file_hash_size = 0;
    std::uint32_t file_meta_offset = 0;
    std::uint32_t file_meta_size = 0;
    std::uint32_t data_offset = 0;
    if (!read_u32(image_, 0x00, header_size) ||
        !read_u32(image_, 0x04, dir_hash_offset) ||
        !read_u32(image_, 0x08, dir_hash_size) ||
        !read_u32(image_, 0x0C, dir_meta_offset) ||
        !read_u32(image_, 0x10, dir_meta_size) ||
        !read_u32(image_, 0x14, file_hash_offset) ||
        !read_u32(image_, 0x18, file_hash_size) ||
        !read_u32(image_, 0x1C, file_meta_offset) ||
        !read_u32(image_, 0x20, file_meta_size) ||
        !read_u32(image_, 0x24, data_offset) || header_size != kHeaderSize ||
        dir_hash_offset != header_size) {
        return RomFsStatus::invalid_image;
    }

    const std::uint64_t dir_hash_end = std::uint64_t{dir_hash_offset} + dir_hash_size;
    const std::uint64_t dir_meta_end = std::uint64_t{dir_meta_offset} + dir_meta_size;
    const std::uint64_t file_hash_end = std::uint64_t{file_hash_offset} + file_hash_size;
    const std::uint64_t file_meta_end = std::uint64_t{file_meta_offset} + file_meta_size;
    if (dir_meta_offset != dir_hash_end || file_hash_offset != dir_meta_end ||
        file_meta_offset != file_hash_end || dir_meta_size < kDirectoryHeaderSize ||
        (dir_hash_size & 3U) != 0 || (file_hash_size & 3U) != 0 ||
        data_offset < file_meta_end || data_offset > image_.size() ||
        (data_offset & 0xFU) != 0 || dir_meta_end > image_.size() ||
        file_meta_end > image_.size()) {
        return RomFsStatus::invalid_image;
    }

    struct PendingDirectory {
        std::uint32_t offset;
        std::uint32_t expected_parent;
        std::string path;
    };
    std::vector<PendingDirectory> pending;
    std::set<std::uint32_t> queued_directories;
    std::set<std::uint32_t> seen_files;
    std::set<std::string> directory_paths;
    std::map<std::uint64_t, std::uint64_t> directory_records;
    std::map<std::uint64_t, std::uint64_t> file_records;
    std::size_t indexed_entries = 1;
    std::size_t retained_path_bytes = 0;
    pending.push_back({0, 0, {}});
    queued_directories.insert(0);

    while (!pending.empty()) {
        PendingDirectory directory = std::move(pending.back());
        pending.pop_back();
        const std::uint64_t record = std::uint64_t{dir_meta_offset} + directory.offset;
        if ((directory.offset & 3U) != 0 || directory.offset >= dir_meta_size ||
            !range_fits(record, kDirectoryHeaderSize, dir_meta_end)) {
            return RomFsStatus::invalid_image;
        }
        std::uint32_t parent = 0;
        std::uint32_t sibling = 0;
        std::uint32_t first_child = 0;
        std::uint32_t first_file = 0;
        std::uint32_t hash_next = 0;
        std::uint32_t name_length = 0;
        if (!read_u32(image_, record, parent) || !read_u32(image_, record + 4, sibling) ||
            !read_u32(image_, record + 8, first_child) ||
            !read_u32(image_, record + 12, first_file) ||
            !read_u32(image_, record + 16, hash_next) ||
            !read_u32(image_, record + 20, name_length) ||
            parent != directory.expected_parent) {
            return RomFsStatus::invalid_image;
        }
        (void)sibling;
        (void)hash_next;
        std::string own_name;
        std::uint64_t record_end = 0;
        if (directory.offset == 0) {
            if (name_length != 0) return RomFsStatus::invalid_image;
            record_end = record + kDirectoryHeaderSize;
        } else if (!decode_record_name(image_, dir_meta_end, record,
                                       kDirectoryHeaderSize, name_length,
                                       own_name, record_end)) {
            return RomFsStatus::invalid_image;
        }
        if (record_overlaps(directory_records, record, record_end)) {
            return RomFsStatus::invalid_image;
        }

        if (first_file != kNoEntry) {
            std::uint32_t file_offset = first_file;
            while (file_offset != kNoEntry) {
                if ((file_offset & 3U) != 0 || file_offset >= file_meta_size ||
                    !seen_files.insert(file_offset).second) {
                    return RomFsStatus::invalid_image;
                }
                const std::uint64_t file_record = std::uint64_t{file_meta_offset} + file_offset;
                if (!range_fits(file_record, kFileHeaderSize, file_meta_end)) {
                    return RomFsStatus::invalid_image;
                }
                std::uint32_t file_parent = 0;
                std::uint32_t next_file = 0;
                std::uint64_t data_relative = 0;
                std::uint64_t file_size = 0;
                std::uint32_t file_hash_next = 0;
                std::uint32_t file_name_length = 0;
                if (!read_u32(image_, file_record, file_parent) ||
                    !read_u32(image_, file_record + 4, next_file) ||
                    !read_u64(image_, file_record + 8, data_relative) ||
                    !read_u64(image_, file_record + 16, file_size) ||
                    !read_u32(image_, file_record + 24, file_hash_next) ||
                    !read_u32(image_, file_record + 28, file_name_length) ||
                    file_parent != directory.offset ||
                    !range_fits(data_relative, file_size, image_.size() - data_offset)) {
                    return RomFsStatus::invalid_image;
                }
                (void)file_hash_next;
                std::string file_name;
                std::uint64_t file_end = 0;
                if (!decode_record_name(image_, file_meta_end, file_record,
                                        kFileHeaderSize, file_name_length,
                                        file_name, file_end) ||
                    record_overlaps(file_records, file_record, file_end)) {
                    return RomFsStatus::invalid_image;
                }
                std::string full_path = directory.path;
                full_path.push_back('/');
                full_path += file_name;
                if (full_path.size() > kMaxPathBytes ||
                    indexed_entries >= kMaxIndexedEntries ||
                    full_path.size() > kMaxRetainedPathBytes - retained_path_bytes ||
                    directory_paths.count(full_path) != 0) {
                    return RomFsStatus::invalid_image;
                }
                ++indexed_entries;
                retained_path_bytes += full_path.size();
                if (!files_.emplace(std::move(full_path),
                                    FileRange{std::uint64_t{data_offset} + data_relative,
                                              file_size}).second) {
                    return RomFsStatus::invalid_image;
                }
                file_offset = next_file;
            }
        }

        if (first_child != kNoEntry) {
            std::vector<PendingDirectory> children;
            std::uint32_t child_offset = first_child;
            while (child_offset != kNoEntry) {
                if ((child_offset & 3U) != 0 || child_offset >= dir_meta_size ||
                    !queued_directories.insert(child_offset).second) {
                    return RomFsStatus::invalid_image;
                }
                const std::uint64_t child_record = std::uint64_t{dir_meta_offset} + child_offset;
                if (!range_fits(child_record, kDirectoryHeaderSize, dir_meta_end)) {
                    return RomFsStatus::invalid_image;
                }
                std::uint32_t child_parent = 0;
                std::uint32_t next_sibling = 0;
                std::uint32_t child_name_length = 0;
                if (!read_u32(image_, child_record, child_parent) ||
                    !read_u32(image_, child_record + 4, next_sibling) ||
                    !read_u32(image_, child_record + 20, child_name_length) ||
                    child_parent != directory.offset) {
                    return RomFsStatus::invalid_image;
                }
                std::string child_name;
                std::uint64_t child_end = 0;
                if (!decode_record_name(image_, dir_meta_end, child_record,
                                        kDirectoryHeaderSize, child_name_length,
                                        child_name, child_end)) {
                    return RomFsStatus::invalid_image;
                }
                std::string child_path = directory.path;
                child_path.push_back('/');
                child_path += child_name;
                if (child_path.size() > kMaxPathBytes ||
                    indexed_entries >= kMaxIndexedEntries ||
                    child_path.size() > kMaxRetainedPathBytes - retained_path_bytes ||
                    files_.count(child_path) != 0 ||
                    !directory_paths.insert(child_path).second) {
                    return RomFsStatus::invalid_image;
                }
                ++indexed_entries;
                retained_path_bytes += child_path.size();
                children.push_back({child_offset, directory.offset, std::move(child_path)});
                child_offset = next_sibling;
                if (children.size() > dir_meta_size / kDirectoryHeaderSize) {
                    return RomFsStatus::invalid_image;
                }
            }
            for (PendingDirectory& child : children) {
                pending.push_back(std::move(child));
            }
        }
    }
    return RomFsStatus::success;
}

bool RomFsImage::valid_path(const std::string& path) noexcept {
    if (path.size() < 2 || path.size() > kMaxPathBytes ||
        path.front() != '/' || path.back() == '/') return false;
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

RomFsStatus RomFsImage::file_size(const std::string& path,
                                  std::uint64_t& size) const noexcept {
    if (!mounted_) return RomFsStatus::invalid_image;
    if (!valid_path(path)) return RomFsStatus::invalid_path;
    const auto found = files_.find(path);
    if (found == files_.end()) return RomFsStatus::not_found;
    size = found->second.size;
    return RomFsStatus::success;
}

RomFsStatus RomFsImage::read(const std::string& path, std::uint64_t offset,
                             void* destination, std::size_t size,
                             std::size_t& read_size) const noexcept {
    if (!mounted_) return RomFsStatus::invalid_image;
    if (!valid_path(path)) return RomFsStatus::invalid_path;
    if (size != 0 && destination == nullptr) return RomFsStatus::invalid_buffer;
    const auto found = files_.find(path);
    if (found == files_.end()) return RomFsStatus::not_found;
    const FileRange file = found->second;
    if (offset >= file.size) {
        read_size = 0;
        return RomFsStatus::success;
    }
    const std::uint64_t start = file.offset + offset;
    const std::size_t count = static_cast<std::size_t>(
        std::min<std::uint64_t>(size, file.size - offset));
    if (count != 0) std::memcpy(destination, image_.data() + start, count);
    read_size = count;
    return RomFsStatus::success;
}

}  // namespace aurora
