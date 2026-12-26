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
#include "EntityRows.h"
#include "ValueEditor.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/render/RenderScene.h"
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
    const asset::MeshLease Lease = Assets.LoadMeshAsync(Mesh);
    if (!Lease.HoldsSlot() || Assets.GetState(Lease.Get()) != asset::AssetLoadState::Ready) {
        return;
    }
    if (const asset::MeshAssetPtr Data = Assets.GetMesh(Lease.Get()); Data != nullptr) {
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
            if (!std::ranges::contains(Out, Path)) {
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

}  // namespace

ShellPanel DetailsPanel::DescribePanel() {
    static constexpr std::array Actions = {"editor.add_component"_id, "editor.open_prefab"_id};
    return {
        .Screen = "engine://editor/ui/panels/details.ui.json",
        .Parent = "details",
        .RegisterResource = &RegisterPanelResource<EditorDetailsResource>,
        .Actions = Actions,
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
        const std::string_view Prefab = FileName(Instance->Prefab.GetPath());
        State.Note = Instance->LiveInstanceCount > 1u ? Editor.Translate(
                                                            "editor.details.prefab_instances",
                                                            {{"prefab", Prefab}, {"count", Instance->LiveInstanceCount}}
                                                        )
                                                      : std::string(Prefab);
    }
    // The preview stage around an open prefab says so itself.
    if (WorldRef.IsSpawnedAtRuntime(SelectedEntity) && !Editor.RuntimePtr->IsPreviewStageShown()) {
        State.Note = Editor.Translate("editor.details.made_by_game");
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
                .Removable = true,
            },
            Component,
            Pool->GetRaw(SelectedEntity),
            Sections
        );
        ShowEntityLinks(Editor, Shown, First);
        MarkUnsavedFields(Editor, Shown, First);
    }
    AddMaterialRows(Shown);
    BoneRows.AddRows(Shown, Sections);
    ShowRows(std::move(Shown));
}

void DetailsPanel::ShowRows(FieldRows Shown) {
    Rows = std::move(Shown);
    Rows.KeepMatching(Search);
    Rows.WriteKeys();
    DrawValuePreviews("details", Rows, Editor.Shell);
    Editor.Shell.GetResource<EditorDetailsResource>().Rows = std::move(Rows.Items);
}

void DetailsPanel::SetSearch(const std::string& Text) {
    Search = Text;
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
        if (Pool == nullptr || std::ranges::contains(Present, Pool) || !IsEditedByPeople(*Pool)) {
            continue;
        }
        Choices.push_back(
            DialogChoice{
                .Label = Component->Name,
                .Detail = Component->Description,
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
    Editor.RunAsOneStep([&] {
        const world::World& World = Editor.RuntimePtr->GetWorld();
        for (const core::Uuid& Id : EditedEntities) {
            const world::IComponentPool* const Pool = World.FindPoolByName(ComponentName);
            if (Pool != nullptr && Pool->GetRaw(World.FindEntityByUuid(Id)) == nullptr) {
                Editor.EditComponent(Id, ComponentName, core::Json::MakeObject());
            }
        }
    });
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
    for (const std::string& Path : SelectedMaterials) {
        const asset::MaterialLease Lease = Assets.LoadMaterialAsync(Path);
        const asset::MaterialAssetPtr Material = Lease.HoldsSlot() ? Assets.GetMaterial(Lease.Get()) : nullptr;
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
            : Live != nullptr            ? Editor.Translate("editor.details.material_changed", {{"name", Name}})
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
        if (Live != nullptr) {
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
