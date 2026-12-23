#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& PrefabSpawnParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PrefabSpawnParams>()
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
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabCreateParams>()
                                                       .Field("Uuid", &PrefabCreateParams::Uuid)
                                                       .Required()
                                                       .Describe("The entity to save as a prefab, with its children")
                                                       .Field("Path", &PrefabCreateParams::Path)
                                                       .Required()
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& PrefabCreateVariantParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabCreateVariantParams>()
                                                       .Field("Base", &PrefabCreateVariantParams::Base)
                                                       .Required()
                                                       .Describe("The prefab to take everything from")
                                                       .Field("Path", &PrefabCreateVariantParams::Path)
                                                       .Required()
                                                       .Describe("The new prefab file")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& PrefabThumbnailParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabThumbnailParams>()
                                                       .Field("Prefab", &PrefabThumbnailParams::Prefab)
                                                       .Required()
                                                       .Field("OutputPath", &PrefabThumbnailParams::OutputPath)
                                                       .Required()
                                                       .Describe("Such as 'capture/thumbnails/<name>.png'")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandlePrefabSpawn(
    WorldEditor& Editor,
    const PrefabSpawnParams& Params
) {
    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(Params.Prefab)};
    Spawn.RootUuid =
        Params.Uuid.empty() ? core::Uuid::NewRandom() : core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (!Spawn.RootUuid.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    Spawn.Options.Name = Params.Name;
    Spawn.Options.Parent.Id = core::Uuid::Parse(Params.Parent).value_or(core::Uuid{});
    if (!Params.Parent.empty() && !Spawn.Options.Parent.Id.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "invalid 'parent' format (expected the parent entity's uuid, 8-4-4-4-12 hex)"
        );
    }

    if (Params.Position.has_value()) {
        Spawn.Options.Position = *Params.Position;
    }
    const core::Result<world::EntityId> Root = Editor.SpawnPrefab(Spawn, Params.LookAt);
    if (!Root) {
        return core::Fail(Root.error());
    }
    const world::World& WorldRef = Editor.GetWorld();
    core::Json EntityUuids = core::Json::MakeArray({Spawn.RootUuid.ToString()});
    for (const core::Uuid& Member : world::ListPrefabInstanceMembers(WorldRef, *Root)) {
        EntityUuids.PushBack(Member.ToString());
    }

    PLANA_LOG_INFO(
        "Spawned prefab '{}' (root uuid={}, {} entities)",
        Spawn.Prefab.GetPath(),
        Spawn.RootUuid.ToString(),
        EntityUuids.Size()
    );
    core::Json Response = WorldRef.SerializeEntity(*Root, core::FieldFilter::All);
    Response["prefab"] = Spawn.Prefab.GetPath();
    Response["entity_uuids"] = std::move(EntityUuids);
    return Response;
}

core::Result<core::Json> EditorCommandRegistry::HandlePrefabThumbnail(const PrefabThumbnailParams& Params) {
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
    core::Result<std::string> ResolvedOutput = ResolveAgentCapturePngPath(TargetRuntime, OutputPath);
    if (!ResolvedOutput) {
        return core::Fail(std::move(ResolvedOutput).error());
    }

    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(PrefabText), .RootUuid = core::Uuid::NewRandom()};
    if (core::Result<void> Spawned = world::SpawnPrefabNow(WorldRef, Spawn); !Spawned) {
        return core::Fail(std::move(Spawned).error());
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(Spawn.RootUuid);
    WorldRef.SyncTransforms();
    const std::vector<world::EntityId> Instance = WorldRef.CollectWithDescendants(Root);
    const runtime::EntityBounds Bounds =
        runtime::MeasureEntityBounds(WorldRef, TargetRuntime.GetAssetManager(), Instance)
            .value_or(runtime::EntityBounds{});

    const world::ProjectionComponent* const Projection = WorldRef.TryGet<world::ProjectionComponent>(Camera);
    const core::Degrees FovY = Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
    const world::TransformComponent Framed = runtime::FrameBounds(Bounds, core::DVec3{0.55, 0.45, -1.0}, FovY);
    const auto SavedCamera = WorldRef.Get<world::TransformComponent>(Camera);
    auto CameraTransform = SavedCamera;
    CameraTransform.Position = Framed.Position;
    CameraTransform.Rotation = Framed.Rotation;
    WorldRef.Set(Camera, CameraTransform);
    WorldRef.SyncTransforms();

    render::ImageRgba8 Image{};
    const bool Captured = TargetRuntime.RenderAndCaptureSettled(Image);

    WorldRef.Set(Camera, SavedCamera);
    WorldRef.Despawn(Root);
    WorldRef.SyncTransforms();

    if (!Captured) {
        return core::Fail(core::ErrorCode::DeviceLost, "offscreen capture failed");
    }
    if (core::Result<void> Saved = render::SavePng(*ResolvedOutput, Image); !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    return core::Json{
        {"prefab", Spawn.Prefab.GetPath()},
        {"output_path", *ResolvedOutput},
        {"width", Image.Width},
        {"height", Image.Height},
        {"bounds_min", {Bounds.Min.x, Bounds.Min.y, Bounds.Min.z}},
        {"bounds_max", {Bounds.Max.x, Bounds.Max.y, Bounds.Max.z}},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandlePrefabCreate(
    WorldEditor& Editor,
    const PrefabCreateParams& Params
) {
    const world::World& WorldRef = Editor.GetWorld();
    const core::Uuid RootUuid = core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (!RootUuid.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'uuid' must be the uuid of the entity to save as a prefab (with its children)"
        );
    }
    if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Prefab, Params.Path); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
    if (!WorldRef.IsAlive(Root)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no entity has uuid {}", RootUuid.ToString()));
    }
    const core::Result<world::EntityId> Instance = Editor.SaveAsPrefab(Root, core::PrefabPath(Params.Path));
    if (!Instance) {
        return core::Fail(Instance.error());
    }
    core::Json EntityUuids = core::Json::MakeArray({RootUuid.ToString()});
    for (const core::Uuid& Member : world::ListPrefabInstanceMembers(WorldRef, *Instance)) {
        EntityUuids.PushBack(Member.ToString());
    }
    PLANA_LOG_INFO("Saved {} entities as prefab '{}'", EntityUuids.Size(), Params.Path);
    return core::Json{
        {"prefab", Params.Path},
        {"uuid", RootUuid.ToString()},
        {"entity_uuids", std::move(EntityUuids)},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandlePrefabCreateVariant(
    WorldEditor& Editor,
    const PrefabCreateVariantParams& Params
) {
    for (const std::string& Path : {Params.Base, Params.Path}) {
        if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Prefab, Path); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    if (core::Result<void> Created =
            Editor.CreatePrefabVariant(core::PrefabPath(Params.Base), core::PrefabPath(Params.Path));
        !Created) {
        return core::Fail(std::move(Created).error());
    }
    PLANA_LOG_INFO("Created prefab '{}', a variant of '{}'", Params.Path, Params.Base);
    return core::Json{{"prefab", Params.Path}, {"base_prefab", Params.Base}};
}

}  // namespace plana::agent
