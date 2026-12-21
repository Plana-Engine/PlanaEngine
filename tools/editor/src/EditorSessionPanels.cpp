#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/TuningFile.h"

namespace plana::editor {

namespace {

// Adds the material paths Mesh draws with: a cooked mesh's slots, or every mesh's slots of a cooked model. False while
// a mesh is still loading.
bool AddMeshMaterials(asset::AssetManager& Assets, std::string_view Mesh, std::vector<std::string>& Out) {
    if (const asset::CookedModelEntry* Model = Assets.FindModelPrefab(Mesh); Model != nullptr) {
        bool Loaded = true;
        for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
            if (!Node.MeshLogicalPath.empty()) {
                Loaded = AddMeshMaterials(Assets, Node.MeshLogicalPath, Out) && Loaded;
            }
        }
        return Loaded;
    }
    const asset::MeshLease Lease = Assets.LoadMeshAsync(Mesh);
    if (!Lease.IsValid()) {
        return true;
    }
    const asset::AssetLoadState State = Assets.GetMeshState(Lease.Get());
    if (State != asset::AssetLoadState::Ready) {
        return State == asset::AssetLoadState::Failed;
    }
    if (const asset::MeshAssetPtr Data = Assets.GetMesh(Lease.Get()); Data != nullptr) {
        for (const std::string& Path : Data->MaterialSlotPaths) {
            if (!Path.empty() && !std::ranges::contains(Out, Path)) {
                Out.push_back(Path);
            }
        }
    }
    return true;
}

// Whether Entity is Ancestor or under it.
bool IsUnder(const world::World& WorldRef, world::EntityId Entity, world::EntityId Ancestor) {
    for (u32 Depth = 0; Depth <= world::World::MaxTransformParentDepth && WorldRef.IsAlive(Entity); ++Depth) {
        if (Entity == Ancestor) {
            return true;
        }
        const auto* ChildOf = WorldRef.TryGet<world::ChildOfComponent>(Entity);
        if (ChildOf == nullptr) {
            return false;
        }
        Entity = WorldRef.Resolve(ChildOf->Parent);
    }
    return false;
}

// The cooked materials the entity and the entities under it draw with, in the order found. False while a mesh is still
// loading, so the list is asked again.
bool ListEntityMaterials(
    runtime::Runtime& Engine,
    const world::World& WorldRef,
    world::EntityId Selected,
    std::vector<std::string>& Out
) {
    Out.clear();
    if (!WorldRef.IsAlive(Selected)) {
        return true;
    }
    asset::AssetManager& Assets = Engine.GetAssetManager();
    bool Loaded = true;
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
            Loaded = AddMeshMaterials(Assets, Mesh.MeshAssetPath.GetPath(), Out) && Loaded;
        }
    });
    return Loaded;
}

// The light the scene's sun comes from: the first enabled DirectionalLight, or the first one while all are off.
world::EntityId FindSun(const world::World& WorldRef) {
    world::EntityId First{};
    world::EntityId Enabled{};
    WorldRef.Each<world::DirectionalLightComponent>([&](world::EntityId Entity,
                                                        const world::DirectionalLightComponent& Light) {
        if (!First.IsValid()) {
            First = Entity;
        }
        if (Light.Enabled && !Enabled.IsValid()) {
            Enabled = Entity;
        }
    });
    return Enabled.IsValid() ? Enabled : First;
}

}  // namespace

void EditorSession::ImplState::EditComponent(
    const core::Uuid& Entity,
    const std::string& ComponentName,
    core::Json Changed
) {
    core::Json Params{{"uuid", Entity.ToString()}};
    if (ComponentName == world::NameComponent::DescribeType().Name) {
        Params["set_name"] = std::move(Changed["name"]);
    } else {
        Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
    }
    (void)InvokeAsPerson("entity_patch", Params);
}

