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

// The config file of a world tuning resource (plana/world/TuningResource.h), named by its TuningName:
// engine://config/<TuningName>.json, a game's game://config/<TuningName>.json. It holds one set of values, and a field
// missing from it takes the code default: {"schema_version": 1, "values": {fields}}.
[[nodiscard]] std::string TuningConfigPath(const TuningSlot& Slot);
// The tuning resource whose config file is LogicalPath; null when none is.
[[nodiscard]] const TuningSlot* FindTuningByConfigPath(const World& Source, std::string_view LogicalPath);

// The tuning's values in its file format: what its file, a replay and an AI chat undo keep.
[[nodiscard]] core::Json TuningFileJson(const World& Source, std::string_view Name);
// Writes a whole file's values over the code defaults (World::ReplaceTuning), all or nothing.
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

// {"revision", "config": the file format} of one tuning; InspectTunings has one per tuning, keyed by name (agent
// subsystem_inspect tuning, tuning_patch's answer).
[[nodiscard]] core::Json InspectTuning(const World& Source, std::string_view Name);
[[nodiscard]] core::Json InspectTunings(const World& Source);

}  // namespace plana::world
