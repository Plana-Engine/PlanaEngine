#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "EntityLinkNames.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// AI tools do not list it: render_turnaround shows them more.
[[nodiscard]] EditorCommand ForEditorOnly(EditorCommand Command) {
    Command.ForEditorOnly = true;
    return Command;
}

struct LocalPointParams {
    core::WorldPosition64 Position{};
    std::optional<core::Quat> Rotation;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<LocalPointParams>()
                                                           .Field("Position", &LocalPointParams::Position)
                                                           .Required()
                                                           .Field("Rotation", &LocalPointParams::Rotation)
                                                           .Build();
        return Descriptor;
    }
};

struct EntityLocalToWorldParams {
    std::string Uuid;
    std::vector<LocalPointParams> Points;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityLocalToWorldParams>()
                                                           .Field("Uuid", &EntityLocalToWorldParams::Uuid)
                                                           .Required()
                                                           .Describe("The anchor, by uuid or by a name only it has")
                                                           .Field("Points", &EntityLocalToWorldParams::Points)
                                                           .Required()
                                                           .Describe("The points in the anchor's own space, meters")
                                                           .Build();
        return Descriptor;
    }
};

struct EntitySpawnParams {
    std::string Name;
    std::string Uuid;
    std::string Primitive;
    core::Json Components;
    std::optional<core::WorldPosition64> LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EntitySpawnParams>()
                .Field("Name", &EntitySpawnParams::Name)
                .Describe("The new entity's name")
                .Field("Uuid", &EntitySpawnParams::Uuid)
                .Describe("Empty picks a new random uuid")
                .Field("Primitive", &EntitySpawnParams::Primitive)
                .OneOf(asset::BuiltinPrimitiveMeshPaths)
                .Describe(
                    "Built-in shape to draw and collide with, 1 m wide: adds Transform, Mesh and a fitting Collider "
                    "(none on an entity with a parent); components changes their fields"
                )
                .Field("Components", &EntitySpawnParams::Components)
                .Describe("The fields to set by component name; {} adds a component with its defaults")
                .Field("LookAt", &EntitySpawnParams::LookAt)
                .Describe("World position to face, in place of Transform.rotation")
                .Build();
        return Descriptor;
    }
};

struct PrefabSpawnParams {
    std::string Prefab;
    std::string Name;
    std::string Uuid;
    std::string Parent;
    std::optional<core::WorldPosition64> Position;
    std::optional<core::WorldPosition64> LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PrefabSpawnParams>()
                .Field("Prefab", &PrefabSpawnParams::Prefab)
                .Required()
                .Describe("A prefab path such as game://prefabs/projectile_ball.prefab.json")
                .Field("Name", &PrefabSpawnParams::Name)
                .Describe("The root's name; empty keeps the prefab's")
                .Field("Uuid", &PrefabSpawnParams::Uuid)
                .Describe("The root's uuid; empty picks a new random one")
                .Field("Parent", &PrefabSpawnParams::Parent)
                .Describe("The parent entity, by name or uuid")
                .Field("Position", &PrefabSpawnParams::Position)
                .Describe("World position, or one relative to parent; left out keeps the prefab's")
                .Field("LookAt", &PrefabSpawnParams::LookAt)
                .Describe("World position the root faces; not with parent")
                .Build();
        return Descriptor;
    }
};

struct PrefabCreateParams {
    std::string Uuid;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PrefabCreateParams>()
                .Field("Uuid", &PrefabCreateParams::Uuid)
                .Required()
                .Describe("The entity to save as a prefab, with its children, by uuid or name")
                .Field("Path", &PrefabCreateParams::Path)
                .Required()
                .Describe("The new prefab file")
                .Build();
        return Descriptor;
    }
};

struct PrefabUnpackParams {
    std::string Uuid;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabUnpackParams>()
                                                           .Field("Uuid", &PrefabUnpackParams::Uuid)
                                                           .Required()
                                                           .Describe("The top entity of the instance")
                                                           .Build();
        return Descriptor;
    }
};

struct PrefabCreateVariantParams {
    std::string Base;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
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
};

struct PrefabThumbnailParams {
    std::string Prefab;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<PrefabThumbnailParams>()
                                                           .Field("Prefab", &PrefabThumbnailParams::Prefab)
                                                           .Required()
                                                           .Describe("The prefab file")
                                                           .Field("Path", &PrefabThumbnailParams::Path)
                                                           .Required()
                                                           .Describe("Such as 'capture/thumbnails/<name>.png'")
                                                           .Build();
        return Descriptor;
    }
};