void EditorSession::ImplState::UpdateHierarchyRows() {
    world::World& WorldRef = RuntimePtr->GetWorld();
    const auto Entities = WorldRef.GetAliveEntitiesSorted();
    if (!InitialSelectionDone && !WorldRef.IsAlive(SelectedEntity) && !Entities.empty()) {
        SelectedEntity = Entities.front();
        InitialSelectionDone = true;
    }
    EditorShellResource& State = Shell.GetResource();
    auto& Rows = State.Entities;
    usize Shown = 0;
    for (const world::EntityId Entity : Entities) {
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Entity);
        const std::string_view Name = EntityName != nullptr ? std::string_view(EntityName->Name) : std::string_view{};
        // The search matches the name or the index as listed ("#12" or "12").
        if (!OutlinerSearch.empty() && !MatchesSearch(Name, OutlinerSearch) &&
            !MatchesSearch(std::format("#{}", Entity.Index), OutlinerSearch)) {
            continue;
        }
        if (Shown == Rows.size()) {
            Rows.emplace_back();
        }
        EditorEntityItem& Row = Rows[Shown++];
        if (Row.Target.Entity != Entity || Row.Name != Name) {
            Row.Target = WorldRef.MakeRef(Entity);
            Row.Name = Name;
            Row.Text =
                Name.empty() ? std::format("Entity #{}", Entity.Index) : std::format("{} [{}]", Name, Entity.Index);
        }
        Row.Style = Entity == SelectedEntity ? "editor_selected" : "row";
        const auto* Visibility = WorldRef.TryGet<world::VisibilityComponent>(Entity);
        const bool Hidden = Visibility != nullptr && Visibility->Value == world::Visibility::Hidden;
        Row.VisibilityIcon = Hidden ? "editor.icon.eye_off" : "editor.icon.eye";
    }
    Rows.resize(Shown);
    const std::string& ScenePath = RuntimePtr->GetLoadedScenePath();
    const std::string_view Scene = ScenePath.empty()
        ? std::string_view("No scene")
        : std::string_view(ScenePath).substr(ScenePath.find_last_of('/') + 1u);
    State.OutlinerCount = OutlinerSearch.empty()
        ? std::format("{}  ·  {} entities", Scene, Entities.size())
        : std::format("{}  ·  {} of {} entities", Scene, Shown, Entities.size());
}

void EditorSession::ImplState::UpdateInspectorRows() {
    EditorShellResource& State = Shell.GetResource();
    InspectorRows = FieldRows{};
    world::World& WorldRef = RuntimePtr->GetWorld();
    if (!WorldRef.IsAlive(SelectedEntity)) {
        State.InspectorTitle = "Nothing selected";
        State.InspectorNote = "Select an entity in the Outliner or the viewport to see its components.";
        State.InspectorRows.clear();
        return;
    }
    State.InspectorTitle = std::format(
        "Entity #{} (gen {})  {}",
        SelectedEntity.Index,
        SelectedEntity.Generation,
        WorldRef.GetUuid(SelectedEntity).ToString()
    );
    State.InspectorNote.clear();
    if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, SelectedEntity, Instance)) {
        State.InspectorNote = std::format(
            "Prefab instance of '{}'. Save writes edits made here into the prefab, so all {} live instance{} take "
            "them (the root's placement and name stay in the scene).",
            Instance.Prefab.GetPath(),
            Instance.LiveInstanceCount,
            Instance.LiveInstanceCount == 1u ? "" : "s"
        );
    }
    for (const world::IComponentPool* Pool : WorldRef.GetEntityComponentPools(SelectedEntity)) {
        const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
        // A component another module writes shows its values but takes no edits.
        (void)InspectorRows.AddSection(
            FieldSection{
                .Section = Component.Name,
                .Label = Component.Name,
                .OwnerKind = FieldOwnerKind::Component,
                .Owner = Component.Name,
                .Entity = WorldRef.GetUuid(SelectedEntity),
            },
            Component,
            Pool->GetRaw(SelectedEntity),
            !Pool->HasWriteOwner(),
            Sections
        );
    }
    if (WorldRef.Has<anim::SkinnedMeshComponent>(SelectedEntity)) {
        AddMotionMatchingRows(WorldRef);
    }
    AddMaterialRows();
    InspectorRows.KeepMatching(DetailsSearch);
    State.InspectorRows = std::move(InspectorRows.Items);
}

