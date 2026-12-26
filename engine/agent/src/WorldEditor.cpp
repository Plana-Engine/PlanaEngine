#include "WorldEditor.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <utility>

#include "CommandTargets.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/PlacementCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

const std::array<std::string, 1> RotationField = {"rotation"};

[[nodiscard]] std::vector<std::string> KeysOf(const core::Json& Payload) {
    std::vector<std::string> Keys;
    for (const auto& [Key, _] : Payload.Members()) {
        Keys.push_back(Key);
    }
    return Keys;
}

[[nodiscard]] bool KeepsNumber(const core::Json& Asked, const core::Json& Now, usize Index) {
    return Asked[Index].IsNull() && Now[Index].IsNumber();
}

// Now with the numbers that Asked names; null in Asked keeps the one of Now.
[[nodiscard]] core::Json FillKeptNumbers(const core::Json& Asked, const core::Json& Now) {
    core::Json Filled = Asked;
    if (Asked.IsArray() && Now.IsArray() && Asked.Size() == Now.Size()) {
        for (usize Index = 0; Index < Asked.Size(); ++Index) {
            if (KeepsNumber(Asked, Now, Index)) {
                Filled[Index] = Now[Index];
            }
        }
    }
    return Filled;
}

[[nodiscard]] bool KeepsNumbers(const core::Json& Asked) {
    return Asked.IsArray() && std::ranges::any_of(Asked.Elements(), &core::Json::IsNull);
}

[[nodiscard]] core::Json ReadComponent(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component
) {
    const world::IComponentPool* const Pool = SourceWorld.FindPoolByName(Component);
    return Pool != nullptr && Pool->Contains(Entity)
        ? Pool->SerializeEntityJson(Entity, core::FieldFilter::Saved).value_or(core::Json::MakeObject())
        : core::Json::MakeObject();
}

[[nodiscard]] core::Json WithKeptNumbers(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const core::Json& Components
) {
    core::Json Whole = Components;
    for (const auto& [Component, Fields] : Components.Members()) {
        for (const auto& [Field, Value] : Fields.Members()) {
            if (KeepsNumbers(Value)) {
                const core::Json Now = ReadComponent(SourceWorld, Entity, Component);
                Whole[Component][Field] = FillKeptNumbers(Value, Now[Field]);
            }
        }
    }
    return Whole;
}

void LookAt(world::World& TargetWorld, world::EntityId Entity, const core::WorldPosition64& Point) {
    auto Transform = TargetWorld.GetOrAdd<world::TransformComponent>(Entity);
    Transform.SetLookAt(Point);
    TargetWorld.Set(Entity, Transform);
}

[[nodiscard]] core::Json LookAtRotationPatch(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const core::WorldPosition64& Point
) {
    const auto* const Current = SourceWorld.TryGet<world::TransformComponent>(Entity);
    world::TransformComponent Turned = Current != nullptr ? *Current : world::TransformComponent{};
    Turned.SetLookAt(Point);
    const core::Json Fields = world::TransformComponent::DescribeType().ToJson(&Turned, core::FieldFilter::Editable);
    return core::Json{{world::TransformComponent::DescribeType().Name, core::Json{{"rotation", Fields["rotation"]}}}};
}

// The parent Entity has once Components are applied, or an id that is not valid.
[[nodiscard]] core::Result<core::Uuid> FindParentAfter(
    const world::World& TargetWorld,
    world::EntityId Entity,
    const core::Json& Components
) {
    if (const core::Json* const Parent = Components["ChildOf"].Find("parent")) {
        return core::FieldCodec<core::Uuid>::FromJson(*Parent);
    }
    const auto* const Current = TargetWorld.TryGet<world::ChildOfComponent>(Entity);
    return Current != nullptr ? Current->Parent.Id : core::Uuid{};
}

// A component of Entity, or one that Components add, that only works without a parent. Empty when there is none.
[[nodiscard]] std::string FindRootOnlyAfter(
    const world::World& TargetWorld,
    world::EntityId Entity,
    const core::Json& Components
) {
    if (Entity.IsValid()) {
        if (std::string Current = TargetWorld.FindRootOnlyComponent(Entity); !Current.empty()) {
            return Current;
        }
    }
    return TargetWorld.FindRootOnlyComponent(Components);
}

[[nodiscard]] core::Result<void> CheckEditable(const world::World& TargetWorld, const EntityChanges& Changes) {
    std::vector<std::string> Changed = KeysOf(Changes.Components);
    Changed.insert(Changed.end(), Changes.RemoveComponents.begin(), Changes.RemoveComponents.end());
    for (const std::string& Component : Changed) {
        const world::IComponentPool* const Pool = TargetWorld.FindPoolByName(Component);
        if (Pool != nullptr && Pool->GetTypeDescriptor().FixedAtSpawn) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "{} is set when the entity is made and stays: spawn another entity instead (a prefab with "
                    "prefab_spawn)",
                    Component
                )
            );
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> ValidateTransformParenting(
    const world::World& TargetWorld,
    world::EntityId Entity,
    const core::Json& Components,
    bool HasLookAt
) {
    const core::Result<core::Uuid> Parent = FindParentAfter(TargetWorld, Entity, Components);
    // ValidateEntityComponentsJson names a parent that is not a uuid.
    if (!Parent || !Parent->IsValid()) {
        return {};
    }
    if (HasLookAt) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at cannot aim an entity with a ChildOf parent (its rotation is relative to the parent); set "
            "Transform.rotation in the parent's space instead"
        );
    }
    if (const std::string RootOnly = FindRootOnlyAfter(TargetWorld, Entity, Components); !RootOnly.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "ChildOf is not allowed with the {} component: it only works on an entity without a parent",
                RootOnly
            )
        );
    }
    if (core::Result<void> Valid = TargetWorld.ValidateParent(Entity, *Parent); !Valid) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
    }
    return {};
}

void RecordBefore(
    UndoStep& Step,
    const runtime::Runtime& SourceRuntime,
    world::EntityId Entity,
    const EntityChanges& Changes
) {
    if (Changes.Name.has_value()) {
        Step.RecordBeforeName(SourceRuntime, Entity);
    }
    for (const auto& [Component, Fields] : Changes.Components.Members()) {
        Step.RecordBeforeComponentFields(SourceRuntime, Entity, Component, KeysOf(Fields));
    }
    for (const std::string& Component : Changes.RemoveComponents) {
        Step.RecordBeforeComponentRemoved(SourceRuntime, Entity, Component);
    }
    if (Changes.LookAt.has_value()) {
        Step.RecordBeforeComponentFields(SourceRuntime, Entity, "Transform", RotationField);
    }
}