struct EntityDuplicateParams {
    std::string Uuid;
    std::vector<std::string> WithUuids;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EntityDuplicateParams>()
                .Field("Uuid", &EntityDuplicateParams::Uuid)
                .Required()
                .Describe("The entity, by uuid or by a name only it has")
                .Field("WithUuids", &EntityDuplicateParams::WithUuids)
                .Describe(
                    "More entities to copy together with it, by uuid or name; their copies come back in root_uuids"
                )
                .Build();
        return Descriptor;
    }
};

struct EntityPasteParams {
    core::Json Copied;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityPasteParams>()
                                                           .Field("Copied", &EntityPasteParams::Copied)
                                                           .Required()
                                                           .Describe(
                                                               "{\"entities\": [{\"uuid\", \"name\", \"root\", "
                                                               "\"components\"}]}, the text that Copy (Ctrl+C) in the "
                                                               "Editor puts on the clipboard"
                                                           )
                                                           .Build();
        return Descriptor;
    }
};

struct EntityPatchParams {
    std::string Uuid;
    std::optional<std::string> SetName;
    core::Json Components;
    std::vector<std::string> RemoveComponents;
    std::optional<core::WorldPosition64> LookAt;
    bool KeepWorldTransform = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EntityPatchParams>()
                .Field("Uuid", &EntityPatchParams::Uuid)
                .Required()
                .Describe("The entity, by uuid or by a name only it has")
                .Field("SetName", &EntityPatchParams::SetName)
                .Describe("The entity's new name")
                .Field("Components", &EntityPatchParams::Components)
                .Describe(
                    "Fields to change by component name; a component the entity "
                    "does not have is added ({} adds it with its defaults)"
                )
                .Field("RemoveComponents", &EntityPatchParams::RemoveComponents)
                .Describe("Names of the components to take off the entity")
                .Field("LookAt", &EntityPatchParams::LookAt)
                .Describe("World position to face, in place of Transform.rotation")
                .Field("KeepWorldTransform", &EntityPatchParams::KeepWorldTransform)
                .Describe("When ChildOf is set or removed, writes the Transform that leaves the entity where it is")
                .Build();
        return Descriptor;
    }
};

void AddPlacementProblems(const WorldEditor& Editor, world::EntityId Entity, core::Json& Response) {
    const std::vector<std::string> Problems = Editor.DescribePlacementProblems(Entity);
    if (!Problems.empty()) {
        Response["placement_problems"] = Problems;
    }
}

core::Result<core::Json> HandlePrefabSpawn(WorldEditor& Editor, const PrefabSpawnParams& Params) {
    world::PendingPrefabSpawn Spawn{.Prefab = core::PrefabPath(core::PathText{Params.Prefab})};
    Spawn.RootUuid =
        Params.Uuid.empty() ? core::Uuid::NewRandom() : core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (!Spawn.RootUuid.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    Spawn.Options.Name = Params.Name;
    if (!Params.Parent.empty()) {
        core::Result<core::Uuid> Parent = ResolveEntityLink(Editor.GetWorld(), Params.Parent);
        if (!Parent) {
            return core::Fail(std::move(Parent).error().WithContext("parent"));
        }
        Spawn.Options.Parent.Id = *Parent;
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
    core::Json Response = DescribeEntity(WorldRef, *Root);
    Response["prefab"] = Spawn.Prefab.GetPath();
    Response["entity_uuids"] = std::move(EntityUuids);
    AddPlacementProblems(Editor, *Root, Response);
    return Response;
}

core::Result<core::Json> HandlePrefabThumbnail(EditorCommandRegistry& Commands, const PrefabThumbnailParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& PrefabText = Params.Prefab;
    const std::string& OutputPath = Params.Path;
    if (PrefabText.empty() || OutputPath.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'prefab' (a prefab path) and 'path' (such as 'capture/thumbnails/<name>.png') are required"
        );
    }
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "prefab_thumbnail needs rendering; start the engine with --render"
        );
    }
    const world::EntityId Camera = world::ChooseActiveCamera(WorldRef).Entity;
    if (!Camera.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the scene has no camera to frame the prefab; load engine://editor/scenes/prefab_thumbnail.scene.json"
        );
    }
    core::Result<std::string> ResolvedOutput = ResolveAgentCapturePngPath(TargetRuntime, OutputPath);
    if (!ResolvedOutput) {
        return core::Fail(std::move(ResolvedOutput).error());
    }

    world::PendingPrefabSpawn Spawn{
        .Prefab = core::PrefabPath(core::PathText{PrefabText}),
        .RootUuid = core::Uuid::NewRandom()
    };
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
    core::Result<void> Captured = TargetRuntime.RenderAndCaptureSettled(Image);

    WorldRef.Set(Camera, SavedCamera);
    WorldRef.Despawn(Root);
    WorldRef.SyncTransforms();

    if (!Captured) {
        return core::Fail(std::move(Captured).error());
    }
    if (core::Result<void> Saved = render::SavePng(*ResolvedOutput, Image); !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    return core::Json{
        {"prefab", Spawn.Prefab.GetPath()},
        {"path", *ResolvedOutput},
        {"width", Image.Width},
        {"height", Image.Height},
        {"bounds_min", {Bounds.Min.x, Bounds.Min.y, Bounds.Min.z}},
        {"bounds_max", {Bounds.Max.x, Bounds.Max.y, Bounds.Max.z}},
    };
}

