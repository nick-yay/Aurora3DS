#include <aurora/ipc.hpp>

namespace aurora {

IpcParseStatus parse_ipc_message(const std::uint32_t* words,
                                 std::size_t available_words,
                                 IpcMessageView& out) noexcept {
    if (words == nullptr || available_words == 0) {
        return IpcParseStatus::null_buffer;
    }
    const std::uint32_t header = words[0];
    if ((header & 0x0000F000U) != 0) {
        return IpcParseStatus::reserved_bits_set;
    }
    const auto normal_count = static_cast<std::uint8_t>((header >> 6U) & 0x3FU);
    const auto translated_count = static_cast<std::uint8_t>(header & 0x3FU);
    const std::size_t total_words =
        1U + static_cast<std::size_t>(normal_count) + translated_count;
    if (total_words > kMaxIpcWords) {
        return IpcParseStatus::message_too_large;
    }
    if (total_words > available_words) {
        return IpcParseStatus::truncated_message;
    }

    IpcMessageView candidate{};
    candidate.command_id = static_cast<std::uint16_t>(header >> 16U);
    candidate.normal_parameter_count = normal_count;
    candidate.translated_word_count = translated_count;
    candidate.normal_parameters = words + 1U;
    candidate.translated_parameters = words + 1U + normal_count;
    candidate.total_words = total_words;
    out = candidate;
    return IpcParseStatus::success;
}

std::uint32_t make_ipc_header(std::uint16_t command_id,
                              std::uint8_t normal_parameter_count,
                              std::uint8_t translated_word_count) noexcept {
    if (normal_parameter_count > 0x3FU || translated_word_count > 0x3FU) {
        return 0;
    }
    return (static_cast<std::uint32_t>(command_id) << 16U) |
           (static_cast<std::uint32_t>(normal_parameter_count) << 6U) |
           translated_word_count;
}

}  // namespace aurora
