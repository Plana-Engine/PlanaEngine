#pragma once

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

[[nodiscard]] bool ExtractJsonRpcMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders);

}  // namespace plana::agent