// Changes with the Transform that keeps the entity in its place under the parent they give it.
[[nodiscard]] core::Result<EntityChanges> WithKeptPlace(
    const world::World& TargetWorld,
    world::EntityId Entity,
    EntityChanges Changes
) {
    const bool LosesParent = std::ranges::contains(Changes.RemoveComponents, "ChildOf");
    const auto* const Place = TargetWorld.TryGet<world::GlobalTransformComponent>(Entity);
    if ((!LosesParent && !Changes.Components.Contains("ChildOf")) || Place == nullptr) {
        return Changes;
    }
    if (Changes.Components.Contains("Transform")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "keep_world_transform writes Transform itself; give only one of them"
        );
    }
    const core::Result<core::Uuid> ParentId =
        LosesParent ? core::Uuid{} : FindParentAfter(TargetWorld, Entity, Changes.Components);
    if (!ParentId) {
        return core::Fail(ParentId.error());
    }
    const world::EntityId Parent = ParentId->IsValid() ? TargetWorld.FindEntityByUuid(*ParentId) : world::EntityId{};
    const auto* const ParentPlace = TargetWorld.TryGet<world::GlobalTransformComponent>(Parent);
    world::TransformComponent Local{.Position = Place->Position, .Rotation = Place->Rotation, .Scale = Place->Scale};
    if (ParentPlace != nullptr) {
        if (ParentPlace->Scale.x == 0.0f || ParentPlace->Scale.y == 0.0f || ParentPlace->Scale.z == 0.0f) {
            return core::Fail(core::ErrorCode::Refused, "the new parent has a zero scale, so no place can be kept");
        }
        const core::Quat ToParent = glm::inverse(ParentPlace->Rotation);
        const core::DVec3 Offset =
            glm::dquat{ToParent} * Place->Position.OffsetFrom(ParentPlace->Position) / core::DVec3{ParentPlace->Scale};
        Local = {
            .Position = core::WorldPosition64{Offset},
            .Rotation = glm::normalize(ToParent * Place->Rotation),
            .Scale = Place->Scale / ParentPlace->Scale,
        };
    }
    if (Changes.Components.IsNull()) {
        Changes.Components = core::Json::MakeObject();
    }
    Changes.Components["Transform"] = {
        {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Local.Position)},
        {"rotation", core::FieldCodec<core::Quat>::ToJson(Local.Rotation)},
        {"scale", core::FieldCodec<core::Vec3>::ToJson(Local.Scale)},
    };
    return Changes;
}

[[nodiscard]] bool SetsNoParent(const core::Json& Components) {
    const core::Json* const Parent = Components["ChildOf"].Find("parent");
    if (Parent == nullptr) {
        return true;
    }
    const core::Result<core::Uuid> Id = core::FieldCodec<core::Uuid>::FromJson(*Parent);
    return Id && !Id->IsValid();
}

// The Collider fields that differ from its defaults, which fit the box.
[[nodiscard]] core::Json MakePrimitiveCollider(std::string_view MeshAssetPath) {
    if (MeshAssetPath == asset::BuiltinSphereMeshPath) {
        return {{"shape", "Sphere"}};
    }
    if (MeshAssetPath == asset::BuiltinCapsuleMeshPath) {
        return {{"shape", "Capsule"}};
    }
    if (MeshAssetPath == asset::BuiltinCylinderMeshPath) {
        return {{"shape", "Cylinder"}};
    }
    if (MeshAssetPath == asset::BuiltinPlaneMeshPath) {
        // The plane has no thickness: a thin box whose top is the plane.
        return {{"half_extents_m", {0.5, 0.05, 0.5}}, {"local_offset_m", {0.0, -0.05, 0.0}}};
    }
    if (MeshAssetPath == asset::BuiltinConeMeshPath || MeshAssetPath == asset::BuiltinRampMeshPath) {
        return {{"shape", "ConvexHull"}, {"mesh_asset_path", MeshAssetPath}};
    }
    return core::Json::MakeObject();
}

// What the game spawned goes with Stop and is in no scene file, so an entity of the scene would be left with a place
// relative to nothing.
[[nodiscard]] core::Result<void> CheckParentLasts(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const EntityChanges& Changes
) {
    if (!Changes.Components.Contains("ChildOf") || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return {};
    }
    const core::Result<core::Uuid> ParentId =
        core::FieldCodec<core::Uuid>::FromJson(Changes.Components["ChildOf"]["parent"]);
    if (ParentId && SourceWorld.IsSpawnedAtRuntime(SourceWorld.FindEntityByUuid(*ParentId))) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the game made that parent, so it goes away with Stop; pick a parent that is in the scene"
        );
    }
    return {};
}

}  // namespace

const world::World& WorldEditor::GetWorld() const noexcept {
    return TargetRuntime.GetWorld();
}

const world::SceneEditSet& WorldEditor::GetSceneEdits() const noexcept {
    return std::as_const(TargetRuntime).GetSceneEdits();
}

world::World& WorldEditor::MutableWorld() const noexcept {
    return TargetRuntime.GetWorld();
}

UndoStep& WorldEditor::OpenStep() {
    return Undo.OpenStep(Source, TargetRuntime);
}

core::Result<void> WorldEditor::CheckNoParticleEffectOpen() const {
    if (TargetRuntime.FindOpenParticleEffect().empty()) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        "a particle effect is open, and its file holds emitters, not entities (particle_patch); load a scene to place "
        "entities"
    );
}

core::Result<void> WorldEditor::CheckNotDraggedByPerson(world::EntityId Entity) const {
    const world::World& SourceWorld = GetWorld();
    const auto* const Name = SourceWorld.TryGet<world::NameComponent>(Entity);
    const std::string Id = SourceWorld.GetUuid(Entity).ToString();
    return CheckNotDraggedByPerson(
        Id,
        std::format("entity '{}' ({})", Name != nullptr ? Name->Name : std::string(), Id)
    );
}

core::Result<void> WorldEditor::CheckNotDraggedByPerson(std::string_view Edited, std::string_view ShownName) const {
    if (!Undo.IsHeldByOther(Edited, Source)) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "the person is dragging a value of {} in the Editor right now, so nothing changed; try again when they let "
            "go",
            ShownName
        )
    );
}

