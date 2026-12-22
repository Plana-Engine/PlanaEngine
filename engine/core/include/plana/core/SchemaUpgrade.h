#pragma once

#include <span>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::core {

using SchemaUpgradeStep = Result<void> (*)(Json& Root);

[[nodiscard]] constexpr i32 CurrentSchemaVersion(std::span<const SchemaUpgradeStep> Steps) noexcept {
    return static_cast<i32>(Steps.size()) + 1;
}

[[nodiscard]] Result<void> UpgradeSchemaVersion(Json& Root, std::span<const SchemaUpgradeStep> Steps);

}  // namespace plana::core
