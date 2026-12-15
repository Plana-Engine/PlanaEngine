#pragma once

#include <concepts>
#include <functional>
#include <optional>
#include <string_view>
#include <typeindex>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::world {

class World;

template <typename TuningType>
concept TuningResource =
    std::is_class_v<TuningType> && std::default_initializable<TuningType> && std::copyable<TuningType> && requires {
        { TuningType::TuningName } -> std::convertible_to<std::string_view>;
        { TuningType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

struct TuningSlot {
    std::type_index Type;
    std::string_view Name;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    std::function<core::Result<void>(World&, const core::Json& Values, bool OverDefaults)> Write;
    std::function<std::optional<core::Json>(const World&, const std::function<bool(void*)>& Edit)> EditCopy;
    bool GameOwned = false;
    u64 Revision = 1;
};

}  // namespace plana::world
