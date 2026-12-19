#pragma once

// Versioned user and config files (saves, save://settings.json, and config/*.json such as input_bindings.json) carry a
// "schema_version" and the engine brings an old one up to date in C++ when it reads it: players cannot run
// scripts/migrate_*.py. A format lists one step per change; step i turns version i+1 into version i+2, so the
// current version is always Steps.size() + 1 and adding a step is the only way to change it.
//   constexpr std::array<core::SchemaUpgradeStep, 1> SaveUpgradeSteps = {&RenameSceneKey};  // v1 -> v2
//   if (auto Upgraded = core::UpgradeSchemaVersion(Root, SaveUpgradeSteps); !Upgraded) { ... }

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