void EditorSession::ImplState::AddMotionMatchingRows(const world::World& WorldRef) {
    const core::Json Inspect = RuntimePtr->GetAnimationEngine().InspectEntity(WorldRef, SelectedEntity);
    const core::Json& Motion = Inspect["motion_matching"];
    if (!Motion["active"].AsBool().value_or(false) || !Motion.Contains("last_search")) {
        return;
    }
    constexpr std::string_view Section = "Motion matching search";
    if (!InspectorRows.AddHeader(Section, Section, Sections)) {
        return;
    }
    InspectorRows.AddNote(
        "Jumps, database frames",
        std::format("{}, {}", Motion["jump_count"].AsU32().value_or(0u), Motion["database_frames"].AsU32().value_or(0u))
    );
    const core::Json& Search = Motion["last_search"];
    constexpr std::array<std::pair<const char*, const char*>, 8> Parts{{
        {"foot_position", "Foot position"},
        {"foot_velocity", "Foot velocity"},
        {"hips_velocity", "Hips velocity"},
        {"trajectory_position", "Trajectory position"},
        {"trajectory_direction", "Trajectory direction"},
        {"past_trajectory_position", "Past trajectory position"},
        {"past_trajectory_direction", "Past trajectory direction"},
        {"gait_mismatch", "Gait mismatch"},
    }};
    for (const auto& [Which, Label] : std::array<std::pair<const char*, const char*>, 2>{
             {{"current", "Playing clip"}, {"best", "Best other frame"}}
         }) {
        if (!Search.Contains(Which) || !Search[Which].IsObject()) {
            InspectorRows.AddNote(Label, "none");
            continue;
        }
        const core::Json& Costs = Search[Which];
        InspectorRows.AddNote(Label, std::format("{:.3f}", Costs["total"].AsF32().value_or(0.0f)));
        for (const auto& [Key, PartLabel] : Parts) {
            InspectorRows.AddNote(
                std::format("  {}", PartLabel),
                std::format("{:.3f}", Costs[Key].AsF32().value_or(0.0f))
            );
        }
    }
}

void EditorSession::ImplState::UpdateWorldSettingsRows() {
    UpdateTuningRows();
    if (Shell.GetSelectedTab("details") != "world_settings"_id) {
        return;
    }
    WorldSettingsRows = FieldRows{};
    AddSceneLookRows();
    WorldSettingsRows.KeepMatching(DetailsSearch);
    WorldSettingsRows.Append(TuningRows);
    Shell.GetResource().WorldSettingsRows = std::move(WorldSettingsRows.Items);
}

void EditorSession::ImplState::AddSceneLookRows() {
    const world::World& WorldRef = RuntimePtr->GetWorld();
    // The entities the renderer takes the scene's look from, each with the look components it can have.
    const std::array<std::pair<world::EntityId, std::vector<std::string_view>>, 3> Looks{{
        {WorldRef.Find<world::EnvironmentComponent>(),
         {world::EnvironmentComponent::DescribeType().Name,
          render_extract::FogComponent::DescribeType().Name,
          render_extract::ToonComponent::DescribeType().Name}},
        {FindSun(WorldRef), {world::DirectionalLightComponent::DescribeType().Name}},
        {world::ActiveCameraOf(WorldRef),
         {world::ExposureComponent::DescribeType().Name,
          render_extract::PostProcessComponent::DescribeType().Name,
          world::DepthOfFieldComponent::DescribeType().Name}},
    }};
    for (const auto& [Entity, Components] : Looks) {
        if (!WorldRef.IsAlive(Entity)) {
            continue;
        }
        const auto* Name = WorldRef.TryGet<world::NameComponent>(Entity);
        for (const world::IComponentPool* Pool : WorldRef.GetEntityComponentPools(Entity)) {
            const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
            if (!std::ranges::contains(Components, Component.Name)) {
                continue;
            }
            (void)WorldSettingsRows.AddSection(
                FieldSection{
                    .Section = std::format("Scene Look/{}", Component.Name),
                    .Label = std::format(
                        "Scene Look: {} ({})",
                        Component.Name,
                        Name != nullptr ? Name->Name : std::format("Entity #{}", Entity.Index)
                    ),
                    .OwnerKind = FieldOwnerKind::Component,
                    .Owner = Component.Name,
                    .Entity = WorldRef.GetUuid(Entity),
                },
                Component,
                Pool->GetRaw(Entity),
                !Pool->HasWriteOwner(),
                Sections
            );
        }
    }
}

