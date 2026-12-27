#pragma once

#include <span>
#include <string_view>

namespace plana::core {

// Empty when no known name is close.
[[nodiscard]] std::string_view FindClosestName(std::string_view Name, std::span<const std::string_view> Known);

}  // namespace plana::core
