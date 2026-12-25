#pragma once

#include <functional>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

// Lets a hash map with std::string keys be searched with a std::string_view, without making a string.
struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] usize operator()(std::string_view Text) const noexcept {
        return std::hash<std::string_view>{}(Text);
    }
};

}  // namespace plana::core