void EditorSession::ImplState::UpdateTuningRows() {
    const world::World& World = RuntimePtr->GetWorld();
    const auto Slots = World.GetTunings();
    const auto Revisions = Slots | std::views::transform([this](const world::TuningSlot& Slot) -> std::optional<u64> {
                               return Sections.IsSectionOpen(Slot.Name) ? std::optional{Slot.Revision} : std::nullopt;
                           });
    if (std::ranges::equal(ShownTuningRevisions, Revisions)) {
        return;
    }
    ShownTuningRevisions.assign(Revisions.begin(), Revisions.end());
    TuningRows = FieldRows{};
    for (const world::TuningSlot& Slot : Slots) {
        const std::string Name(Slot.Name);
        const FieldSection Section{.Section = Name, .Label = Name, .Owner = Name};
        if (TuningRows.AddSection(Section, *Slot.Descriptor, Slot.Find(World), true, Sections)) {
            TuningRows.AddButton(
                FieldOwnerKind::Tuning,
                Slot.Name,
                FieldButton::Save,
                std::format("Save {}", world::TuningConfigPath(Slot))
            );
        }
    }
    TuningRows.KeepMatching(DetailsSearch);
}

void EditorSession::ImplState::SaveTuning(std::string_view Name) {
    if (const core::Result<core::Json> Saved = InvokeAsPerson("tuning_save", {{"domain", std::string(Name)}})) {
        DirtyTuningDomains.erase(std::string(Name));
        StatusBanner = std::format("Saved {}", Saved->StringOr("path"));
    }
}

void EditorSession::ImplState::RunFieldRowAction(const ui::UiRequestedAction& Action) {
    const bool InWorldSettings = Action.List == "world_settings_rows"_id;
    if (!InWorldSettings && Action.List != "inspector_rows"_id) {
        return;
    }
    const FieldRowSource* Row = (InWorldSettings ? WorldSettingsRows : InspectorRows).Find(Action);
    if (Row == nullptr) {
        return;
    }
    if (Row->Kind == FieldRowKind::Header || Row->Kind == FieldRowKind::Group) {
        // A search shows every section open, so there is nothing to close until it is cleared.
        if (!Sections.ShowAll) {
            Sections.Flip(Row->Owner);
            ShownTuningRevisions.clear();
        }
        return;
    }
    if (Row->Kind == FieldRowKind::Button) {
        RunFieldButton(*Row);
        return;
    }
    std::optional<core::Json> Value = ReadFieldEdit(*Row, Action);
    if (!Value.has_value() || *Value == Row->Current) {
        return;
    }
    if (Action.Action == "editor.field_slider"_id) {
        BeginSliderDrag(Row->Entity);
    }
    core::Json Changed = core::Json::MakeObject();
    Changed[Row->Field->JsonKey] = std::move(*Value);
    switch (Row->OwnerKind) {
        case FieldOwnerKind::Component:
            if (Row->Entity.has_value()) {
                EditComponent(*Row->Entity, Row->Owner, std::move(Changed));
            }
            return;
        case FieldOwnerKind::Tuning:
            if (InvokeAsPerson("tuning_patch", {{"domain", Row->Owner}, {"patch", std::move(Changed)}})) {
                DirtyTuningDomains.insert(Row->Owner);
            }
            return;
        case FieldOwnerKind::Material:
            (void)InvokeAsPerson("material_patch", {{"path", Row->Owner}, {"fields", std::move(Changed)}});
            return;
    }
}

void EditorSession::ImplState::RunFieldButton(const FieldRowSource& Row) {
    switch (Row.OwnerKind) {
        case FieldOwnerKind::Tuning:
            SaveTuning(Row.Owner);
            return;
        case FieldOwnerKind::Material:
            if (Row.Button == FieldButton::Reset) {
                (void)InvokeAsPerson("material_reset", {{"path", Row.Owner}});
            } else if (const core::Result<core::Json> Saved = InvokeAsPerson("material_save", {{"path", Row.Owner}})) {
                StatusBanner = std::format("Saved {} (cooked on the next build)", Saved->StringOr("file"));
            }
            return;
        case FieldOwnerKind::Component:
            return;
    }
}

