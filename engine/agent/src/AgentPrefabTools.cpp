// Agent prefab tools: prefab_spawn places a whole prefab instance in the live world, checked first, all or nothing.

#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/JsonRead.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// Reads an optional WorldPosition64 param; false (with OutError) only when it is present and malformed.
bool ReadOptionalPosition(
    const nlohmann::json& Params,
    std::string_view Key,
    core::WorldPosition64& OutPosition,
    bool& OutPresent,
    std::string& OutError
) {
    OutPresent = false;
    const nlohmann::json* const Value = core::JsonFind(Params, Key);
    if (Value == nullptr || Value->is_null()) {
        return true;
    }
    std::string CoordinateError;
    if (!core::FieldCodec<core::WorldPosition64>::FromJson(*Value, OutPosition, CoordinateError)) {
        OutError = std::format("{}: {}", Key, CoordinateError);
        return false;
    }
    OutPresent = true;
    return true;
}

}  // namespace

bool AgentDispatcher::HandlePrefabSpawn(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    const nlohmann::json* const PrefabParam = core::JsonFind(Params, "prefab");
    const std::string* const PrefabText = (PrefabParam != nullptr) ? core::JsonAsString(*PrefabParam) : nullptr;
    if (PrefabText == nullptr) {
        OutError = "'prefab' must be a prefab path such as game://prefabs/projectile_ball.prefab.json";
        return false;
    }

    world::PendingPrefabSpawn Spawn{.Prefab = world::PrefabPath(*PrefabText)};
    const nlohmann::json* const UuidParam = core::JsonFind(Params, "uuid");
    if (UuidParam != nullptr && !UuidParam->is_null()) {
        const std::string* const UuidText = core::JsonAsString(*UuidParam);
        if (UuidText == nullptr || !core::Uuid::TryParse(*UuidText, Spawn.RootUuid) || !Spawn.RootUuid.IsValid()) {
            OutError = "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)";
            return false;
        }
    } else {
        // An instance placed by editing gets a random root Uuid (not the game's seeded sequence), like entity_spawn.
        Spawn.RootUuid = core::Uuid::NewRandom();
    }
    Spawn.Options.Name = core::JsonStringOr(Params, "name", "");
    const std::string ParentText = core::JsonStringOr(Params, "parent", "");
    if (!ParentText.empty() &&
        (!core::Uuid::TryParse(ParentText, Spawn.Options.Parent.Id) || !Spawn.Options.Parent.Id.IsValid())) {
        OutError = "invalid 'parent' format (expected the parent entity's uuid, 8-4-4-4-12 hex)";
        return false;
    }

    bool HasPosition = false;
    bool HasLookAt = false;
    core::WorldPosition64 LookAtTarget{};
    if (!ReadOptionalPosition(Params, "position", Spawn.Options.Position, HasPosition, OutError) ||
        !ReadOptionalPosition(Params, "look_at", LookAtTarget, HasLookAt, OutError)) {
        return false;
    }
    if (HasLookAt && Spawn.Options.Parent.IsSet()) {
        OutError = "look_at cannot be combined with parent: the root's rotation is relative to its parent";
        return false;
    }

    // Reads and checks the whole prefab and every instance Uuid before anything is created; a refusal leaves the world
    // untouched.
    if (!world::SpawnPrefabNow(WorldRef, Spawn, OutError)) {
        return false;
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    if (HasLookAt) {
        WorldRef.GetOrAdd<world::TransformComponent>(Root).SetLookAt(LookAtTarget);
    }
    WorldRef.SyncTransforms();

    // The spawn above cached the template.
    const std::shared_ptr<const world::PrefabTemplate> Template =
        WorldRef.GetPrefabs().Get(WorldRef, Spawn.Prefab, OutError);
    if (Template == nullptr) {
        return false;
    }
    nlohmann::json EntityUuids = nlohmann::json::array();
    for (const world::PrefabEntity& Entry : Template->Entities) {
        const core::Uuid InstanceUuid = world::MakePrefabInstanceUuid(Spawn.RootUuid, *Template, Entry.LocalUuid);
        const world::EntityId Created = WorldRef.FindEntityByUuid(InstanceUuid);
        TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Created);
        if (UndoJournal != nullptr) {
            UndoJournal->AfterEntitySpawned(WorldRef, Created);
        }
        EntityUuids.push_back(InstanceUuid.ToString());
    }

    PLANA_LOG_INFO(
        Agent,
        "Spawned prefab '{}' (root uuid={}, {} entities)",
        Spawn.Prefab.GetPath(),
        Spawn.RootUuid.ToString(),
        EntityUuids.size()
    );
    OutResult = WorldRef.SerializeEntity(Root, core::FieldFlags::Inspectable);
    OutResult["prefab"] = Spawn.Prefab.GetPath();
    OutResult["entity_uuids"] = std::move(EntityUuids);
    return true;
}

}  // namespace plana::agent
