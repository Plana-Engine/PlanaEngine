// Agent prefab tools: prefab.spawn places a whole prefab instance in the live world, checked first, all or nothing.
// prefab.thumbnail renders one prefab framed by the active camera into a PNG.

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "AgentPaths.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/JsonRead.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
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

// Smallest box around every point added, in world meters.
struct WorldBox {
    core::DVec3 Min{std::numeric_limits<f64>::max()};
    core::DVec3 Max{std::numeric_limits<f64>::lowest()};

    void Add(const core::DVec3& Point) {
        Min = glm::min(Min, Point);
        Max = glm::max(Max, Point);
    }
    [[nodiscard]] bool IsEmpty() const {
        return Min.x > Max.x;
    }
};

// Local bounds of a static mesh: built-in primitives from their geometry, cooked meshes from their header. False when
// the mesh cannot be read.
bool ReadLocalMeshBounds(
    asset::AssetManager& Assets,
    const std::string& MeshPath,
    core::Vec3& OutMin,
    core::Vec3& OutMax
) {
    if (asset::IsBuiltinPrimitiveMeshPath(MeshPath)) {
        const asset::BuiltinPrimitiveMesh Mesh = asset::BuildBuiltinPrimitiveMesh(MeshPath);
        if (Mesh.Vertices.empty()) {
            return false;
        }
        OutMin = core::Vec3{std::numeric_limits<f32>::max()};
        OutMax = core::Vec3{std::numeric_limits<f32>::lowest()};
        for (const asset::BuiltinPrimitiveVertex& Vertex : Mesh.Vertices) {
            OutMin = glm::min(OutMin, Vertex.Position);
            OutMax = glm::max(OutMax, Vertex.Position);
        }
        return true;
    }
    const asset::MeshLease Lease = Assets.LoadMeshSync(MeshPath);
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease);
    if (Mesh == nullptr) {
        return false;
    }
    OutMin = core::Vec3{Mesh->Header.BoundsMin[0], Mesh->Header.BoundsMin[1], Mesh->Header.BoundsMin[2]};
    OutMax = core::Vec3{Mesh->Header.BoundsMax[0], Mesh->Header.BoundsMax[1], Mesh->Header.BoundsMax[2]};
    return true;
}