core::Result<void> WorldEditor::CheckNotOpenPrefabRoot(world::EntityId Entity, std::string_view Verb) const {
    const world::EntityId Root = TargetRuntime.FindOpenPrefabRoot();
    if (!Root.IsValid() || Entity != Root) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format("the root of the open prefab cannot be {}: a prefab has exactly one root", Verb)
    );
}

// Every authored entity of an open prefab hangs under its root; what the preview stage holds is not part of it.
core::Result<void> WorldEditor::CheckStaysInOpenPrefab(world::EntityId Entity, const EntityChanges& Changes) const {
    const world::World& SourceWorld = GetWorld();
    const world::EntityId Root = TargetRuntime.FindOpenPrefabRoot();
    if (!Root.IsValid() || (Entity.IsValid() && SourceWorld.IsSpawnedAtRuntime(Entity))) {
        return {};
    }
    const bool SetsParent = Changes.Components.Contains("ChildOf");
    if (Entity == Root) {
        if (SetsParent) {
            return CheckNotOpenPrefabRoot(Entity, "put under a parent");
        }
        if (Changes.LookAt.has_value() || Changes.Components.Contains("Transform")) {
            return core::Fail(
                core::ErrorCode::Refused,
                "the root's Transform is not part of a prefab: each placed instance has its own; move, turn or scale "
                "the parts under the root instead"
            );
        }
        return {};
    }
    const bool LosesParent =
        std::ranges::contains(Changes.RemoveComponents, "ChildOf") || (SetsParent && SetsNoParent(Changes.Components));
    if (LosesParent) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "a part of the open prefab needs a ChildOf parent inside it (its root is {})",
                SourceWorld.GetUuid(Root).ToString()
            )
        );
    }
    if (!SetsParent) {
        return {};
    }
    const core::Result<core::Uuid> ParentId =
        core::FieldCodec<core::Uuid>::FromJson(Changes.Components["ChildOf"]["parent"]);
    if (ParentId && SourceWorld.IsSpawnedAtRuntime(SourceWorld.FindEntityByUuid(*ParentId))) {
        return core::Fail(
            core::ErrorCode::Refused,
            "that parent belongs to the preview stage, which is never saved; pick a parent inside the open prefab"
        );
    }
    return {};
}

core::Result<void> WorldEditor::CheckChanges(world::EntityId Entity, const EntityChanges& Changes) const {
    const world::World& SourceWorld = GetWorld();
    if (core::Result<void> Editable = CheckEditable(SourceWorld, Changes); !Editable) {
        return Editable;
    }
    if (!Changes.Components.IsNull()) {
        if (core::Result<void> Valid =
                SourceWorld.ValidateEntityComponentsJson(Entity, Changes.Components, core::FieldFilter::Editable);
            !Valid) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
        }
    }
    if (Changes.LookAt.has_value() && Changes.Components["Transform"].Contains("rotation")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at and Transform.rotation both set the entity's rotation; give only one of them"
        );
    }
    if (core::Result<void> Removable = SourceWorld.CheckComponentsRemovable(Changes.RemoveComponents); !Removable) {
        return Removable;
    }
    if (core::Result<void> Inside = CheckStaysInOpenPrefab(Entity, Changes); !Inside) {
        return Inside;
    }
    if (core::Result<void> Inside =
            world::CheckPartStaysInInstance(SourceWorld, Entity, Changes.Components, Changes.RemoveComponents);
        !Inside) {
        return Inside;
    }
    if (core::Result<void> Parenting =
            ValidateTransformParenting(SourceWorld, Entity, Changes.Components, Changes.LookAt.has_value());
        !Parenting) {
        return Parenting;
    }
    // What an instance's root gets, the prefab file gets, and with it every other instance.
    if (const auto* const Instance = SourceWorld.TryGet<world::PrefabComponent>(Entity)) {
        if (core::Result<void> Fits = world::CheckInstancesCanHold(SourceWorld, Instance->Path, Changes.Components);
            !Fits) {
            return Fits;
        }
    }
    if (core::Result<void> Lasting = CheckParentLasts(SourceWorld, Entity, Changes); !Lasting) {
        return Lasting;
    }
    if (std::string RuleErrors =
            SourceWorld.FindComponentRuleErrors(Entity, Changes.Components, Changes.RemoveComponents);
        !RuleErrors.empty()) {
        return core::Fail(core::ErrorCode::Refused, std::move(RuleErrors));
    }
    return {};
}

void WorldEditor::RecordSpawned(UndoStep& Step, world::EntityId Entity) {
    Step.RecordBeforeEntitySpawned(TargetRuntime, GetWorld().GetUuid(Entity), GetWorld().IsSpawnedAtRuntime(Entity));
    if (!world::IsPrefabInstanceMember(GetWorld(), Entity)) {
        TargetRuntime.GetSceneEdits().RecordSpawn(GetWorld(), Entity);
    }
}

void WorldEditor::RecordDespawned(UndoStep& Step, std::span<const world::EntityId> Removed) {
    for (const world::EntityId Entity : Removed) {
        Step.RecordBeforeEntityDespawned(TargetRuntime, Entity);
        world::RecordDespawnedWith(TargetRuntime.GetSceneEdits(), GetWorld(), Entity, Removed);
    }
}

