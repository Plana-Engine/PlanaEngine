#pragma once

#include <concepts>
#include <functional>
#include <string>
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

enum class TuningWriteStart : u8 {
    CurrentValues,
    Defaults,
};

struct TuningSlot {
    std::type_index Type;
    std::string_view Name;
    const core::TypeDescriptor* Descriptor = nullptr;
    core::Json Defaults;
    // What the tuning's file holds, as last read or written; the defaults without a file.
    core::Json Saved;
    // Why the file could not be read; a save would write over what someone can still repair.
    std::string FileError;
    std::function<const void*(const World&)> Find;
    std::function<core::Result<void>(World&, const core::Json& Values, TuningWriteStart Start)> Write;
    std::function<core::Result<void>(const core::Json& Values)> Check;
    bool GameOwned = false;
    u64 Revision = 1;

    [[nodiscard]] bool IsViewOption(std::string_view Key) const;
};

}  // namespace plana::world