void EditorSession::ImplState::AddMaterialRows() {
    if (MaterialsShownFor != SelectedEntity || MaterialsPending) {
        MaterialsShownFor = SelectedEntity;
        MaterialsPending = !ListEntityMaterials(*RuntimePtr, RuntimePtr->GetWorld(), SelectedEntity, SelectedMaterials);
    }
    constexpr std::string_view Header = "Materials";
    if (SelectedMaterials.empty() ||
        !InspectorRows.AddHeader(Header, std::format("Materials ({})", SelectedMaterials.size()), Sections)) {
        return;
    }
    asset::AssetManager& Assets = RuntimePtr->GetAssetManager();
    const std::shared_ptr<const render::MaterialOverrideMap> Overrides = RuntimePtr->GetMaterialOverrides();
    for (const std::string& Path : SelectedMaterials) {
        const asset::MaterialLease Lease = Assets.LoadMaterialAsync(Path);
        const asset::MaterialAssetPtr Material = Lease.IsValid() ? Assets.GetMaterial(Lease.Get()) : nullptr;
        if (Material == nullptr) {
            continue;
        }
        const asset::MaterialBinaryDescription* Live = nullptr;
        if (Overrides) {
            const auto Found = Overrides->find(Path);
            Live = Found != Overrides->end() ? &Found->second : nullptr;
        }
        const std::string_view Slot = std::string_view(Path).substr(Path.find_last_of('/') + 1u);
        const std::string_view Name = Material->SourceName.empty() ? Slot : std::string_view(Material->SourceName);
        const std::string Label = std::format("{} ({}){}", Name, Slot, Live != nullptr ? "  · changed" : "");
        if (!InspectorRows.AddGroup(std::format("{}/{}", Header, Path), Label, Sections)) {
            continue;
        }
        const asset::MaterialLook Look = asset::ReadMaterialLook(Live != nullptr ? *Live : Material->Description);
        InspectorRows.AddFields(
            FieldSection{.Section = std::string(Header), .OwnerKind = FieldOwnerKind::Material, .Owner = Path},
            asset::MaterialLook::DescribeType(),
            &Look,
            true
        );
        if (Live != nullptr) {
            InspectorRows.AddButton(FieldOwnerKind::Material, Path, FieldButton::Save, "Save to the cook file");
            InspectorRows.AddButton(FieldOwnerKind::Material, Path, FieldButton::Reset, "Reset to cooked");
        }
    }
}

void EditorSession::ImplState::BeginSliderDrag(const std::optional<core::Uuid>& Entity) {
    if (DraggingSlider) {
        return;
    }
    DraggingSlider = true;
    Commands->GetUndoStack().BeginGroup(agent::EditSource::Human(), Entity);
}

void EditorSession::ImplState::EndSliderDrag() {
    if (DraggingSlider) {
        DraggingSlider = false;
        Commands->GetUndoStack().EndGroup(agent::EditSource::Human());
    }
}

void EditorSession::ImplState::UpdateDiagnosticsRows() {
    std::vector<EditorReportItem>& Rows = Shell.GetResource().DiagnosticsRows;
    Rows.clear();
    const auto Line = [&Rows](std::string Text) {
        Rows.push_back(EditorReportItem{.Label = std::move(Text)});
    };
    Line(std::format("Hot-Reloads: {}", RuntimePtr->GetStats().HotReloadEventsApplied));
    const render::Renderer& TargetRenderer = *RuntimePtr->TryGetRenderer();
    const render::RenderFrameStats& FStats = TargetRenderer.GetLastFrameStats();
    const rhi::Device& Device = TargetRenderer.GetDevice();
    Line(
        std::format(
            "Draws: {} | Instances: {} | Triangles: {} | CSM Cascades: {}",
            FStats.DrawCalls,
            FStats.InstancesSubmitted,
            FStats.TrianglesSubmitted,
            FStats.ShadowCascadesRendered
        )
    );
    Line(
        std::format(
            "RHI Pending Deletions: {} | Free Bindless Texture Slots: {} | Async Jobs: {}",
            Device.GetPendingDeletionCount(),
            Device.GetFreeBindlessTextureSlotCount(),
            RuntimePtr->GetAssetManager().GetPendingAsyncCount()
        )
    );
    const physics::PhysicsWorld& PhysicsRef = RuntimePtr->GetPhysicsWorld();
    Line(
        std::format(
            "Input Context: {} | Jolt Bodies: {} active / {} total | Contacts: {}",
            RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>().ActiveContext.GetText(),
            PhysicsRef.GetActiveBodyCount(),
            PhysicsRef.GetTotalBodyCount(),
            PhysicsRef.GetLastStepContactCount()
        )
    );
    std::as_const(RuntimePtr->GetWorld())
        .Each<physics::CharacterControllerRuntimeComponent>(
            [&](world::EntityId CharacterEntity, const physics::CharacterControllerRuntimeComponent& Character) {
                Line(
                    std::format(
                        "Character #{} : State={} | HorizontalSpeed={:.2f} m/s | Grounded={}",
                        CharacterEntity.Index,
                        core::EnumName(Character.State),
                        Character.HorizontalSpeedMps,
                        Character.IsGrounded ? "Yes" : "No"
                    )
                );
            }
        );
}