core::Result<world::EntityId> WorldEditor::Spawn(
    const core::Uuid& Id,
    const std::string& Name,
    std::string_view PrimitiveMeshPath,
    const core::Json& AskedComponents,
    const std::optional<core::WorldPosition64>& LookAtPoint
) {
    if (core::Result<void> Allowed = CheckNoParticleEffectOpen(); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    world::World& TargetWorld = MutableWorld();
    core::Json Components = AskedComponents;
    if (const world::EntityId PrefabRoot = TargetRuntime.FindOpenPrefabRoot();
        PrefabRoot.IsValid() && SetsNoParent(Components)) {
        if (Components.IsNull()) {
            Components = core::Json::MakeObject();
        }
        Components["ChildOf"] = core::Json{{"parent", TargetWorld.GetUuid(PrefabRoot).ToString()}};
    }
    if (!PrimitiveMeshPath.empty()) {
        core::Json WithPrimitive{
            {"Transform", core::Json::MakeObject()},
            {"Mesh", {{"mesh_asset_path", PrimitiveMeshPath}}},
        };
        // A Collider works only on an entity without a parent.
        if (SetsNoParent(Components)) {
            WithPrimitive["Collider"] = MakePrimitiveCollider(PrimitiveMeshPath);
        }
        if (!Components.IsNull()) {
            WithPrimitive.MergePatch(Components);
        }
        Components = std::move(WithPrimitive);
    }
    if (core::Result<void> Checked =
            CheckChanges(world::EntityId{}, EntityChanges{.Components = Components, .LookAt = LookAtPoint});
        !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const world::EntityId Created = TargetWorld.SpawnWithUuid(Name, Id);
    if (!Created.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("an entity with uuid {} already exists; use entity_patch to change it", Id.ToString())
        );
    }
    if (!Components.IsNull()) {
        if (core::Result<void> Applied =
                TargetWorld.ApplyEntityComponentsJson(Created, Components, core::FieldFilter::Editable);
            !Applied) {
            TargetWorld.Despawn(Created);
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
        }
    }
    if (LookAtPoint.has_value()) {
        LookAt(TargetWorld, Created, *LookAtPoint);
    }
    TargetWorld.SyncTransforms();
    RecordSpawned(OpenStep(), Created);
    return Created;
}

core::Result<world::EntityId> WorldEditor::SpawnPrefab(
    const world::PendingPrefabSpawn& Spawn,
    const std::optional<core::WorldPosition64>& LookAtPoint
) {
    if (core::Result<void> Allowed = CheckNoParticleEffectOpen(); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    world::World& TargetWorld = MutableWorld();
    if (TargetRuntime.FindOpenPrefabRoot().IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "a prefab cannot hold another prefab, and a prefab is open; add its parts with entity_spawn, or load a "
            "scene to place instances"
        );
    }
    if (LookAtPoint.has_value() && Spawn.Options.Parent.IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at cannot be combined with parent: the root's rotation is relative to its parent"
        );
    }
    if (!TargetRuntime.GetVfs().Exists(Spawn.Prefab.GetPath())) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("prefab '{}' has no file, so a scene with it could not load it again", Spawn.Prefab.GetPath())
        );
    }
    if (core::Result<void> Spawned = world::SpawnPrefabNow(TargetWorld, Spawn); !Spawned) {
        return core::Fail(std::move(Spawned).error());
    }
    const world::EntityId Root = TargetWorld.FindEntityByUuid(Spawn.RootUuid);
    if (LookAtPoint.has_value()) {
        LookAt(TargetWorld, Root, *LookAtPoint);
    }
    TargetWorld.SyncTransforms();
    RecordSpawned(OpenStep(), Root);
    return Root;
}

