#include "DetailsPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <ranges>
#include <utility>

#include "DialogPanel.h"
#include "EditorContext.h"
#include "EntityLinkPicker.h"
#include "EntityNotes.h"
#include "EntityRows.h"
#include "ValueEditor.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/asset/MaterialRule.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

const core::TypeDescriptor& EditorDetailsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorDetailsResource>("What the Details page shows")
            .Field("Title", &EditorDetailsResource::Title)
            .Field("Note", &EditorDetailsResource::Note)
            .Field("CanAdd", &EditorDetailsResource::CanAdd)
            .Field("CanOpenPrefab", &EditorDetailsResource::CanOpenPrefab)
            .Field("Search", &EditorDetailsResource::Search)
            .Field("Rows", &EditorDetailsResource::Rows)
            .Build();
    return Descriptor;
}

namespace {

// Adds the material paths Mesh draws with: a cooked mesh's slots, or every mesh's slots of a cooked model. None while a
// mesh is still loading.
void AddMeshMaterials(asset::AssetManager& Assets, std::string_view Mesh, std::vector<std::string>& Out) {
    if (const asset::CookedModelEntry* Model = Assets.FindCookedModel(Mesh); Model != nullptr) {
        for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
            if (!Node.MeshLogicalPath.empty()) {
                AddMeshMaterials(Assets, Node.MeshLogicalPath, Out);
            }
        }
        return;
    }
    if (asset::IsBuiltinPrimitiveMeshPath(Mesh)) {
        return;
    }
    const asset::MeshLease Lease = Assets.LoadMeshAsync(Mesh);
    if (!Lease.HoldsSlot() || Assets.GetState(Lease.Get()) != asset::AssetLoadState::Ready) {
        return;
    }
    if (const asset::MeshAssetPtr Data = Assets.TryGetMesh(Lease.Get()); Data != nullptr) {
        for (const std::string& Path : Data->MaterialSlotPaths) {
            if (!Path.empty() && !std::ranges::contains(Out, Path)) {
                Out.push_back(Path);
            }
        }
    }
}

// False for a component that only holds what the engine or the game computes while it runs; agents read those values
// with entity_inspect.
bool IsEditedByPeople(const world::IComponentPool& Pool) {
    const std::vector<core::FieldDescriptor>& Fields = Pool.GetTypeDescriptor().Fields;
    return Pool.IsEditable() && (Fields.empty() || std::ranges::any_of(Fields, IsShownField));
}

// The cooked materials the entity and the entities under it draw with, in the order found.
std::vector<std::string> ListEntityMaterials(
    asset::AssetManager& Assets,
    const world::World& WorldRef,
    world::EntityId Selected
) {
    std::vector<std::string> Out;
    if (!WorldRef.IsAlive(Selected)) {
        return Out;
    }
    WorldRef.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent& Mesh) {
        if (!IsUnder(WorldRef, Entity, Selected)) {
            return;
        }
        const auto* Override = WorldRef.TryGet<world::MaterialOverrideComponent>(Entity);
        if (Override != nullptr && Override->MaterialAssetPath.IsSet()) {
            const std::string& Path = Override->MaterialAssetPath.GetPath();
            if (Path != asset::BuiltinGridMaterialPath && !std::ranges::contains(Out, Path)) {
                Out.push_back(Path);
            }
            return;
        }
        if (Mesh.MeshAssetPath.IsSet()) {
            AddMeshMaterials(Assets, Mesh.MeshAssetPath.GetPath(), Out);
        }
    });
    return Out;
}

// The entity's components as Details lists them: where it is first, then by name.
std::vector<const world::IComponentPool*> ListDetailsPools(const world::World& WorldRef, world::EntityId Entity) {
    std::vector<const world::IComponentPool*> Pools = WorldRef.GetEntityComponentPools(Entity);
    std::ranges::stable_partition(Pools, [](const world::IComponentPool* Pool) {
        return Pool->GetTypeDescriptor().Name == world::TransformComponent::DescribeType().Name;
    });
    return Pools;
}

