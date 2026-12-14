#pragma once

// Player files (saves, and later settings and input bindings) outlive the build that wrote them, so each carries a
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

// Turns a JSON object of one version into the next, in place; a failure names what it could not convert.
using SchemaUpgradeStep = Result<void> (*)(Json& Root);

// The version a format with these steps writes.
[[nodiscard]] constexpr i32 CurrentSchemaVersion(std::span<const SchemaUpgradeStep> Steps) noexcept {
    return static_cast<i32>(Steps.size()) + 1;
}

// Brings Root ("schema_version" N) up to CurrentSchemaVersion(Steps) by running steps N-1 onwards, and writes the new
// version into it. A Root that is not an object or has no positive integer version is InvalidData; a version newer
// than this build knows is Unsupported (written by a newer build). Root is left as it was on failure.
[[nodiscard]] Result<void> UpgradeSchemaVersion(Json& Root, std::span<const SchemaUpgradeStep> Steps);

}  // namespace plana::core