core::Result<world::EntityCopies> WorldEditor::Duplicate(std::span<const world::EntityId> Roots) {
    if (core::Result<void> Allowed = CheckNoParticleEffectOpen(); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    for (const world::EntityId Root : Roots) {
        if (core::Result<void> Allowed = CheckNotOpenPrefabRoot(Root, "duplicated"); !Allowed) {
            return core::Fail(std::move(Allowed).error());
        }
    }
    return RecordCopies(world::DuplicateEntities(MutableWorld(), Roots));
}

core::Result<world::EntityCopies> WorldEditor::Paste(const core::Json& Copied) {
    if (core::Result<void> Allowed = CheckNoParticleEffectOpen(); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return RecordCopies(world::PasteEntities(MutableWorld(), Copied, TargetRuntime.FindOpenPrefabRoot()));
}

core::Result<world::EntityCopies> WorldEditor::RecordCopies(core::Result<world::EntityCopies> Copies) {
    if (!Copies) {
        return Copies;
    }
    UndoStep& Step = OpenStep();
    for (const world::EntityId Copy : Copies->All) {
        RecordSpawned(Step, Copy);
    }
    return Copies;
}

core::Result<void> WorldEditor::ApplyFields(world::EntityId Entity, const core::Json& Components) {
    if (core::Result<void> Applied =
            TargetRuntime.EditEntityComponents(Entity, Components, core::FieldFilter::Editable);
        !Applied) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
    }
    for (const auto& [Component, Fields] : Components.Members()) {
        TargetRuntime.GetSceneEdits().RecordFields(GetWorld(), Entity, Component, KeysOf(Fields));
    }
    return {};
}

core::Result<core::Json> WorldEditor::ReadEditedField(
    const core::Uuid& Id,
    const std::string& Component,
    const std::string& Field
) const {
    if (const auto* const Edits = TargetRuntime.GetSceneEdits().FindEntityEdits(Id)) {
        const auto Changed = Edits->ChangedFields.find(Component);
        const core::Json* const Fields = Edits->Kind == world::EntityEditKind::Spawned
            ? Edits->SpawnedEntry["components"].Find(Component)
            : Changed != Edits->ChangedFields.end() ? &Changed->second
                                                    : nullptr;
        if (const core::Json* const Value = Fields != nullptr ? Fields->Find(Field) : nullptr) {
            return *Value;
        }
    }
    world::World Saved;
    if (core::Result<void> Read = TargetRuntime.ReadSavedScene(Saved); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return ReadComponent(Saved, Saved.FindEntityByUuid(Id), Component)[Field];
}

core::Result<core::Json> WorldEditor::ReadEditedNumbers(world::EntityId Entity, const core::Json& Components) const {
    core::Json Edited = core::Json::MakeObject();
    if (!TargetRuntime.HasPlayStarted()) {
        return Edited;
    }
    for (const auto& [Component, Fields] : Components.Members()) {
        for (const auto& [Field, Value] : Fields.Members()) {
            if (!KeepsNumbers(Value)) {
                continue;
            }
            const core::Result<core::Json> Before = ReadEditedField(GetWorld().GetUuid(Entity), Component, Field);
            if (!Before) {
                return core::Fail(Before.error());
            }
            if (core::Json Filled = FillKeptNumbers(Value, *Before); !KeepsNumbers(Filled)) {
                Edited[Component][Field] = std::move(Filled);
            }
        }
    }
    return Edited;
}

core::Result<void> WorldEditor::Change(world::EntityId Entity, const EntityChanges& Asked) {
    const core::Result<EntityChanges> Whole =
        Asked.KeepWorldTransform ? WithKeptPlace(GetWorld(), Entity, Asked) : Asked;
    if (!Whole) {
        return core::Fail(Whole.error());
    }
    EntityChanges Changes = *Whole;
    Changes.Components = WithKeptNumbers(GetWorld(), Entity, Whole->Components);
    if (Changes.Name.has_value()) {
        Changes.Name = std::string(core::TrimAscii(*Changes.Name));
        if (Changes.Name->empty()) {
            return core::Fail(core::ErrorCode::InvalidData, "an entity's name cannot be blank");
        }
        const auto* const Current = GetWorld().TryGet<world::NameComponent>(Entity);
        if (Current != nullptr && Current->Name == *Changes.Name) {
            Changes.Name.reset();
        }
    }
    if (Changes.IsEmpty()) {
        return {};
    }
    if (core::Result<void> Free = CheckNotDraggedByPerson(Entity); !Free) {
        return Free;
    }
    if (core::Result<void> Checked = CheckChanges(Entity, Changes); !Checked) {
        return Checked;
    }
    world::World& TargetWorld = MutableWorld();
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    RecordBefore(OpenStep(), TargetRuntime, Entity, Changes);
    if (Changes.Name.has_value()) {
        TargetWorld.GetOrAdd<world::NameComponent>(Entity).Name = *Changes.Name;
        SceneEdits.RecordName(TargetWorld, Entity);
    }
    if (!Changes.Components.IsNull()) {
        const core::Result<core::Json> Edited = ReadEditedNumbers(Entity, Whole->Components);
        if (!Edited) {
            return core::Fail(Edited.error());
        }
        if (core::Result<void> Applied = ApplyFields(Entity, Changes.Components); !Applied) {
            return Applied;
        }
        SceneEdits.ReplaceRecordedFields(TargetWorld.GetUuid(Entity), *Edited);
    }
    if (!Changes.RemoveComponents.empty()) {
        if (core::Result<void> Removed = TargetWorld.RemoveEntityComponentsByName(Entity, Changes.RemoveComponents);
            !Removed) {
            return core::Fail(core::ErrorCode::Refused, std::move(Removed).error().Message);
        }
        for (const std::string& Component : Changes.RemoveComponents) {
            SceneEdits.RecordComponentRemoved(TargetWorld, Entity, Component);
        }
        TargetWorld.SyncTransforms();
    }
    if (Changes.LookAt.has_value()) {
        return ApplyFields(Entity, LookAtRotationPatch(TargetWorld, Entity, *Changes.LookAt));
    }
    return {};
}

std::vector<std::string> WorldEditor::DescribePlacementProblems(world::EntityId Entity) const {
    if (Source.GetKind() == EditSource::Kind::Person || TargetRuntime.FindOpenPrefabRoot().IsValid()) {
        return {};
    }
    constexpr usize MaxOverlaps = 5;
    const world::World& SourceWorld = GetWorld();
    const auto NameOf = [&SourceWorld](world::EntityId Other) {
        const auto* const Name = SourceWorld.TryGet<world::NameComponent>(Other);
        return Name != nullptr && !Name->Name.empty() ? Name->Name : SourceWorld.GetUuid(Other).ToString();
    };
    const runtime::PlacementInfo Info = runtime::CheckPlacement(SourceWorld, TargetRuntime.GetAssetManager(), Entity);
    std::vector<std::string> Problems;
    if (Info.Floating.has_value()) {
        Problems.push_back(
            Info.Floating->Below.IsValid()
                ? std::format("floats {:.2f} m above '{}'", Info.Floating->HeightM, NameOf(Info.Floating->Below))
                : "floats, with nothing below it"
        );
    }
    for (const runtime::PlacementOverlap& Overlap : Info.Overlaps | std::views::take(MaxOverlaps)) {
        Problems.push_back(
            std::format(
                "overlaps '{}'; moving it by [{:.2f}, {:.2f}, {:.2f}] takes it out",
                NameOf(Overlap.Other),
                Overlap.WayOutM.x,
                Overlap.WayOutM.y,
                Overlap.WayOutM.z
            )
        );
    }
    if (Info.Overlaps.size() > MaxOverlaps) {
        Problems.push_back(std::format("overlaps {} more", Info.Overlaps.size() - MaxOverlaps));
    }
    return Problems;
}

core::Result<std::vector<core::Uuid>> WorldEditor::Despawn(world::EntityId Root) {
    if (core::Result<void> Allowed = CheckNotOpenPrefabRoot(Root, "removed"); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    world::World& TargetWorld = MutableWorld();
    const std::vector<world::EntityId> Members = TargetWorld.CollectWithDescendants(Root);
    for (const world::EntityId Member : Members) {
        if (core::Result<void> Free = CheckNotDraggedByPerson(Member); !Free) {
            return core::Fail(std::move(Free).error());
        }
    }
    if (core::Result<void> Allowed = world::CheckPartsCanGo(TargetWorld, Members); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    RecordDespawned(OpenStep(), Members);
    std::vector<core::Uuid> Removed;
    Removed.reserve(Members.size());
    for (const world::EntityId Member : Members) {
        Removed.push_back(TargetWorld.GetUuid(Member));
    }
    TargetWorld.Despawn(Root);
    return Removed;
}

std::vector<core::Uuid> WorldEditor::ListDiscardedWith(
    const world::World& Saved,
    std::span<const core::Uuid> Picked
) const {
    const world::World& SourceWorld = GetWorld();
    const world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    std::vector<core::Uuid> Discarded;
    const auto Add = [&](const core::Uuid& Id) {
        const auto IsId = [&Id](const core::Uuid& Other) {
            return Other == Id;
        };
        if (SceneEdits.FindEntityEdits(Id) != nullptr && std::ranges::none_of(Discarded, IsId)) {
            Discarded.push_back(Id);
        }
    };
    const auto AddIfDespawned = [&](const core::Uuid& Id) {
        if (const auto* const Edits = SceneEdits.FindEntityEdits(Id);
            Edits != nullptr && Edits->Kind == world::EntityEditKind::Despawned) {
            Add(Id);
        }
    };
    for (const core::Uuid& Id : Picked) {
        Add(Id);
    }
    usize Visited = 0;
    while (Visited < Discarded.size()) {
        const core::Uuid Id = Discarded[Visited];
        ++Visited;
        const world::SceneEditSet::EntityEdits& Edits = *SceneEdits.FindEntityEdits(Id);
        if (const world::EntityId Entity = SourceWorld.FindEntityByUuid(Id);
            Edits.Kind == world::EntityEditKind::Spawned && Entity.IsValid()) {
            for (const world::EntityId Member : SourceWorld.CollectWithDescendants(Entity)) {
                Add(SourceWorld.GetUuid(Member));
            }
            for (const core::Uuid& Part : world::ListPrefabInstanceMembers(SourceWorld, Entity)) {
                AddIfDespawned(Part);
            }
        }
        const world::EntityId InFile = Saved.FindEntityByUuid(Id);
        if (!InFile.IsValid()) {
            continue;
        }
        if (const auto* const ChildOf = Saved.TryGet<world::ChildOfComponent>(InFile)) {
            AddIfDespawned(ChildOf->Parent.Id);
        }
        if (Edits.Kind == world::EntityEditKind::Despawned || Edits.ReplacesFileEntry) {
            for (const world::EntityId Member : Saved.CollectWithDescendants(InFile)) {
                AddIfDespawned(Saved.GetUuid(Member));
            }
        }
    }
    return Discarded;
}

core::Result<void> WorldEditor::RestoreSavedFields(
    UndoStep& Step,
    const world::World& Saved,
    world::EntityId Entity,
    const world::SceneEditSet::EntityEdits& Edits
) {
    world::World& TargetWorld = MutableWorld();
    const world::EntityId InFile = Saved.FindEntityByUuid(TargetWorld.GetUuid(Entity));
    const core::Json Whole = Saved.SerializeEntity(InFile, core::FieldFilter::Saved);
    const core::Json& SavedComponents = Whole["components"];
    core::Json Restored = core::Json::MakeObject();
    std::vector<std::string> Added;
    for (const auto& [Component, Fields] : Edits.ChangedFields) {
        const core::Json* const SavedFields = SavedComponents.Find(Component);
        if (SavedFields == nullptr) {
            Step.RecordBeforeComponentRemoved(TargetRuntime, Entity, Component);
            Added.push_back(Component);
            continue;
        }
        Step.RecordBeforeComponentFields(TargetRuntime, Entity, Component, KeysOf(Fields));
        for (const std::string& Field : KeysOf(Fields)) {
            if (const core::Json* const Value = SavedFields->Find(Field)) {
                Restored[Component][Field] = *Value;
            }
        }
    }
    for (const std::string& Component : Edits.RemovedComponents) {
        if (const core::Json* const SavedFields = SavedComponents.Find(Component)) {
            Step.RecordBeforeComponentFields(TargetRuntime, Entity, Component, KeysOf(*SavedFields));
            Restored[Component] = *SavedFields;
        }
    }
    if (Edits.FindName().has_value()) {
        Step.RecordBeforeName(TargetRuntime, Entity);
        TargetWorld.GetOrAdd<world::NameComponent>(Entity).Name = Whole.StringOr("name");
    }
    if (core::Result<void> Applied = TargetRuntime.EditEntityComponents(Entity, Restored, core::FieldFilter::All);
        !Applied) {
        return Applied;
    }
    return TargetWorld.RemoveEntityComponentsByName(Entity, Added);
}

// The parts of an instance that no file has yet go back to what its prefab gives.
core::Result<void> WorldEditor::PlaceNewInstances(world::World& Saved, std::span<const core::Uuid> Discarded) const {
    const world::World& SourceWorld = GetWorld();
    core::Result<void> Placed;
    SourceWorld.Each<world::PrefabComponent>([&](world::EntityId Root, const world::PrefabComponent& Instance) {
        const core::Uuid Id = SourceWorld.GetUuid(Root);
        const auto* const Edits = TargetRuntime.GetSceneEdits().FindEntityEdits(Id);
        const bool IsNew =
            Edits != nullptr && Edits->Kind == world::EntityEditKind::Spawned && !Saved.FindEntityByUuid(Id).IsValid();
        if (Placed && IsNew && !std::ranges::contains(Discarded, Id)) {
            Placed = world::SpawnPrefabNow(Saved, {.Prefab = Instance.Path, .RootUuid = Id});
        }
    });
    return Placed;
}

core::Result<std::vector<core::Uuid>> WorldEditor::Discard(std::span<const core::Uuid> Picked) {
    world::World& TargetWorld = MutableWorld();
    world::World Saved(TargetWorld.GetRandomSeed());
    if (core::Result<void> Read = TargetRuntime.ReadSavedScene(Saved); !Read) {
        return core::Fail(std::move(Read).error());
    }
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    std::vector<core::Uuid> Discarded = ListDiscardedWith(Saved, Picked);
    if (core::Result<void> Placed = PlaceNewInstances(Saved, Discarded); !Placed) {
        return core::Fail(std::move(Placed).error());
    }
    std::vector<core::Uuid> Spawned;
    std::vector<core::Uuid> Changed;
    std::vector<core::Uuid> FromFile;
    for (const core::Uuid& Id : Discarded) {
        const world::SceneEditSet::EntityEdits& Edits = *SceneEdits.FindEntityEdits(Id);
        const world::EntityId Entity = TargetWorld.FindEntityByUuid(Id);
        if (Entity.IsValid()) {
            if (core::Result<void> Free = CheckNotDraggedByPerson(Entity); !Free) {
                return core::Fail(std::move(Free).error());
            }
        }
        const bool InFile = Saved.FindEntityByUuid(Id).IsValid();
        if (Edits.Kind == world::EntityEditKind::Spawned && Entity.IsValid()) {
            Spawned.push_back(Id);
        }
        if (InFile && (Edits.Kind == world::EntityEditKind::Despawned || Edits.ReplacesFileEntry)) {
            FromFile.push_back(Id);
        }
        if (Edits.Kind == world::EntityEditKind::Spawned || Edits.Kind == world::EntityEditKind::Despawned ||
            !Entity.IsValid()) {
            continue;
        }
        const std::optional<world::PrefabInstanceInfo> Instance = world::FindPrefabInstanceOf(TargetWorld, Entity);
        if (Instance.has_value() && std::ranges::contains(Discarded, TargetWorld.GetUuid(Instance->Root))) {
            const auto* const RootEdits = SceneEdits.FindEntityEdits(TargetWorld.GetUuid(Instance->Root));
            if (RootEdits->Kind == world::EntityEditKind::Spawned && !InFile) {
                continue;  // leaves with its root
            }
        }
        if (!InFile) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("the scene file has no entity {} to go back to; scene_reload loads it again", Id.ToString())
            );
        }
        Changed.push_back(Id);
    }

    UndoStep& Step = OpenStep();
    for (const core::Uuid& Id : Changed) {
        const world::EntityId Entity = TargetWorld.FindEntityByUuid(Id);
        if (core::Result<void> Restored = RestoreSavedFields(Step, Saved, Entity, *SceneEdits.FindEntityEdits(Id));
            !Restored) {
            return core::Fail(std::move(Restored).error().WithContext(Id.ToString()));
        }
    }
    for (const core::Uuid& Id : Spawned) {
        const world::EntityId Entity = TargetWorld.FindEntityByUuid(Id);
        if (!Entity.IsValid()) {
            continue;  // left with its parent
        }
        for (const world::EntityId Member : TargetWorld.CollectWithDescendants(Entity)) {
            Step.RecordBeforeEntityDespawned(TargetRuntime, Member);
        }
        TargetWorld.Despawn(Entity);
    }
    for (const core::Uuid& Id : FromFile) {
        const core::Json Whole = Saved.SerializeEntity(Saved.FindEntityByUuid(Id), core::FieldFilter::Saved);
        const world::EntityId Entity = TargetWorld.SpawnWithUuid(Whole.StringOr("name"), Id);
        Step.RecordBeforeEntitySpawned(TargetRuntime, Id, false);
        if (core::Result<void> Applied =
                TargetWorld.ApplyEntityComponentsJson(Entity, Whole["components"], core::FieldFilter::All);
            !Applied) {
            return core::Fail(std::move(Applied).error().WithContext(Id.ToString()));
        }
    }
    for (const core::Uuid& Id : Discarded) {
        Step.RecordBeforeSceneEditsChange(TargetRuntime, Id);
        SceneEdits.DiscardEntityEdits(Id);
    }
    TargetWorld.SyncTransforms();
    return Discarded;
}

core::Result<std::string> WorldEditor::FindNewPrefabFile(const core::PrefabPath& Path) const {
    std::string Physical = TargetRuntime.GetVfs().ResolveMountedWritePath(Path.GetPath());
    if (Physical.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' is not inside a writable VFS mount", Path.GetPath())
        );
    }
    std::error_code FileError;
    if (std::filesystem::exists(platform::Utf8ToPath(Physical), FileError)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' already exists; pick another name, or open the existing prefab to edit it",
                Path.GetPath()
            )
        );
    }
    return Physical;
}