// ComponentName and what it needs, each with its default values; empty when Entity has it.
core::Json ListWithRequired(const world::World& WorldRef, world::EntityId Entity, const std::string& ComponentName) {
    core::Json Listed = core::Json::MakeObject();
    std::vector<std::string> Waiting = {ComponentName};
    while (!Waiting.empty()) {
        const std::string Name = std::move(Waiting.back());
        Waiting.pop_back();
        const world::IComponentPool* const Pool = WorldRef.FindPoolByName(Name);
        if (Pool == nullptr || Pool->GetRaw(Entity) != nullptr || Listed.Contains(Name)) {
            continue;
        }
        Listed[Name] = core::Json::MakeObject();
        const auto& Required = Pool->GetTypeDescriptor().RequiredComponents;
        Waiting.insert(Waiting.end(), Required.begin(), Required.end());
    }
    return Listed;
}

}  // namespace

ShellPanel DetailsPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/details.ui.json",
        .Parent = "details",
        .RegisterResource = &RegisterPanelResource<EditorDetailsResource>,
    };
}

void DetailsPanel::Update() {
    if (const world::EntityId Active = Editor.Selection.GetActive(); Active != ShownEntity) {
        ShownEntity = Active;
        Editor.Shell.ScrollToStart("inspector_rows");
    }
    auto& State = Editor.Shell.GetResource<EditorDetailsResource>();
    FieldRows Shown;
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId SelectedEntity = Editor.Selection.GetActive();
    State.CanAdd = WorldRef.IsAlive(SelectedEntity);
    State.CanOpenPrefab = false;
    EditedEntities.clear();
    for (const world::EntityId Entity : std::views::reverse(Editor.Selection.GetAll())) {
        if (WorldRef.IsAlive(Entity)) {
            EditedEntities.push_back(WorldRef.GetUuid(Entity));
        }
    }
    if (!WorldRef.IsAlive(SelectedEntity)) {
        State.Title = Editor.Translate("editor.details.nothing_selected");
        State.Note = Editor.Translate("editor.details.select_hint");
        State.Rows.clear();
        return;
    }
    State.Title = Editor.Selection.GetAll().size() > 1u
        ? Editor.Translate(
              "editor.details.several_selected",
              {{"name", EntityLabel(WorldRef, SelectedEntity)}, {"count", Editor.Selection.GetAll().size()}}
          )
        : EntityLabel(WorldRef, SelectedEntity);
    if (std::as_const(*Editor.RuntimePtr).GetSceneEdits().FindEntityEdits(WorldRef.GetUuid(SelectedEntity)) !=
        nullptr) {
        State.Title += UnsavedMark;
    }
    State.Note.clear();
    if (SelectedEntity == Editor.RuntimePtr->FindOpenPrefabRoot()) {
        State.Note = Editor.Translate("editor.details.prefab_root");
    }
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, SelectedEntity)) {
        State.CanOpenPrefab = true;
        State.Note = Editor.Translate(
            "editor.details.prefab_instances",
            {{"prefab", FileName(Instance->Prefab.GetPath())}, {"count", Instance->LiveInstanceCount}}
        );
    } else if (HasPrefabInstanceAbove(WorldRef, SelectedEntity)) {
        State.Note = Editor.Translate("editor.details.added_under_instance");
    }
    // The preview stage around an open prefab says so itself.
    if (WorldRef.IsSpawnedAtRuntime(SelectedEntity) && !Editor.RuntimePtr->IsPreviewStageShown()) {
        State.Note = Editor.Translate("editor.details.made_by_game");
    }
    for (const std::string& Note : ListEntityNotes(Editor, SelectedEntity)) {
        State.Note += (State.Note.empty() ? "" : "\n") + Note;
    }
    for (const world::IComponentPool* Pool : ListDetailsPools(WorldRef, SelectedEntity)) {
        const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
        if (!IsEditedByPeople(*Pool)) {
            continue;
        }
        const usize First = Shown.Items.size();
        Shown.AddSection(
            FieldSection{
                .Section = Component.Name,
                .Label = SpaceWords(Component.Name),
                .OwnerKind = FieldOwnerKind::Component,
                .Owner = Component.Name,
                .Entity = WorldRef.GetUuid(SelectedEntity),
                .Removable = Component.Name != world::NameComponent::DescribeType().Name,
                .Angles = &Angles,
            },
            Component,
            Pool->GetRaw(SelectedEntity),
            Sections
        );
        Shown.OfferReset(First, ReadStartValues(WorldRef, SelectedEntity, *Pool));
        ShowEntityLinks(Editor, Shown, First);
        MarkUnsavedFields(Editor, Shown, First);
    }
    AddMaterialRows(Shown);
    BoneRows.AddRows(Shown, Sections);
    ShowRows(std::move(Shown));
    if (Rows.Sources.empty() && !Search.empty()) {
        State.Note = Editor.Translate("editor.details.nothing_found", {{"search", Search}});
    }
    RevealAddedSection();
}

