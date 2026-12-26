#include "ChangesPanel.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <utility>

#include "EditorContext.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/agent/UnsavedWork.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::editor {

const core::TypeDescriptor& EditorChangesResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorChangesResource>("What the Changes page shows")
            .Field("Tab", &EditorChangesResource::Tab)
            .Field("Rows", &EditorChangesResource::Rows)
            .Field("Note", &EditorChangesResource::Note)
            .Field("None", &EditorChangesResource::None)
            .Build();
    return Descriptor;
}

ShellPanel ChangesPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/changes.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorChangesResource>,
    };
}

namespace {

[[nodiscard]] std::string JoinChanges(const core::Json& Changes) {
    std::string Text;
    for (const core::Json& Change : Changes.Elements()) {
        Text += Text.empty() ? "" : ", ";
        Text += Change.StringOr("what");
        if (Change.Contains("now")) {
            Text += std::format(" {} \u2192 {}", Change.StringOr("in_file"), Change.StringOr("now"));
        }
    }
    return Text;
}

[[nodiscard]] std::string DescribeEditors(const EditorContext& Editor, const core::Json& Changes) {
    bool ByPerson = false;
    bool ByAgent = false;
    for (const core::Json& Change : Changes.Elements()) {
        const std::string By = Change.StringOr("by");
        ByPerson = ByPerson || By == "person";
        ByAgent = ByAgent || By == "agent";
    }
    if (ByPerson && ByAgent) {
        return Editor.Translate("editor.changes.you_and_ai");
    }
    return ByAgent ? "AI" : ByPerson ? Editor.Translate("editor.changes.you") : std::string();
}

}  // namespace

ChangesPanel::Snapshot ChangesPanel::TakeSnapshot() const {
    const runtime::Runtime& TargetRuntime = *Editor.RuntimePtr;
    const world::SceneEditSet& Edits = TargetRuntime.GetSceneEdits();
    return {
        .SceneGeneration = TargetRuntime.GetSceneGeneration(),
        .RecordCount = Edits.GetRecordCount(),
        .FileRevision = Edits.GetFileRevision(),
        .CommandsRun = Editor.Commands->GetCommandsRun(),
        .Language = std::string(Editor.Shell.GetLanguage()),
    };
}

void ChangesPanel::Update(bool Shown) {
    auto& State = Editor.Shell.GetResource<EditorChangesResource>();
    if (const Snapshot Now = TakeSnapshot(); CountedFor != Now) {
        CountedFor = Now;
        Work = agent::FindUnsavedWork(*Editor.RuntimePtr, agent::WorkLostBy::Quitting);
        const usize Count = std::as_const(*Editor.RuntimePtr).GetSceneEdits().GetEntityCount() + Work.Tunings.size() +
            Work.Materials.size() + Work.ParticleEffects.size();
        State.None = Count == 0u;
        State.Tab = State.None ? Editor.Translate("editor.panel.changes")
                               : Editor.Translate("editor.changes.tab", {{"count", Count}});
    }
    if (!Shown || ShownFor == CountedFor) {
        return;
    }
    Rows.clear();
    State.Rows.clear();
    if (const core::Result<void> Listed = ListEntities(State); !Listed) {
        State.Note = Listed.error().Message;
    } else {
        ListOthers(State);
        State.Note = Editor.Translate(Rows.empty() ? "editor.changes.all_saved" : "editor.changes.not_saved");
    }
    // Asking for the list was a command too.
    CountedFor = TakeSnapshot();
    ShownFor = CountedFor;
}