core::Result<std::shared_ptr<const world::PrefabTemplate>> WorldEditor::WriteNewPrefabFile(
    const core::PrefabPath& Path,
    const std::string& Physical,
    const core::Json& File
) {
    world::World& TargetWorld = MutableWorld();
    std::vector<std::filesystem::path> NewFolders = ListMissingFolders(platform::Utf8ToPath(Physical));
    if (core::Result<void> Written =
            TargetRuntime.GetVfs().WriteTextAtomic(Path.GetPath(), core::ToCanonicalJsonText(File));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("prefab"));
    }
    // A deleted prefab of the same name may still be read.
    TargetWorld.GetPrefabs().Forget(Path);
    auto ReadBack = TargetWorld.GetPrefabs().GetOrLoad(TargetWorld, Path);
    if (!ReadBack) {
        std::error_code FileError;
        std::filesystem::remove(platform::Utf8ToPath(Physical), FileError);
        return core::Fail(ReadBack.error().WithContext("the new prefab does not read back, so nothing changed"));
    }
    OpenStep().RecordNewPrefabFile(TargetRuntime.GetVfs(), Path.GetPath(), std::move(NewFolders));
    return ReadBack;
}

core::Result<void> WorldEditor::CreatePrefabVariant(const core::PrefabPath& Base, const core::PrefabPath& Path) {
    world::World& TargetWorld = MutableWorld();
    if (const auto Read = world::ReadPrefabFile(TargetWorld, TargetRuntime.GetVfs(), Base); !Read) {
        return core::Fail(Read.error());
    }
    const core::Result<std::string> Physical = FindNewPrefabFile(Path);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    if (const auto Written = WriteNewPrefabFile(Path, *Physical, world::MakeEmptyPrefabVariant(Base)); !Written) {
        return core::Fail(Written.error());
    }
    return {};
}