void DetailsPanel::ShowRows(FieldRows Shown) {
    Rows = std::move(Shown);
    Rows.KeepMatching(Search);
    Rows.WriteKeys();
    DrawValuePreviews("details", Rows, Editor.Shell);
    Editor.Shell.GetResource<EditorDetailsResource>().Rows = std::move(Rows.Items);
}

void DetailsPanel::RevealAddedSection() {
    if (AddedSection.empty()) {
        return;
    }
    const auto Added = std::ranges::find_if(Rows.Sources, [this](const FieldRowSource& Row) {
        return Row.Kind == FieldRowKind::Header && Row.Owner == AddedSection;
    });
    if (Added != Rows.Sources.end()) {
        const f32 Top = static_cast<f32>(Added - Rows.Sources.begin()) * FieldRowPixels;
        Editor.Shell.ScrollIntoView("inspector_rows", Top, Top + (4.0f * FieldRowPixels));
    }
    AddedSection.clear();
}

void DetailsPanel::SetSearch(const std::string& Text) {
    if (Text != Search) {
        Editor.Shell.ScrollToStart("inspector_rows");
        Editor.Shell.ScrollToStart("env_mixer_rows");
    }
    Search = Text;
    Editor.Shell.GetResource<EditorDetailsResource>().Search = Text;
    Sections.ShowAll = !Search.empty();
}

std::vector<DialogChoice> DetailsPanel::ListAddableComponents() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Entity = Editor.Selection.GetActive();
    if (!World.IsAlive(Entity)) {
        return {};
    }
    const std::vector<const world::IComponentPool*> Present = World.GetEntityComponentPools(Entity);
    std::vector<DialogChoice> Choices;
    for (const core::TypeDescriptor* const Component : World.GetRegisteredComponents()) {
        const world::IComponentPool* const Pool = World.FindPoolByName(Component->Name);
        if (Pool == nullptr || std::ranges::contains(Present, Pool) || !IsEditedByPeople(*Pool) ||
            Component->Name == world::NameComponent::DescribeType().Name) {
            continue;
        }
        const auto Conflict = std::ranges::find_if(Present, [Component](const world::IComponentPool* Held) {
            const core::TypeDescriptor& Type = Held->GetTypeDescriptor();
            return std::ranges::contains(Component->ConflictingComponents, Type.Name) ||
                std::ranges::contains(Type.ConflictingComponents, Component->Name);
        });
        Choices.push_back(
            DialogChoice{
                .Label = Component->Name,
                .Detail = Conflict != Present.end()
                    ? Editor.Translate("editor.details.conflicts", {{"name", (*Conflict)->GetTypeDescriptor().Name}})
                    : Component->Description,
                .Run = [this, Name = Component->Name] {
                    AddToEditedEntities(Name);
                },
            }
        );
    }
    std::ranges::sort(Choices, {}, &DialogChoice::Label);
    return Choices;
}

void DetailsPanel::AddToEditedEntities(const std::string& ComponentName) {
    core::Json Added;
    Editor.RunAsOneStep([&] {
        const world::World& World = Editor.RuntimePtr->GetWorld();
        for (const core::Uuid& Id : EditedEntities) {
            const core::Json Components = ListWithRequired(World, World.FindEntityByUuid(Id), ComponentName);
            if (!Components.IsEmpty() &&
                Editor.InvokeAsPerson("entity_patch", {{"Uuid", Id.ToString()}, {"Components", Components}})) {
                Added = Components;
            }
        }
    });
    if (Added.IsNull()) {
        return;
    }
    std::string Names = ComponentName;
    for (const std::string& Name : Added.Members() | std::views::keys) {
        if (Name != ComponentName) {
            Names += ", " + Name;
        }
    }
    Editor.ShowStatus(Editor.Translate("editor.status.added", {{"name", Names}}));
    SetSearch({});
    AddedSection = ComponentName;
}

