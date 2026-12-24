#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

inline constexpr usize MaxJsonRpcFrameBytes = 64ULL * 1024ULL * 1024ULL;

[[nodiscard]] bool IsJsonRpcFramingHeader(std::string_view Line) noexcept;

enum class ContentLengthHeader : u8 {
    NotContentLength,
    Valid,
    Invalid,
};

[[nodiscard]] ContentLengthHeader ParseContentLengthHeader(std::string_view Line, usize& OutLength) noexcept;

// The one Content-Length among these lines. Empty when it is missing, repeated or not a usable number.
[[nodiscard]] std::optional<usize> ReadContentLength(std::string_view HeaderBlock) noexcept;

[[nodiscard]] bool ExtractJsonRpcMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders);
[[nodiscard]] std::string FrameJsonRpcMessage(std::string_view Body, bool UseHeaders);

}  // namespace plana::agent
