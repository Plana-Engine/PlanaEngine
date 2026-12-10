// Agent prefab tools: prefab_spawn places a whole prefab instance in the live world, checked first, all or nothing.
// prefab_thumbnail renders one prefab framed by the active camera into a PNG. prefab_create saves an entity and its
// children as a new prefab file and turns them into an instance of it.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// Reads an optional WorldPosition64 param: empty when it is absent, InvalidData when it is malformed.
core::Result<std::optional<core::WorldPosition64>> ReadOptionalPosition(
    const core::Json& Params,
    std::string_view Key
) {
    const core::Json* const Value = Params.Find(Key);
    if (Value == nullptr || Value->IsNull()) {
        return std::optional<core::WorldPosition64>{};
    }
    core::WorldPosition64 Position{};
    std::string CoordinateError;
    if (!core::FieldCodec<core::WorldPosition64>::FromJson(*Value, Position, CoordinateError)) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", Key, CoordinateError));
    }
    return std::optional<core::WorldPosition64>{Position};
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

// Local bounds of a static mesh: built-in primitives from their geometry, cooked meshes from their header. A mesh that
// cannot be read leaves OutMin/OutMax as they are.
void ReadLocalMeshBounds(
    asset::AssetManager& Assets,
    const std::string& MeshPath,
    core::Vec3& OutMin,
    core::Vec3& OutMax
) {
    if (asset::IsBuiltinPrimitiveMeshPath(MeshPath)) {
        const asset::BuiltinPrimitiveMesh Mesh = asset::BuildBuiltinPrimitiveMesh(MeshPath);
        OutMin = core::Vec3{std::numeric_limits<f32>::max()};
        OutMax = core::Vec3{std::numeric_limits<f32>::lowest()};
        for (const asset::BuiltinPrimitiveVertex& Vertex : Mesh.Vertices) {
            OutMin = glm::min(OutMin, Vertex.Position);
            OutMax = glm::max(OutMax, Vertex.Position);
        }
        return;
    }
    const asset::MeshLease Lease = Assets.LoadMeshSync(MeshPath);
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease);
    if (Mesh == nullptr) {
        return;
    }
    OutMin = core::Vec3{Mesh->Header.BoundsMin[0], Mesh->Header.BoundsMin[1], Mesh->Header.BoundsMin[2]};
    OutMax = core::Vec3{Mesh->Header.BoundsMax[0], Mesh->Header.BoundsMax[1], Mesh->Header.BoundsMax[2]};
}