std::vector<FieldRowSource> DetailsPanel::ListEditedRows(const FieldRowSource& Row) const {
    std::vector<FieldRowSource> Edited = {Row};
    if (Row.OwnerKind != FieldOwnerKind::Component || EditedEntities.empty() || Row.Entity != EditedEntities.front()) {
        return Edited;
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::IComponentPool* const Pool = World.FindPoolByName(Row.Owner);
    for (const core::Uuid& Id : EditedEntities | std::views::drop(1)) {
        const void* const Component = Pool != nullptr ? Pool->GetRaw(World.FindEntityByUuid(Id)) : nullptr;
        if (Component == nullptr) {
            continue;
        }
        FieldRowSource& Other = Edited.emplace_back(Row);
        Other.Entity = Id;
        if (Row.Field != nullptr) {
            Other.ReadField(*Row.Field, Component);
            Angles.Show(Other);
        }
    }
    return Edited;
}

void DetailsPanel::AddMaterialRows(FieldRows& Shown) {
    asset::AssetManager& Assets = Editor.RuntimePtr->GetAssetManager();
    const std::vector<std::string> SelectedMaterials =
        ListEntityMaterials(Assets, Editor.RuntimePtr->GetWorld(), Editor.Selection.GetActive());
    constexpr std::string_view Header = "Materials";
    if (SelectedMaterials.empty() ||
        !Shown.AddHeader(
            Header,
            Editor.Translate("editor.details.materials", {{"count", SelectedMaterials.size()}}),
            Sections
        )) {
        return;
    }
    const std::shared_ptr<const render::MaterialOverrideMap> Overrides = Editor.RuntimePtr->GetMaterialOverrides();
    const core::Json Unsaved = runtime::CaptureUnsavedMaterials(*Editor.RuntimePtr);
    for (const std::string& Path : SelectedMaterials) {
        const asset::MaterialLease Lease = Assets.LoadMaterialAsync(Path);
        const asset::MaterialAssetPtr Material = Lease.HoldsSlot() ? Assets.TryGetMaterial(Lease.Get()) : nullptr;
        const bool Failed = Material == nullptr &&
            (!Lease.HoldsSlot() || Assets.GetState(Lease.Get()) == asset::AssetLoadState::Failed);
        if (Material == nullptr && !Failed) {
            continue;
        }
        const asset::MaterialBinaryDescription* Live = nullptr;
        if (Overrides) {
            const auto Found = Overrides->find(Path);
            Live = Found != Overrides->end() ? &Found->second : nullptr;
        }
        const std::string_view Name =
            Failed || Material->SourceName.empty() ? FileName(Path) : std::string_view(Material->SourceName);
        const std::string Label = Failed ? Editor.Translate("editor.details.material_failed", {{"name", Name}})
            : !agent::CheckMaterialCanBeSaved(*Editor.RuntimePtr, Path, Material->SourceName)
            ? Editor.Translate("editor.details.material_unsavable", {{"name", Name}})
            : Unsaved.Contains(Path) ? Editor.Translate("editor.details.material_changed", {{"name", Name}})
                                     : std::string(Name);
        if (!Shown.AddGroup(std::format("{}/{}", Header, Path), Label, Sections) || Failed) {
            continue;
        }
        const asset::MaterialLook Look = asset::ReadMaterialLook(Live != nullptr ? *Live : Material->Description);
        Shown.AddFields(
            FieldSection{.Section = std::string(Header), .OwnerKind = FieldOwnerKind::Material, .Owner = Path},
            asset::MaterialLook::DescribeType(),
            &Look
        );
        if (Unsaved.Contains(Path)) {
            Shown.AddButton(
                FieldOwnerKind::Material,
                Path,
                FieldButton::Save,
                Editor.Translate("editor.details.save_material")
            );
            Shown.AddButton(
                FieldOwnerKind::Material,
                Path,
                FieldButton::Reset,
                Editor.Translate("editor.details.reset_material")
            );
        }
    }
}

}  // namespace plana::editor