core::Result<core::Json> HandlePrefabCreate(WorldEditor& Editor, const PrefabCreateParams& Params) {
    const world::World& WorldRef = Editor.GetWorld();
    const core::Result<world::EntityId> Root = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Root) {
        return core::Fail(Root.error());
    }
    const core::Uuid RootUuid = WorldRef.GetUuid(*Root);
    if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Prefab, Params.Path); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const core::Result<world::EntityId> Instance =
        Editor.SaveAsPrefab(*Root, core::PrefabPath(core::PathText{Params.Path}));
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

core::Result<core::Json> HandlePrefabUnpack(WorldEditor& Editor, const PrefabUnpackParams& Params) {
    const world::World& WorldRef = Editor.GetWorld();
    const world::EntityId Root = WorldRef.FindEntityByUuid(core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{}));
    if (!WorldRef.IsAlive(Root)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no entity has uuid '{}'", Params.Uuid));
    }
    if (core::Result<void> Unpacked = Editor.UnpackPrefab(Root); !Unpacked) {
        return core::Fail(std::move(Unpacked).error());
    }
    return core::Json{{"uuid", Params.Uuid}, {"unpacked", true}};
}

core::Result<core::Json> HandlePrefabCreateVariant(WorldEditor& Editor, const PrefabCreateVariantParams& Params) {
    for (const std::string& Path : {Params.Base, Params.Path}) {
        if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Prefab, Path); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    if (core::Result<void> Created = Editor.CreatePrefabVariant(
            core::PrefabPath(core::PathText{Params.Base}),
            core::PrefabPath(core::PathText{Params.Path})
        );
        !Created) {
        return core::Fail(std::move(Created).error());
    }
    PLANA_LOG_INFO("Created prefab '{}', a variant of '{}'", Params.Path, Params.Base);
    return core::Json{{"prefab", Params.Path}, {"base_prefab", Params.Base}};
}

core::Result<core::Json> HandleEntityLocalToWorld(
    EditorCommandRegistry& Commands,
    const EntityLocalToWorldParams& Params
) {
    const world::World& WorldRef = Commands.GetRuntime().GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    if (Params.Points.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "points needs at least one point");
    }
    const auto* Anchor = WorldRef.TryGet<world::GlobalTransformComponent>(*Resolved);
    if (Anchor == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "the anchor has no Transform, so there is no pose to place by");
    }
    const glm::dquat AnchorRotation{Anchor->Rotation};
    core::Json WorldPoints = core::Json::MakeArray();
    for (const LocalPointParams& Point : Params.Points) {
        const core::DVec3 LocalPosition{Point.Position.X, Point.Position.Y, Point.Position.Z};
        const core::Quat LocalRotation = Point.Rotation.value_or(core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
        const core::WorldPosition64 Position = Anchor->Position.Translated(AnchorRotation * LocalPosition);
        const core::Quat Rotation = glm::normalize(Anchor->Rotation * LocalRotation);
        WorldPoints.PushBack(
            core::Json{
                {"position", {Position.X, Position.Y, Position.Z}},
                {"rotation", core::FieldCodec<core::Quat>::ToJson(Rotation)},
            }
        );
    }
    const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(*Resolved);
    return core::Json{
        {"anchor",
         {
             {"uuid", WorldRef.GetUuid(*Resolved).ToString()},
             {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
         }},
        {"points", std::move(WorldPoints)},
    };
}

core::Result<core::Json> HandleEntitySpawn(WorldEditor& Editor, const EntitySpawnParams& Params) {
    const core::Uuid Id =
        Params.Uuid.empty() ? core::Uuid::NewRandom() : core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (!Id.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    core::Result<core::Json> Components = ReadComponentLinks(Editor.GetWorld(), Params.Components);
    if (!Components) {
        return core::Fail(std::move(Components).error());
    }
    const core::Result<world::EntityId> Created =
        Editor.Spawn(Id, Params.Name, Params.Primitive, *Components, Params.LookAt);
    if (!Created) {
        return core::Fail(Created.error());
    }
    PLANA_LOG_INFO(
        "Spawned entity '{}' (uuid={}, alive={})",
        Params.Name.empty() ? "<unnamed>" : Params.Name,
        Id.ToString(),
        Editor.GetWorld().GetAliveEntityCount()
    );
    core::Json Response = DescribeEntity(Editor.GetWorld(), *Created);
    AddPlacementProblems(Editor, *Created, Response);
    return Response;
}

core::Result<core::Json> HandleEntityPatch(WorldEditor& Editor, const EntityPatchParams& Params) {
    const world::World& WorldRef = Editor.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    core::Result<core::Json> Components = ReadComponentLinks(WorldRef, Params.Components);
    if (!Components) {
        return core::Fail(std::move(Components).error());
    }
    const EntityChanges Changes{
        .Name = Params.SetName,
        .Components = *std::move(Components),
        .RemoveComponents = Params.RemoveComponents,
        .LookAt = Params.LookAt,
        .KeepWorldTransform = Params.KeepWorldTransform,
    };
    if (core::Result<void> Changed = Editor.Change(*Resolved, Changes); !Changed) {
        return core::Fail(std::move(Changed).error());
    }
    core::Json Response = DescribeEntity(WorldRef, *Resolved);
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, *Resolved)) {
        Response["prefab_instance"] = core::Json{
            {"root_uuid", WorldRef.GetUuid(Instance->Root).ToString()},
            {"prefab", Instance->Prefab.GetPath()},
            {"live_instances", Instance->LiveInstanceCount},
        };
    }
    if (Changes.MovesEntity()) {
        AddPlacementProblems(Editor, *Resolved, Response);
    }
    return Response;
}