// World box around the visible static meshes of Entities (their GlobalTransform must be current). With no mesh at all
// it is a 1 m box around the first entity, so a prefab without a mesh still gets a view.
WorldBox ComputeVisibleBounds(
    world::World& WorldRef,
    asset::AssetManager& Assets,
    std::span<const world::EntityId> Entities
) {
    WorldBox Box;
    for (const world::EntityId Entity : Entities) {
        const auto* const Global = WorldRef.TryGet<world::GlobalTransformComponent>(Entity);
        const auto* const Mesh = WorldRef.TryGet<world::MeshComponent>(Entity);
        if (Global == nullptr || Mesh == nullptr || !WorldRef.IsVisible(Entity)) {
            continue;
        }
        const core::DVec3 Origin{Global->Position.X, Global->Position.Y, Global->Position.Z};
        // A mesh that cannot be read counts as a 1 m box.
        core::Vec3 LocalMin{-0.5f};
        core::Vec3 LocalMax{0.5f};
        ReadLocalMeshBounds(Assets, Mesh->MeshAssetPath, LocalMin, LocalMax);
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

core::Result<core::Json> AgentDispatcher::HandlePrefabSpawn(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    const core::Json* const PrefabParam = Params.Find("prefab");
    const std::string* const PrefabText = (PrefabParam != nullptr) ? PrefabParam->AsString() : nullptr;
    if (PrefabText == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'prefab' must be a prefab path such as game://prefabs/projectile_ball.prefab.json"
        );
    }

    world::PendingPrefabSpawn Spawn{.Prefab = world::PrefabPath(*PrefabText)};
    const core::Json* const UuidParam = Params.Find("uuid");
    if (UuidParam != nullptr && !UuidParam->IsNull()) {
        const std::string* const UuidText = UuidParam->AsString();
        if (UuidText == nullptr || !core::Uuid::TryParse(*UuidText, Spawn.RootUuid) || !Spawn.RootUuid.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
        }
    } else {
        // An instance placed by editing gets a random root Uuid (not the game's seeded sequence), like entity_spawn.
        Spawn.RootUuid = core::Uuid::NewRandom();
    }
    Spawn.Options.Name = Params.StringOr("name", "");
    const std::string ParentText = Params.StringOr("parent", "");
    if (!ParentText.empty() &&
        (!core::Uuid::TryParse(ParentText, Spawn.Options.Parent.Id) || !Spawn.Options.Parent.Id.IsValid())) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "invalid 'parent' format (expected the parent entity's uuid, 8-4-4-4-12 hex)"
        );
    }

    const core::Result<std::optional<core::WorldPosition64>> Position = ReadOptionalPosition(Params, "position");
    if (!Position) {
        return core::Fail(Position.error());
    }
    if (Position->has_value()) {
        Spawn.Options.Position = **Position;
    }
    const core::Result<std::optional<core::WorldPosition64>> LookAt = ReadOptionalPosition(Params, "look_at");
    if (!LookAt) {
        return core::Fail(LookAt.error());
    }
    const bool HasLookAt = LookAt->has_value();
    if (HasLookAt && Spawn.Options.Parent.IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at cannot be combined with parent: the root's rotation is relative to its parent"
        );
    }

    // Reads and checks the whole prefab and every instance Uuid before anything is created; a refusal leaves the world
    // untouched.
    if (std::string Error; !world::SpawnPrefabNow(WorldRef, Spawn, Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    if (HasLookAt) {
        WorldRef.GetOrAdd<world::TransformComponent>(Root).SetLookAt(**LookAt);
    }
    WorldRef.SyncTransforms();

    // The scene file gets the instance root only (loading brings in the rest); undoing the root's spawn despawns
    // the whole instance with it.
    TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Root);
    if (UndoJournal != nullptr) {
        UndoJournal->AfterEntitySpawned(WorldRef, Root);
    }
    core::Json EntityUuids = core::Json::MakeArray({Spawn.RootUuid.ToString()});
    for (const core::Uuid& Member : world::ListPrefabInstanceMembers(WorldRef, Root)) {
        EntityUuids.PushBack(Member.ToString());
    }

    PLANA_LOG_INFO(
        Agent,
        "Spawned prefab '{}' (root uuid={}, {} entities)",
        Spawn.Prefab.GetPath(),
        Spawn.RootUuid.ToString(),
        EntityUuids.Size()
    );
    core::Json Response = WorldRef.SerializeEntity(Root, core::FieldFlags::Inspectable);
    Response["prefab"] = Spawn.Prefab.GetPath();
    Response["entity_uuids"] = std::move(EntityUuids);
    return Response;
}

core::Result<core::Json> AgentDispatcher::HandlePrefabThumbnail(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string PrefabText = Params.StringOr("prefab", "");
    const std::string OutputPath = Params.StringOr("output_path", "");
    if (PrefabText.empty() || OutputPath.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'prefab' (a prefab path) and 'output_path' (such as 'captures/thumbnails/<name>.png') are required"
        );
    }
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "prefab_thumbnail needs rendering; start the engine with --render"
        );
    }
    const world::EntityId Camera = world::SelectActiveCamera(WorldRef).Entity;
    if (!Camera.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the scene has no camera to frame the prefab; load engine://scenes/prefab_thumbnail.scene.json"
        );
    }
    // Like every agent file path: only a logical path inside a writable VFS mount, never an absolute or '..' path.
    const std::string ResolvedOutput = TargetRuntime.GetVfs().ResolveMountedWritePath(OutputPath);
    if (ResolvedOutput.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' is not inside a writable VFS mount; use 'captures/<name>.png'", OutputPath)
        );
    }

    world::PendingPrefabSpawn Spawn{.Prefab = world::PrefabPath(PrefabText), .RootUuid = core::Uuid::NewRandom()};
    if (std::string Error; !world::SpawnPrefabNow(WorldRef, Spawn, Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    WorldRef.SyncTransforms();
    const std::vector<world::EntityId> Instance = WorldRef.CollectWithDescendants(Root);
    const WorldBox Box = ComputeVisibleBounds(WorldRef, TargetRuntime.GetAssetManager(), Instance);

    // Seen from the front (-Z side, the way a prefab faces), a little from the right and above, at the distance where
    // the bounding sphere just fits the vertical field of view.
    const core::DVec3 Center = (Box.Min + Box.Max) * 0.5;
    const f64 Radius = std::max(0.05, glm::length(Box.Max - Box.Min) * 0.5);
    const world::ProjectionComponent* const Projection = WorldRef.TryGet<world::ProjectionComponent>(Camera);
    const core::Degrees FovY = Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
    const f64 HalfFov = static_cast<f64>(core::ToRadians(FovY).Value) * 0.5;
    const f64 Distance = (Radius / std::sin(HalfFov)) * 1.05;
    const core::DVec3 ViewOffset = glm::normalize(core::DVec3{0.55, 0.45, -1.0}) * Distance;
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
        return core::Fail(core::ErrorCode::DeviceLost, "offscreen capture failed");
    }
    if (!render::SavePng(ResolvedOutput, Image, {})) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("Failed to save PNG to '{}'", OutputPath));
    }
    return core::Json{
        {"prefab", Spawn.Prefab.GetPath()},
        {"output_path", ResolvedOutput},
        {"width", Image.Width},
        {"height", Image.Height},
        {"bounds_min", {Box.Min.x, Box.Min.y, Box.Min.z}},
        {"bounds_max", {Box.Max.x, Box.Max.y, Box.Max.z}},
    };
}