// World box around the visible static meshes of Entities (their GlobalTransform must be current). Entities without one
// add a 1 m box around their position, so a prefab with no mesh still gets a view.
WorldBox ComputeVisibleBounds(
    world::World& WorldRef,
    asset::AssetManager& Assets,
    std::span<const world::EntityId> Entities
) {
    WorldBox Box;
    for (const world::EntityId Entity : Entities) {
        const world::GlobalTransformComponent* const Global = WorldRef.TryGet<world::GlobalTransformComponent>(Entity);
        if (Global == nullptr) {
            continue;
        }
        const core::DVec3 Origin{Global->Position.X, Global->Position.Y, Global->Position.Z};
        const world::StaticMeshComponent* const Mesh = WorldRef.TryGet<world::StaticMeshComponent>(Entity);
        core::Vec3 LocalMin{-0.5f};
        core::Vec3 LocalMax{0.5f};
        const bool HasMesh =
            Mesh != nullptr && Mesh->Visible && ReadLocalMeshBounds(Assets, Mesh->MeshAssetPath, LocalMin, LocalMax);
        if (!HasMesh) {
            if (Mesh == nullptr) {
                continue;
            }
            LocalMin = core::Vec3{-0.5f};
            LocalMax = core::Vec3{0.5f};
        }
        for (u32 Corner = 0; Corner < 8u; ++Corner) {
            const core::Vec3 Local{
                (Corner & 1u) != 0u ? LocalMax.x : LocalMin.x,
                (Corner & 2u) != 0u ? LocalMax.y : LocalMin.y,
                (Corner & 4u) != 0u ? LocalMax.z : LocalMin.z,
            };
            Box.Add(Origin + core::DVec3(Global->Rotation * (Global->Scale * Local)));
        }
    }
    if (Box.IsEmpty() && !Entities.empty()) {
        if (const auto* const Global = WorldRef.TryGet<world::GlobalTransformComponent>(Entities.front())) {
            const core::DVec3 Origin{Global->Position.X, Global->Position.Y, Global->Position.Z};
            Box.Add(Origin - core::DVec3{0.5});
            Box.Add(Origin + core::DVec3{0.5});
        }
    }
    return Box;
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
        // An instance placed by editing gets a random root Uuid (not the game's seeded sequence), like entity.spawn.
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

bool AgentDispatcher::HandlePrefabThumbnail(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string PrefabText = core::JsonStringOr(Params, "prefab", "");
    const std::string OutputPath = core::JsonStringOr(Params, "output_path", "");
    if (PrefabText.empty() || OutputPath.empty()) {
        OutError = "'prefab' (a prefab path) and 'output_path' (such as 'captures/thumbnails/<name>.png') are required";
        return false;
    }
    if (!TargetRuntime.IsGraphicsActive()) {
        OutError = "prefab.thumbnail needs rendering; start the engine with --render";
        return false;
    }
    const world::EntityId Camera = TargetRuntime.FindActiveCamera();
    const world::CameraComponent* const CameraSettings =
        Camera.IsValid() ? WorldRef.TryGet<world::CameraComponent>(Camera) : nullptr;
    if (CameraSettings == nullptr || WorldRef.TryGet<world::TransformComponent>(Camera) == nullptr) {
        OutError = "the scene has no camera to frame the prefab; load engine://scenes/prefab_thumbnail.scene.json";
        return false;
    }
    const std::string ResolvedOutput = ResolveAgentWritePath(TargetRuntime, OutputPath, OutError);
    if (ResolvedOutput.empty()) {
        return false;
    }

    world::PendingPrefabSpawn Spawn{.Prefab = world::PrefabPath(PrefabText), .RootUuid = core::Uuid::NewRandom()};
    if (!world::SpawnPrefabNow(WorldRef, Spawn, OutError)) {
        return false;
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    WorldRef.SyncTransforms();
    const std::vector<world::EntityId> Instance = WorldRef.CollectWithDescendants(Root);
    const WorldBox Box = ComputeVisibleBounds(WorldRef, TargetRuntime.GetAssetManager(), Instance);

    // Seen from the front (+Z side, the way a prefab faces), a little from the right and above, at the distance where
    // the bounding sphere just fits the vertical field of view.
    const core::DVec3 Center = (Box.Min + Box.Max) * 0.5;
    const f64 Radius = std::max(0.05, glm::length(Box.Max - Box.Min) * 0.5);
    const f64 HalfFov = static_cast<f64>(core::ToRadians(CameraSettings->FovYDegrees).Value) * 0.5;
    const f64 Distance = (Radius / std::sin(HalfFov)) * 1.05;
    const core::DVec3 ViewOffset = glm::normalize(core::DVec3{-0.55, 0.45, 1.0}) * Distance;
    const world::TransformComponent SavedCamera = *WorldRef.TryGet<world::TransformComponent>(Camera);
    world::TransformComponent& CameraTransform = *WorldRef.TryGet<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64(Center + ViewOffset);
    CameraTransform.SetLookAt(core::WorldPosition64(Center));
    WorldRef.SyncTransforms();

    render::ImageRgba8 Image{};
    const bool Captured = TargetRuntime.RenderAndCaptureOffscreen(Image);

    // The world is left as it was: the instance goes and the camera moves back.
    *WorldRef.TryGet<world::TransformComponent>(Camera) = SavedCamera;
    (void)WorldRef.Despawn(Root);
    WorldRef.SyncTransforms();

    if (!Captured) {
        OutError = "offscreen capture failed";
        return false;
    }
    if (!render::SavePng(ResolvedOutput, Image, {})) {
        OutError = std::format("Failed to save PNG to '{}'", OutputPath);
        return false;
    }
    OutResult = nlohmann::json{
        {"prefab", Spawn.Prefab.GetPath()},
        {"output_path", ResolvedOutput},
        {"width", Image.Width},
        {"height", Image.Height},
        {"bounds_min", {Box.Min.x, Box.Min.y, Box.Min.z}},
        {"bounds_max", {Box.Max.x, Box.Max.y, Box.Max.z}},
    };
    return true;
}

}  // namespace plana::agent
