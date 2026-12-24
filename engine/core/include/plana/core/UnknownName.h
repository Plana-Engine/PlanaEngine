#pragma once

#include <span>
#include <string>
#include <string_view>

namespace plana::core {

// "unknown key 'wieght' (known: clip, weight)"; from a long list it also names the closest one.
[[nodiscard]] std::string DescribeUnknownName(
    std::string_view What,
    std::string_view Name,
    std::span<const std::string_view> Known
);

}  // namespace plana::core