core::Result<world::EntityId> WorldEditor::SaveAsPrefab(world::EntityId Root, const core::PrefabPath& Path) {
    if (TargetRuntime.FindOpenPrefabRoot().IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "a prefab cannot hold another prefab, and a prefab is open; scene_save with another path saves a copy of it"
        );
    }
    if (TargetRuntime.HasPlayStarted()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the game is playing, so the prefab would keep what the game changed; stop it (sim_stop) first"
        );
    }
    world::World& TargetWorld = MutableWorld();
    const std::vector<world::EntityId> Selection = TargetWorld.CollectWithDescendants(Root);
    for (const world::EntityId Entity : Selection) {
        if (core::Result<void> Free = CheckNotDraggedByPerson(Entity); !Free) {
            return core::Fail(std::move(Free).error());
        }
    }
    const core::Result<std::string> Physical = FindNewPrefabFile(Path);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    core::Result<core::Json> Prefab = world::BuildPrefabFromEntities(TargetWorld, Root);
    if (!Prefab) {
        return core::Fail(std::move(Prefab).error());
    }

    world::PendingPrefabSpawn Spawn{.Prefab = Path, .RootUuid = TargetWorld.GetUuid(Root)};
    if (const auto* const Placement = TargetWorld.TryGet<world::TransformComponent>(Root)) {
        Spawn.Options.Position = Placement->Position;
        Spawn.Options.Rotation = Placement->Rotation;
        Spawn.Options.Scale = Placement->Scale;
    }
    if (const auto* const Parent = TargetWorld.TryGet<world::ChildOfComponent>(Root)) {
        Spawn.Options.Parent = Parent->Parent;
    }
    if (const auto* const Name = TargetWorld.TryGet<world::NameComponent>(Root)) {
        Spawn.Options.Name = Name->Name;
    }

    world::SceneSerializer::ToFileForm(TargetWorld, *Prefab);
    const auto Written = WriteNewPrefabFile(Path, *Physical, *Prefab);
    if (!Written) {
        return core::Fail(Written.error());
    }
    UndoStep& Step = OpenStep();

    std::map<core::Uuid, core::Uuid> Moved;
    for (const world::EntityId Entity : Selection) {
        const core::Uuid Id = TargetWorld.GetUuid(Entity);
        Moved.emplace(Id, MakePrefabInstanceUuid(Spawn.RootUuid, **Written, world::MakePrefabLocalUuid(Id)));
    }
    RecordDespawned(Step, Selection);
    const std::vector<world::EntityFields> LinksIntoIt = world::FindMovedLinks(TargetWorld, Moved);
    TargetWorld.Despawn(Root);
    if (core::Result<void> Spawned = world::SpawnPrefabNow(TargetWorld, Spawn); !Spawned) {
        return core::Fail(
            Spawned.error().Code,
            std::format(
                "'{}' was written but the instance could not replace the selection (undo to get it back): {}",
                Path.GetPath(),
                Spawned.error().Message
            )
        );
    }
    for (const world::EntityFields& Linking : LinksIntoIt) {
        for (const auto& [Component, Fields] : Linking.Components.Members()) {
            Step.RecordBeforeComponentFields(TargetRuntime, Linking.Entity, Component, KeysOf(Fields));
        }
        if (core::Result<void> Linked = ApplyFields(Linking.Entity, Linking.Components); !Linked) {
            return core::Fail(std::move(Linked).error());
        }
    }
    const world::EntityId Instance = TargetWorld.FindEntityByUuid(Spawn.RootUuid);
    TargetWorld.SyncTransforms();
    TargetRuntime.GetSceneEdits().RecordSpawn(TargetWorld, Instance);
    return Instance;
}

