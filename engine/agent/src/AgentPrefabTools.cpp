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

#include "AgentToolParams.h"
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
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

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
        core::Vec3 LocalMin{-0.5f};
        core::Vec3 LocalMax{0.5f};
        ReadLocalMeshBounds(Assets, Mesh->MeshAssetPath.GetPath(), LocalMin, LocalMax);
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

const core::TypeDescriptor& PrefabSpawnParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PrefabSpawnParams>("PrefabSpawnParams")
            .Field("Prefab", &PrefabSpawnParams::Prefab)
            .Required()
            .Describe("A prefab path such as game://prefabs/projectile_ball.prefab.json")
            .Field("Name", &PrefabSpawnParams::Name)
            .Field("Uuid", &PrefabSpawnParams::Uuid)
            .Describe("The root's uuid; empty picks a new random one")
            .Field("Parent", &PrefabSpawnParams::Parent)
            .Describe("The parent entity's uuid")
            .Field("Position", &PrefabSpawnParams::Position)
            .Field("LookAt", &PrefabSpawnParams::LookAt)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PrefabCreateParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabCreateParams>("PrefabCreateParams")
                                                       .Field("Uuid", &PrefabCreateParams::Uuid)
                                                       .Required()
                                                       .Describe("The entity to save as a prefab, with its children")
                                                       .Field("Path", &PrefabCreateParams::Path)
                                                       .Required()
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& PrefabThumbnailParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabThumbnailParams>("PrefabThumbnailParams")
                                                       .Field("Prefab", &PrefabThumbnailParams::Prefab)
                                                       .Required()
                                                       .Field("OutputPath", &PrefabThumbnailParams::OutputPath)
                                                       .Required()
                                                       .Describe("Such as 'capture/thumbnails/<name>.png'")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> AgentDispatcher::HandlePrefabSpawn(const PrefabSpawnParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(Params.Prefab)};
    if (Params.Uuid.empty()) {
        Spawn.RootUuid = core::Uuid::NewRandom();
    } else if (!core::Uuid::TryParse(Params.Uuid, Spawn.RootUuid) || !Spawn.RootUuid.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    Spawn.Options.Name = Params.Name;
    const std::string& ParentText = Params.Parent;
    if (!ParentText.empty() &&
        (!core::Uuid::TryParse(ParentText, Spawn.Options.Parent.Id) || !Spawn.Options.Parent.Id.IsValid())) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "invalid 'parent' format (expected the parent entity's uuid, 8-4-4-4-12 hex)"
        );
    }

    if (Params.Position.has_value()) {
        Spawn.Options.Position = *Params.Position;
    }
    const bool HasLookAt = Params.LookAt.has_value();
    if (HasLookAt && Spawn.Options.Parent.IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at cannot be combined with parent: the root's rotation is relative to its parent"
        );
    }

    if (core::Result<void> Spawned = world::SpawnPrefabNow(WorldRef, Spawn); !Spawned) {
        return core::Fail(std::move(Spawned).error());
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    if (HasLookAt) {
        WorldRef.GetOrAdd<world::TransformComponent>(Root).SetLookAt(*Params.LookAt);
    }
    WorldRef.SyncTransforms();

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
    core::Json Response = WorldRef.SerializeEntity(Root, core::FieldFilter::All);
    Response["prefab"] = Spawn.Prefab.GetPath();
    Response["entity_uuids"] = std::move(EntityUuids);
    return Response;
}