core::Result<core::Json> DescribeCopies(const world::World& WorldRef, const core::Result<world::EntityCopies>& Copies) {
    if (!Copies) {
        return core::Fail(Copies.error());
    }
    const auto ListUuids = [&WorldRef](std::span<const world::EntityId> Entities) {
        core::Json Uuids = core::Json::MakeArray();
        for (const world::EntityId Entity : Entities) {
            Uuids.PushBack(WorldRef.GetUuid(Entity).ToString());
        }
        return Uuids;
    };
    core::Json Response = DescribeEntity(WorldRef, Copies->Roots.front());
    Response["entity_uuids"] = ListUuids(Copies->All);
    Response["root_uuids"] = ListUuids(Copies->Roots);
    return Response;
}

core::Result<core::Json> HandleEntityDuplicate(WorldEditor& Editor, const EntityDuplicateParams& Params) {
    const world::World& WorldRef = Editor.GetWorld();
    std::vector<std::string> Asked{Params.Uuid};
    Asked.insert(Asked.end(), Params.WithUuids.begin(), Params.WithUuids.end());
    std::vector<world::EntityId> Roots;
    for (const std::string& Uuid : Asked) {
        const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Uuid);
        if (!Resolved) {
            return core::Fail(Resolved.error());
        }
        Roots.push_back(*Resolved);
    }
    return DescribeCopies(WorldRef, Editor.Duplicate(Roots));
}

core::Result<core::Json> HandleEntityPaste(WorldEditor& Editor, const EntityPasteParams& Params) {
    return DescribeCopies(Editor.GetWorld(), Editor.Paste(Params.Copied));
}

core::Result<core::Json> HandleEntityDespawn(WorldEditor& Editor, const EntityTargetParams& Params) {
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(Editor.GetWorld(), Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const std::string DespawnedUuid = Editor.GetWorld().GetUuid(*Resolved).ToString();
    const core::Result<std::vector<core::Uuid>> Removed = Editor.Despawn(*Resolved);
    if (!Removed) {
        return core::Fail(Removed.error());
    }
    core::Json DespawnedUuids = core::Json::MakeArray();
    for (const core::Uuid& Id : *Removed) {
        DespawnedUuids.PushBack(Id.ToString());
    }
    return core::Json{
        {"uuid", DespawnedUuid},
        {"despawned_uuids", std::move(DespawnedUuids)},
    };
}

}  // namespace