core::Result<void> ChangesPanel::ListEntities(EditorChangesResource& State) {
    const core::Result<core::Json> Listed =
        Editor.Commands->Invoke("scene_changes", core::Json::MakeObject(), agent::EditSource::Person());
    if (!Listed) {
        return core::Fail(Listed.error());
    }
    std::vector<core::Json> Entities;
    std::ranges::copy((*Listed)["entities"].Elements(), std::back_inserter(Entities));
    std::ranges::stable_sort(Entities, {}, [](const core::Json& Entity) {
        return Entity.StringOr("name");
    });
    for (const core::Json& Entity : Entities) {
        Row Added{
            .Entity = core::Uuid::Parse(Entity.StringOr("uuid")).value_or(core::Uuid{}),
            .Name = Entity.StringOr("name"),
        };
        if (Added.Name.empty()) {
            Added.Name = Entity.StringOr("uuid");
        }
        const core::Json& Changes = Entity["changes"];
        State.Rows.push_back(
            EditorReportItem{
                .Label = Added.Name,
                .Value = JoinChanges(Changes),
                .Third = DescribeEditors(Editor, Changes),
                .Style = Entity["state"] == "changed" ? "editor_body" : "editor_question",
            }
        );
        Rows.push_back(std::move(Added));
    }
    return {};
}

void ChangesPanel::ListOthers(EditorChangesResource& State) {
    const auto Add = [&](RowKind Kind, const std::string& Name, std::string What) {
        State.Rows.push_back(EditorReportItem{.Label = Name, .Value = std::move(What), .Style = "editor_body"});
        Rows.push_back(Row{.Kind = Kind, .Name = Name});
    };
    const world::World& World = Editor.RuntimePtr->GetWorld();
    for (const std::string& Name : Work.Tunings) {
        std::string Fields;
        const core::Json Unsaved = world::FindUnsavedTuningFields(World, *World.FindTuning(Name));
        for (const auto& [Field, Value] : Unsaved.Members()) {
            Fields += (Fields.empty() ? "" : ", ") + Field;
        }
        Add(RowKind::Tuning, Name, Editor.Translate("editor.changes.setting", {{"fields", Fields}}));
    }
    for (const std::string& Path : Work.Materials) {
        Add(RowKind::Material, Path, Editor.Translate("editor.changes.material"));
    }
    for (const std::string& Path : Work.ParticleEffects) {
        Add(RowKind::ParticleEffect, Path, Editor.Translate("editor.changes.particle_effect"));
    }
}

std::optional<core::Uuid> ChangesPanel::FindEntity(const ui::UiRequestedAction& Action) const {
    const bool OfEntity =
        Action.Item.has_value() && *Action.Item < Rows.size() && Rows[*Action.Item].Kind == RowKind::Entity;
    return OfEntity ? std::optional(Rows[*Action.Item].Entity) : std::nullopt;
}

std::string ChangesPanel::NameWithOthers(const Row& Picked, usize Count) const {
    return Count > 1u ? Editor.Translate("editor.changes.and_more", {{"name", Picked.Name}, {"count", Count - 1u}})
                      : Picked.Name;
}

core::Result<std::string> ChangesPanel::SaveRow(const Row& Picked) {
    core::Result<core::Json> Saved{core::Json{}};
    switch (Picked.Kind) {
        case RowKind::Entity:
            Saved = Editor.InvokeAsPerson("scene_save", {{"uuids", core::Json::MakeArray({Picked.Entity.ToString()})}});
            break;
        case RowKind::Tuning:
            Saved = Editor.InvokeAsPerson("tuning_save", {{"domain", Picked.Name}});
            break;
        case RowKind::Material:
            Saved = Editor.InvokeAsPerson("material_save", {{"path", Picked.Name}});
            break;
        case RowKind::ParticleEffect:
            Saved = Editor.InvokeAsPerson("particle_save", {{"path", Picked.Name}});
            break;
    }
    if (!Saved) {
        return core::Fail(std::move(Saved).error());
    }
    const core::Json* const Entities = Saved->Find("edited_entities");
    const usize Count = Entities != nullptr ? static_cast<usize>(Entities->AsU64().value_or(0u)) : 0u;
    return Editor.DescribeSaved(NameWithOthers(Picked, Count), *Saved);
}