core::Result<core::Json> AgentDispatcher::HandlePrefabThumbnail(const PrefabThumbnailParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& PrefabText = Params.Prefab;
    const std::string& OutputPath = Params.OutputPath;
    if (PrefabText.empty() || OutputPath.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'prefab' (a prefab path) and 'output_path' (such as 'capture/thumbnails/<name>.png') are required"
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
    const std::string ResolvedOutput = TargetRuntime.GetVfs().ResolveMountedWritePath(OutputPath);
    if (ResolvedOutput.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' is not inside a writable VFS mount; use 'capture/<name>.png'", OutputPath)
        );
    }

    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(PrefabText), .RootUuid = core::Uuid::NewRandom()};
    if (core::Result<void> Spawned = world::SpawnPrefabNow(WorldRef, Spawn); !Spawned) {
        return core::Fail(std::move(Spawned).error());
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    WorldRef.SyncTransforms();
    const std::vector<world::EntityId> Instance = WorldRef.CollectWithDescendants(Root);
    const WorldBox Box = ComputeVisibleBounds(WorldRef, TargetRuntime.GetAssetManager(), Instance);

    const core::DVec3 Center = (Box.Min + Box.Max) * 0.5;
    const f64 Radius = std::max(0.05, glm::length(Box.Max - Box.Min) * 0.5);
    const world::ProjectionComponent* const Projection = WorldRef.TryGet<world::ProjectionComponent>(Camera);
    const core::Degrees FovY = Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
    const f64 HalfFov = static_cast<f64>(core::ToRadians(FovY).Value) * 0.5;
    const f64 Distance = (Radius / std::sin(HalfFov)) * 1.05;
    const core::DVec3 ViewOffset = glm::normalize(core::DVec3{0.55, 0.45, -1.0}) * Distance;
    const auto SavedCamera = WorldRef.Get<world::TransformComponent>(Camera);
    auto& CameraTransform = WorldRef.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64(Center + ViewOffset);
    CameraTransform.SetLookAt(core::WorldPosition64(Center));
    WorldRef.SyncTransforms();

    render::ImageRgba8 Image{};
    const bool Captured = TargetRuntime.RenderAndCaptureOffscreen(Image);

    WorldRef.Get<world::TransformComponent>(Camera) = SavedCamera;
    (void)WorldRef.Despawn(Root);
    WorldRef.SyncTransforms();

    if (!Captured) {
        return core::Fail(core::ErrorCode::DeviceLost, "offscreen capture failed");
    }
    if (core::Result<void> Saved = render::SavePng(ResolvedOutput, Image); !Saved) {
        return core::Fail(std::move(Saved).error());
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

core::Result<core::Json> AgentDispatcher::HandlePrefabCreate(const PrefabCreateParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& PathText = Params.Path;
    core::Uuid RootUuid{};
    if (!core::Uuid::TryParse(Params.Uuid, RootUuid) || !RootUuid.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'uuid' must be the uuid of the entity to save as a prefab (with its children)"
        );
    }
    if (const std::string Problem = core::CheckAssetPathForm(core::AssetPathKind::Prefab, PathText); !Problem.empty()) {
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
    core::Result<core::Json> Built = world::BuildPrefabFromEntities(WorldRef, Root);
    if (!Built) {
        return core::Fail(std::move(Built).error());
    }
    core::Json Prefab = *std::move(Built);

    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(PathText), .RootUuid = RootUuid};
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

    world::SceneSerializer::ToFileForm(WorldRef, Prefab);
    if (UndoJournal != nullptr) {
        UndoJournal->BeforePrefabFileWrite(Physical);
    }
    if (core::Result<void> Written =
            TargetRuntime.GetVfs().WriteTextAtomic(PathText, core::ToCanonicalJsonText(Prefab));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("prefab"));
    }
    if (const auto ReadBack = WorldRef.GetPrefabs().Get(WorldRef, Spawn.Prefab); !ReadBack) {
        std::filesystem::remove(platform::Utf8ToPath(Physical), FileError);
        return core::Fail(ReadBack.error().WithContext("the new prefab does not read back, so nothing changed"));
    }

    const std::vector<world::EntityId> Selection = WorldRef.CollectWithDescendants(Root);
    for (const world::EntityId Entity : Selection) {
        if (UndoJournal != nullptr) {
            UndoJournal->BeforeEntityDestroyed(WorldRef, Entity);
        }
        TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Entity));
    }
    (void)WorldRef.Despawn(Root);
    if (core::Result<void> Spawned = world::SpawnPrefabNow(WorldRef, Spawn); !Spawned) {
        return core::Fail(
            Spawned.error().Code,
            std::format(
                "'{}' was written but the instance could not replace the selection (undo the reply to get it back): {}",
                PathText,
                Spawned.error().Message
            )
        );
    }
    const world::EntityId Instance = WorldRef.FindEntityByUuid(RootUuid);
    WorldRef.SyncTransforms();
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
