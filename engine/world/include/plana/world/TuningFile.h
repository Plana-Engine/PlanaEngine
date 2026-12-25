#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;
struct TuningSlot;

[[nodiscard]] std::span<const core::SchemaUpgradeStep> GetTuningFileUpgradeSteps() noexcept;
[[nodiscard]] i32 GetTuningFileSchemaVersion() noexcept;

[[nodiscard]] std::string TuningFilePath(const TuningSlot& Slot);
// Where games made before the tuning/ folder keep the file.
[[nodiscard]] std::string OldTuningFilePath(const TuningSlot& Slot);
[[nodiscard]] const TuningSlot* FindTuningByFilePath(const World& Source, std::string_view LogicalPath);

[[nodiscard]] core::Json TuningFileJson(const World& Source, std::string_view Name);
[[nodiscard]] core::Result<void> ReplaceTuningFromFileJson(
    World& Target,
    std::string_view Name,
    core::Json FileJson,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
);
[[nodiscard]] core::Result<void> ReplaceTuningFromFileJson(World& Target, std::string_view Name, core::Json FileJson);
[[nodiscard]] core::Result<void> LoadTuningFile(
    World& Target,
    std::string_view Name,
    const platform::VirtualFileSystem& Vfs,
    std::string_view Path
);
[[nodiscard]] core::Result<void> CheckTuningFileJson(const TuningSlot& Slot, core::Json FileJson);
[[nodiscard]] core::Result<void> SaveTuningFile(
    World& Source,
    std::string_view Name,
    platform::VirtualFileSystem& Vfs,
    std::string_view Path
);

// The fields whose value the tuning's file would not give back.
[[nodiscard]] core::Json FindUnsavedTuningFields(const World& Source, const TuningSlot& Slot);

[[nodiscard]] core::Json InspectTuning(const World& Source, std::string_view Name);

}  // namespace plana::world