void EditorSession::ImplState::UpdateOutputLogRows() {
    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    const u64 Last = History.GetLastSequence();
    if (OutputLogShownSequence == Last) {
        return;
    }
    OutputLogShownSequence = Last;
    constexpr usize ShownLines = 500;
    const core::LogHistoryReadResult Read = History.Read(OutputLogClearedAfter, core::LogLevel::Info, ShownLines);
    EditorShellResource& State = Shell.GetResource();
    State.OutputLogRows.clear();
    State.OutputLogRows.reserve(Read.Entries.size());
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        std::string Line = std::format("[{}] {}", core::Logger::CategoryToString(Entry.Category), Entry.Message);
        std::ranges::replace(Line, '\n', ' ');
        const char* Style = Entry.Level >= core::LogLevel::Error ? "editor_error"
            : Entry.Level == core::LogLevel::Warn                ? "editor_question"
                                                                 : "editor_body";
        State.OutputLogRows.push_back(EditorReportItem{.Label = std::move(Line), .Style = Style});
    }
    const u64 Older = Read.OmittedCount + Read.DroppedCount;
    State.OutputLogNote = Older > 0u ? std::format("Newest {} lines (info and above)", State.OutputLogRows.size())
                                     : std::string("Info and above");
}

void EditorSession::ImplState::ToggleVisibility(const ui::UiRequestedAction& Action) {
    const std::vector<EditorEntityItem>& Rows = Shell.GetResource().Entities;
    if (!Action.Item.has_value() || *Action.Item >= Rows.size()) {
        return;
    }
    world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Rows[*Action.Item].Target);
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    const auto* Visibility = WorldRef.TryGet<world::VisibilityComponent>(Entity);
    const bool Hidden = Visibility != nullptr && Visibility->Value == world::Visibility::Hidden;
    // Through entity_patch, the edit command agents use (AGENTS.md rule `shared-editor-commands`).
    const core::Json Params{
        {"uuid", WorldRef.GetUuid(Entity).ToString()},
        {"components",
         core::Json{
             {world::VisibilityComponent::DescribeType().Name, core::Json{{"value", Hidden ? "Inherited" : "Hidden"}}}
         }},
    };
    if (core::Result<core::Json> Patched = Commands->Invoke("entity_patch", Params, agent::EditSource::Human());
        !Patched) {
        StatusBanner = std::format("Visibility: {}", Patched.error().Message);
    }
}

bool EditorSession::ImplState::RunPanelAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.outliner_search"_id) {
        OutlinerSearch = Action.Text;
    } else if (Action.Action == "editor.details_search"_id) {
        DetailsSearch = Action.Text;
        Sections.ShowAll = !DetailsSearch.empty();
        // The tunings' rows are kept until a tuning changes; the new search rebuilds them.
        ShownTuningRevisions.clear();
    } else if (Action.Action == "editor.toggle_visibility"_id) {
        ToggleVisibility(Action);
    } else if (Activity.RunAction(Action, *Commands, StatusBanner)) {
        return true;
    } else if (const std::optional<TimelineRequest> Request = Timeline.RunAction(Action)) {
        RunTimelineRequest(*Request);
    } else if (Action.Action == "editor.output_log_clear"_id) {
        OutputLogClearedAfter = RuntimePtr->GetLogHistory().GetLastSequence();
        OutputLogShownSequence.reset();
    } else {
        return false;
    }
    return true;
}

}  // namespace plana::editor
