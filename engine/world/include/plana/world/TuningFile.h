#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;
struct TuningSlot;

[[nodiscard]] std::string TuningConfigPath(const TuningSlot& Slot);
[[nodiscard]] const TuningSlot* FindTuningByConfigPath(const World& Source, std::string_view LogicalPath);

[[nodiscard]] core::Json TuningFileJson(const World& Source, std::string_view Name);
[[nodiscard]] core::Result<void> ReplaceTuningFromFileJson(
    World& Target,
    std::string_view Name,
    const core::Json& FileJson
);
[[nodiscard]] core::Result<void> LoadTuningFile(
    World& Target,
    std::string_view Name,
    const platform::VirtualFileSystem& Vfs,
    std::string_view Path
);
[[nodiscard]] core::Result<void> SaveTuningFile(
    const World& Source,
    std::string_view Name,
    platform::VirtualFileSystem& Vfs,
    std::string_view Path
);

[[nodiscard]] core::Json InspectTuning(const World& Source, std::string_view Name);

}  // namespace plana::world
