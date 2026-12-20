#include <algorithm>
#include <array>
#include <format>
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
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/TuningFile.h"

namespace plana::editor {

void EditorSession::ImplState::EditSelectedComponent(const std::string& ComponentName, core::Json Changed) {
    core::Json Params{{"uuid", RuntimePtr->GetWorld().GetUuid(SelectedEntity).ToString()}};
    if (ComponentName == world::NameComponent::DescribeType().Name) {
        Params["set_name"] = std::move(Changed["name"]);
    } else {
        Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
    }
    if (core::Result<core::Json> Patched = Commands->Invoke("entity_patch", Params, agent::EditSource::Human());
        !Patched) {
        StatusBanner = std::format("{}: {}", ComponentName, Patched.error().Message);
    }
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
        const bool Open = !ClosedSections.contains(Component.Name);
        InspectorRows.AddHeader(Component.Name, Open);
        if (Open) {
            // A component another module writes shows its values but takes no edits.
            InspectorRows.AddFields(Component.Name, Component, Pool->GetRaw(SelectedEntity), !Pool->HasWriteOwner());
        }
    }
    if (WorldRef.Has<anim::SkinnedMeshComponent>(SelectedEntity)) {
        AddMotionMatchingRows(WorldRef);
    }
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
    const bool Open = !ClosedSections.contains(Section);
    InspectorRows.AddHeader(Section, Open);
    if (!Open) {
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

void EditorSession::ImplState::UpdateTuningRows() {
    const world::World& World = RuntimePtr->GetWorld();
    const auto Slots = World.GetTunings();
    const auto Revisions = Slots | std::views::transform([this](const world::TuningSlot& Slot) -> std::optional<u64> {
                               return ClosedSections.contains(Slot.Name) ? std::nullopt : std::optional{Slot.Revision};
                           });
    if (std::ranges::equal(ShownTuningRevisions, Revisions)) {
        return;
    }
    ShownTuningRevisions.assign(Revisions.begin(), Revisions.end());
    TuningRows = FieldRows{};
    for (usize Index = 0; Index < Slots.size(); ++Index) {
        const world::TuningSlot& Slot = Slots[Index];
        const bool Open = ShownTuningRevisions[Index].has_value();
        TuningRows.AddHeader(Slot.Name, Open);
        if (Open) {
            TuningRows.AddFields(Slot.Name, *Slot.Descriptor, Slot.Find(World), true);
            TuningRows.AddButton(Slot.Name, std::format("Save {}", world::TuningConfigPath(Slot)));
        }
    }
    TuningRows.KeepMatching(DetailsSearch);
    Shell.GetResource().TuningRows = std::move(TuningRows.Items);
}

void EditorSession::ImplState::SaveTuning(std::string_view Name) {
    const world::TuningSlot* Slot = RuntimePtr->GetWorld().FindTuning(Name);
    if (Slot == nullptr) {
        return;
    }
    const std::string ConfigPath = world::TuningConfigPath(*Slot);
    if (const core::Result<void> Saved =
            world::SaveTuningFile(RuntimePtr->GetWorld(), Slot->Name, RuntimePtr->GetVfs(), ConfigPath)) {
        DirtyTuningDomains.erase(std::string(Name));
        StatusBanner = std::format("Saved {}", ConfigPath);
    } else {
        StatusBanner = std::format("Save {} failed: {}", ConfigPath, Saved.error().Message);
    }
}

void EditorSession::ImplState::RunFieldRowAction(const ui::UiRequestedAction& Action) {
    const bool OnTuning = Action.List == "tuning_rows"_id;
    if (!OnTuning && Action.List != "inspector_rows"_id) {
        return;
    }
    const FieldRowSource* Row = (OnTuning ? TuningRows : InspectorRows).Find(Action);
    if (Row == nullptr) {
        return;
    }
    if (Row->Kind == FieldRowKind::Header) {
        if (ClosedSections.erase(Row->Owner) == 0u) {
            ClosedSections.insert(Row->Owner);
        }
        return;
    }
    if (Row->Kind == FieldRowKind::Button) {
        SaveTuning(Row->Owner);
        return;
    }
    std::optional<core::Json> Value = ReadFieldEdit(*Row, Action);
    if (!Value.has_value() || *Value == Row->Current) {
        return;
    }
    if (Action.Action == "editor.field_slider"_id) {
        BeginSliderDrag(OnTuning);
    }
    core::Json Changed = core::Json::MakeObject();
    Changed[Row->Field->JsonKey] = std::move(*Value);
    if (!OnTuning) {
        EditSelectedComponent(Row->Owner, std::move(Changed));
    } else if (
        const core::Result<core::Json> Patched = Commands->Invoke(
            "tuning_patch",
            {{"domain", Row->Owner}, {"patch", std::move(Changed)}},
            agent::EditSource::Human()
        )
    ) {
        DirtyTuningDomains.insert(Row->Owner);
    } else {
        StatusBanner = std::format("{}: {}", Row->Owner, Patched.error().Message);
    }
}

void EditorSession::ImplState::BeginSliderDrag(bool OnTuning) {
    if (DraggingSlider) {
        return;
    }
    DraggingSlider = true;
    const std::optional<core::Uuid> Held =
        OnTuning ? std::nullopt : std::optional(RuntimePtr->GetWorld().GetUuid(SelectedEntity));
    Commands->GetUndoStack().BeginGroup(agent::EditSource::Human(), Held);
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
        // World Settings rows are kept until a tuning changes; the new search rebuilds them.
        ShownTuningRevisions.clear();
    } else if (Action.Action == "editor.toggle_visibility"_id) {
        ToggleVisibility(Action);
    } else if (Action.Action == "editor.output_log_clear"_id) {
        OutputLogClearedAfter = RuntimePtr->GetLogHistory().GetLastSequence();
        OutputLogShownSequence.reset();
    } else {
        return false;
    }
    return true;
}

}  // namespace plana::editor