core::Result<void> WorldEditor::UnpackPrefab(world::EntityId Root) {
    world::World& TargetWorld = MutableWorld();
    if (!TargetWorld.Has<world::PrefabComponent>(Root)) {
        return core::Fail(core::ErrorCode::InvalidData, "only the top entity of a prefab instance can be unpacked");
    }
    if (Root == TargetRuntime.FindOpenPrefabRoot()) {
        return core::Fail(core::ErrorCode::Refused, "this is the prefab itself, which is open here");
    }
    if (TargetRuntime.HasPlayStarted()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the game is playing, so the entities would keep what the game changed; stop it (sim_stop) first"
        );
    }
    std::vector<core::Uuid> Parts = world::ListPrefabInstanceMembers(TargetWorld, Root);
    Parts.insert(Parts.begin(), TargetWorld.GetUuid(Root));
    for (const core::Uuid& Id : Parts) {
        if (core::Result<void> Free = CheckNotDraggedByPerson(TargetWorld.FindEntityByUuid(Id)); !Free) {
            return Free;
        }
    }
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    UndoStep& Step = OpenStep();
    Step.RecordBeforeComponentRemoved(TargetRuntime, Root, world::PrefabComponent::DescribeType().Name);
    for (const core::Uuid& Id : Parts) {
        Step.RecordBeforeSceneEditsChange(TargetRuntime, Id);
    }
    TargetWorld.Remove<world::PrefabComponent>(Root);
    // The file's entry of the instance gives way to one that holds every value.
    SceneEdits.RecordDespawned(TargetWorld, Root);
    for (const core::Uuid& Id : Parts) {
        const world::EntityId Part = TargetWorld.FindEntityByUuid(Id);
        if (Part != Root) {
            SceneEdits.DiscardEntityEdits(Id);
        }
        if (TargetWorld.IsAlive(Part)) {
            SceneEdits.RecordSpawn(TargetWorld, Part);
        }
    }
    return {};
}

core::Result<core::Json> WorldEditor::PatchTuning(std::string_view Domain, const core::Json& Patch) {
    const auto ReadFields = [this, Domain] {
        core::Json Fields = core::Json::MakeObject();
        const core::Json Live = GetWorld().TuningToJson(Domain, core::FieldFilter::Editable);
        for (const auto& [Key, Value] : Live.Members()) {
            if (!GetWorld().FindTuning(Domain)->IsViewOption(Key)) {
                Fields[Key] = Value;
            }
        }
        return Fields;
    };
    if (core::Result<void> Free = CheckNotDraggedByPerson(Domain, std::format("tuning '{}'", Domain)); !Free) {
        return core::Fail(std::move(Free).error());
    }
    const core::Json Before = ReadFields();
    core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Domain, Patch);
    if (!Patched) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Patched).error().Message);
    }
    if (const core::Json Now = ReadFields(); Now != Before) {
        OpenStep().RecordAfterTuningPatch(Domain, Before, Now);
    }
    return Patched;
}

core::Result<core::Json> WorldEditor::PatchMaterial(std::string_view Path, const core::Json& Fields) {
    if (core::Result<void> Free = CheckNotDraggedByPerson(Path, std::format("material '{}'", Path)); !Free) {
        return core::Fail(std::move(Free).error());
    }
    const core::Json Before = runtime::DescribeMaterialLook(TargetRuntime, Path);
    core::Result<core::Json> Patched = agent::PatchMaterial(TargetRuntime, Path, Fields);
    if (Patched) {
        OpenStep().RecordAfterMaterialChange(Path, Before, runtime::DescribeMaterialLook(TargetRuntime, Path));
    }
    return Patched;
}

u32 WorldEditor::ResetMaterials(std::string_view Path) {
    const core::Json Before = runtime::CaptureMaterialOverrides(TargetRuntime);
    const u32 ResetCount = runtime::ResetMaterialOverrides(TargetRuntime, Path);
    for (const auto& [Overridden, Look] : Before.Members()) {
        if (Path.empty() || Path == Overridden) {
            OpenStep()
                .RecordAfterMaterialChange(Overridden, Look, runtime::DescribeMaterialLook(TargetRuntime, Overridden));
        }
    }
    return ResetCount;
}

core::Result<std::string> WorldEditor::PatchParticleEffect(std::string_view AskedPath, const core::Json& Patch) {
    return ChangeParticleEffect(AskedPath, [&](const std::string& Path) {
        return TargetRuntime.GetParticleEffectEdits().Patch(Path, Patch);
    });
}

core::Result<std::string> WorldEditor::ResetParticleEffect(std::string_view AskedPath) {
    return ChangeParticleEffect(AskedPath, [&](const std::string& Path) {
        return TargetRuntime.GetParticleEffectEdits().Reset(Path);
    });
}

core::Result<std::string> WorldEditor::ChangeParticleEffect(
    std::string_view AskedPath,
    const std::function<core::Result<void>(const std::string&)>& Change
) {
    core::Result<std::string> Path = ResolveParticleEffectPath(TargetRuntime, AskedPath);
    if (!Path) {
        return Path;
    }
    if (core::Result<void> Free = CheckNotDraggedByPerson(*Path, std::format("effect '{}'", *Path)); !Free) {
        return core::Fail(std::move(Free).error());
    }
    const core::Result<runtime::ParticleEffectState> Before = TargetRuntime.GetParticleEffectEdits().Read(*Path);
    if (!Before) {
        return core::Fail(Before.error());
    }
    if (core::Result<void> Changed = Change(*Path); !Changed) {
        return core::Fail(std::move(Changed).error());
    }
    const core::Result<runtime::ParticleEffectState> Now = TargetRuntime.GetParticleEffectEdits().Read(*Path);
    if (!Now) {
        return core::Fail(Now.error());
    }
    if (!(Now->Root == Before->Root)) {
        OpenStep().RecordAfterParticleEffectEdit(*Path, Before->Root, Now->Root);
    }
    return Path;
}

}  // namespace plana::agent
