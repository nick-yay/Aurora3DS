#pragma once

#include <cstddef>
#include <cstdint>

namespace aurora {

constexpr std::size_t kMaxIpcWords = 96;

enum class IpcParseStatus : std::uint8_t {
    success,
    null_buffer,
    reserved_bits_set,
    message_too_large,
    truncated_message,
};

struct IpcMessageView {
    std::uint16_t command_id = 0;
    std::uint8_t normal_parameter_count = 0;
    std::uint8_t translated_word_count = 0;
    const std::uint32_t* normal_parameters = nullptr;
    const std::uint32_t* translated_parameters = nullptr;
    std::size_t total_words = 0;
};

IpcParseStatus parse_ipc_message(const std::uint32_t* words,
                                 std::size_t available_words,
                                 IpcMessageView& out) noexcept;
std::uint32_t make_ipc_header(std::uint16_t command_id,
                              std::uint8_t normal_parameter_count,
                              std::uint8_t translated_word_count) noexcept;

}  // namespace aurora