std::vector<EditorCommand> ListEntityCommands(const world::World& SourceWorld) {
    core::Json ComponentProperties = core::Json::MakeObject();
    for (const core::TypeDescriptor* Description : SourceWorld.GetRegisteredComponents()) {
        const world::IComponentPool* const Pool = SourceWorld.FindPoolByName(Description->Name);
        if (Description->Name != "Name" && Pool->IsEditable()) {
            ComponentProperties[Description->Name] = core::Json{{"type", "object"}};
        }
    }
    const core::Json ComponentsMapSchema{
        {"type", "object"},
        {"properties", ComponentProperties},
        {"additionalProperties", false},
    };
    return {
        MakeCommand<EditorCommandKind::Query, &HandleEntityLocalToWorld>(
            "entity_local_to_world",
            "Turn points given in an anchor entity's own space into world values to put into entity_spawn, "
            "prefab_spawn or entity_patch as they are: 'in front of X by 2 m' is position [0, 0, -2] (the "
            "anchor faces local -Z, right is +X, up is +Y). Uses the anchor's whole world rotation (a tilted "
            "camera's front is where it looks) and never its scale: offsets are meters. rotation [pitch, yaw, "
            "roll] "
            "in degrees turns a point relative to the anchor (left out: the anchor's own)"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleEntitySpawn>(
            "entity_spawn",
            "Spawn an ECS entity in WorldPosition64 coordinates with declarative components (their fields: "
            "world_query schemas [\"PointLight\"]). Axes: "
            "right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is local "
            "+X. look_at turns local -Z toward the point. To place it relative to another entity, get "
            "the world position and rotation from entity_local_to_world. placement_problems in the result, here and "
            "from prefab_spawn and entity_patch, says what it floats above or overlaps; leave it when that is meant "
            "(a bird, a rock in the ground)",
            WithPropertySchema(EntitySpawnParams::DescribeType(), "components", ComponentsMapSchema)
        ),
        MakeCommand<EditorCommandKind::Edit, &HandlePrefabSpawn>(
            "prefab_spawn",
            "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
            "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
            "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
            "look_at turns the root's local -Z toward the point. parent (an entity's name or uuid) attaches the root "
            "to that entity; position is then relative to it and look_at is refused. To place it relative to "
            "an entity without attaching it, get the world position from entity_local_to_world"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandlePrefabCreate>(
            "prefab_create",
            "Save an entity and its children as a new prefab file (engine:// or "
            "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
            "instance of it: the root keeps its uuid, name, placement and parent, the children get "
            "prefab instance uuids, and links to them from other entities follow. Entities already in a prefab "
            "instance, or links to entities outside the selection, are refused. Writes the file right away; the "
            "scene records the instance "
            "root for scene_save"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandlePrefabUnpack>(
            "prefab_unpack",
            "Turn a prefab instance into plain entities of the scene: they keep their values and uuids, and later "
            "changes of the prefab no longer reach them"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandlePrefabCreateVariant>(
            "prefab_create_variant",
            "Create a prefab file that takes everything from a base prefab and holds only what differs, such as an "
            "enemy with other health and color; later changes of the base reach it. An existing file is refused. "
            "To change the variant, scene_load it, edit it as any prefab and scene_save: only the differences are "
            "written. Spawn it with prefab_spawn. For something with other parts and behavior, make a prefab of its "
            "own instead"
        ),
        ForEditorOnly(
            MakeCommand<EditorCommandKind::Control, &HandlePrefabThumbnail>(
                "prefab_thumbnail",
                "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it with the "
                "active camera from the front, captures, then removes the instance and puts the camera "
                "back. Meant for engine://editor/scenes/prefab_thumbnail.scene.json (a camera and a light only). "
                "path is a logical VFS path such as 'capture/thumbnails/<name>.png'"
            )
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleEntityPatch>(
            "entity_patch",
            "Modify an existing entity (partial field patch; world_query schemas [\"PointLight\"] shows a "
            "component's fields). Removing an entity is entity_despawn. Axes: "
            "right-handed, +Y up, meters; "
            "every entity (cameras too) faces local -Z, "
            "right is local +X. look_at turns local -Z toward the point. In a list of numbers null keeps the number "
            "it has: position [5, null, null] moves only along X",
            WithPropertySchema(EntityPatchParams::DescribeType(), "components", ComponentsMapSchema)
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleEntityDuplicate>(
            "entity_duplicate",
            "Copy an entity with its children, in the same place and under the same parent; links "
            "between them point to the copies, and a copied prefab instance stays an instance. Entities that link to "
            "each other are copied in one call (with_uuids). Returns the "
            "copy's root, with every new uuid in entity_uuids"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleEntityPaste>(
            "entity_paste",
            "Make new entities of ones that were copied in the Editor before, here or in another scene; links that "
            "lead "
            "to nothing here are cleared. For a copy inside the open scene use entity_duplicate"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleEntityDespawn>(
            "entity_despawn",
            "Despawn an entity with its children (entities whose ChildOf chain leads to it); "
            "returns every removed uuid in despawned_uuids"
        ),
    };
}

}  // namespace plana::agent