core::Result<core::Json> AgentDispatcher::HandlePrefabCreate(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string PathText = Params.StringOr("path", "");
    core::Uuid RootUuid{};
    if (!core::Uuid::TryParse(Params.StringOr("uuid", ""), RootUuid) || !RootUuid.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'uuid' must be the uuid of the entity to save as a prefab (with its children)"
        );
    }
    if (const std::string Problem = world::CheckPrefabPathForm(PathText); !Problem.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, Problem);
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
    if (!WorldRef.IsAlive(Root)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no entity has uuid {}", RootUuid.ToString()));
    }
    const std::string Physical = TargetRuntime.GetVfs().ResolveMountedWritePath(PathText);
    if (Physical.empty()) {
        return core::Fail(core::ErrorCode::Refused, std::format("'{}' is not inside a writable VFS mount", PathText));
    }
    std::error_code FileError;
    if (std::filesystem::exists(platform::Utf8ToPath(Physical), FileError)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' already exists; pick a new path (an existing prefab is edited through its instances)",
                PathText
            )
        );
    }
    core::Json Prefab;
    if (std::string Error; !world::BuildPrefabFromEntities(WorldRef, Root, Prefab, Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }

    // The instance that replaces the selection keeps its uuid, name, placement and parent.
    world::PendingPrefabSpawn Spawn{.Prefab = world::PrefabPath(PathText), .RootUuid = RootUuid};
    if (const auto* const Placement = WorldRef.TryGet<world::TransformComponent>(Root)) {
        Spawn.Options.Position = Placement->Position;
        Spawn.Options.Rotation = Placement->Rotation;
        Spawn.Options.Scale = Placement->Scale;
    }
    if (const auto* const Parent = WorldRef.TryGet<world::ChildOfComponent>(Root)) {
        Spawn.Options.Parent = Parent->Parent;
    }
    if (const auto* const Name = WorldRef.TryGet<world::NameComponent>(Root)) {
        Spawn.Options.Name = Name->Name;
    }

    if (UndoJournal != nullptr) {
        UndoJournal->BeforePrefabFileWrite(Physical);
    }
    if (!TargetRuntime.GetVfs().WriteTextAtomic(PathText, core::ToCanonicalJsonText(Prefab))) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("could not write '{}'", PathText));
    }
    // The file must read back as a valid prefab before the selection becomes an instance of it.
    std::string ReadError;
    if (WorldRef.GetPrefabs().Get(WorldRef, Spawn.Prefab, ReadError) == nullptr) {
        std::filesystem::remove(platform::Utf8ToPath(Physical), FileError);
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("the new prefab does not read back, so nothing changed: {}", ReadError)
        );
    }

    const std::vector<world::EntityId> Selection = WorldRef.CollectWithDescendants(Root);
    for (const world::EntityId Entity : Selection) {
        if (UndoJournal != nullptr) {
            UndoJournal->BeforeEntityDestroyed(WorldRef, Entity);
        }
        TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Entity));
    }
    (void)WorldRef.Despawn(Root);
    if (std::string Error; !world::SpawnPrefabNow(WorldRef, Spawn, Error)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'{}' was written but the instance could not replace the selection (undo the reply to get it back): {}",
                PathText,
                Error
            )
        );
    }
    const world::EntityId Instance = WorldRef.FindEntityByUuid(RootUuid);
    WorldRef.SyncTransforms();
    // The scene keeps the instance root only; loading brings in the rest from the new file.
    TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Instance);
    if (UndoJournal != nullptr) {
        UndoJournal->AfterEntitySpawned(WorldRef, Instance);
    }

    core::Json EntityUuids = core::Json::MakeArray({RootUuid.ToString()});
    for (const core::Uuid& Member : world::ListPrefabInstanceMembers(WorldRef, Instance)) {
        EntityUuids.PushBack(Member.ToString());
    }
    PLANA_LOG_INFO(Agent, "Saved {} entities as prefab '{}'", Selection.size(), PathText);
    return core::Json{
        {"prefab", PathText},
        {"uuid", RootUuid.ToString()},
        {"entity_uuids", std::move(EntityUuids)},
    };
}

}  // namespace plana::agent