core::Result<usize> ChangesPanel::DiscardRow(const Row& Picked) {
    core::Result<core::Json> Discarded{core::Json{}};
    switch (Picked.Kind) {
        case RowKind::Entity:
            Discarded =
                Editor.InvokeAsPerson("scene_discard", {{"uuids", core::Json::MakeArray({Picked.Entity.ToString()})}});
            break;
        case RowKind::Tuning: {
            const core::Json Saved = Editor.RuntimePtr->GetWorld().FindTuning(Picked.Name)->Saved;
            Discarded = Editor.InvokeAsPerson("tuning_patch", {{"domain", Picked.Name}, {"patch", Saved}});
            break;
        }
        case RowKind::Material: {
            const core::Json Saved = Editor.RuntimePtr->GetSavedMaterialLook(Picked.Name);
            Discarded = Saved.IsNull()
                ? Editor.InvokeAsPerson("material_reset", {{"path", Picked.Name}})
                : Editor.InvokeAsPerson("material_patch", {{"path", Picked.Name}, {"fields", Saved}});
            break;
        }
        case RowKind::ParticleEffect:
            Discarded = Editor.InvokeAsPerson("particle_reset", {{"path", Picked.Name}});
            break;
    }
    if (!Discarded) {
        return core::Fail(std::move(Discarded).error());
    }
    return Picked.Kind == RowKind::Entity ? (*Discarded)["discarded_uuids"].Size() : 0u;
}

void ChangesPanel::DiscardAll() {
    core::Json Uuids = core::Json::MakeArray();
    for (const auto& [Id, Edits] : std::as_const(*Editor.RuntimePtr).GetSceneEdits().GetEntityEdits()) {
        Uuids.PushBack(Id.ToString());
    }
    // One undo step brings them all back.
    agent::UndoStack& Undo = Editor.Commands->GetUndoStack();
    Undo.BeginGroup(agent::EditSource::Person());
    core::Result<void> Done;
    if (!Uuids.IsEmpty()) {
        if (core::Result<core::Json> Entities = Editor.InvokeAsPerson("scene_discard", {{"uuids", std::move(Uuids)}});
            !Entities) {
            Done = core::Fail(std::move(Entities).error());
        }
    }
    const agent::UnsavedWork Others = agent::FindUnsavedWork(*Editor.RuntimePtr, agent::WorkLostBy::Quitting);
    const auto DiscardEach = [&](RowKind Kind, const std::vector<std::string>& Names) {
        for (const std::string& Name : Names) {
            if (core::Result<usize> Dropped = DiscardRow({.Kind = Kind, .Name = Name}); !Dropped && Done) {
                Done = core::Fail(std::move(Dropped).error());
            }
        }
    };
    DiscardEach(RowKind::Tuning, Others.Tunings);
    DiscardEach(RowKind::Material, Others.Materials);
    DiscardEach(RowKind::ParticleEffect, Others.ParticleEffects);
    Editor.Commands->EndUndoGroup(agent::EditSource::Person());
    if (Done) {
        Editor.ShowStatus(
            Editor.Translate("editor.changes.discarded", {{"name", Editor.Translate("editor.changes.every_change")}})
        );
    } else {
        Editor.ShowError(Editor.Translate("editor.changes.discard_failed", {{"reason", Done.error().Message}}));
    }
}

void ChangesPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.changes_discard_all"_id) {
        DiscardAll();
        return;
    }
    const bool Save = Action.Action == "editor.changes_save"_id;
    if (!Action.Item.has_value() || *Action.Item >= Rows.size()) {
        return;
    }
    const Row Picked = Rows[*Action.Item];
    if (Save) {
        if (const core::Result<std::string> Saved = SaveRow(Picked); Saved) {
            Editor.ShowStatus(*Saved);
        } else {
            Editor.ShowError(Editor.Translate("editor.status.save_failed", {{"reason", Saved.error().Message}}));
        }
        return;
    }
    if (const core::Result<usize> Count = DiscardRow(Picked); Count) {
        Editor.ShowStatus(Editor.Translate("editor.changes.discarded", {{"name", NameWithOthers(Picked, *Count)}}));
    } else {
        Editor.ShowError(Editor.Translate("editor.changes.discard_failed", {{"reason", Count.error().Message}}));
    }
}

}  // namespace plana::editor
