#include "ChangesPanel.h"

#include <array>
#include <format>
#include <optional>
#include <utility>

#include "EditorContext.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneEditSet.h"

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
    static constexpr std::array Actions = {
        "editor.changes_pick"_id,
        "editor.changes_save"_id,
        "editor.changes_discard"_id,
        "editor.changes_discard_all"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/changes.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorChangesResource>,
        .Actions = Actions,
    };
}

namespace {

[[nodiscard]] std::string JoinChanges(const core::Json& Changes) {
    std::string Text;
    for (const core::Json& Change : Changes.Elements()) {
        Text += Text.empty() ? "" : ", ";
        Text += Change.StringOr("what");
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

void ChangesPanel::Update(bool Shown) {
    auto& State = Editor.Shell.GetResource<EditorChangesResource>();
    const runtime::Runtime& TargetRuntime = *Editor.RuntimePtr;
    const world::SceneEditSet& Edits = TargetRuntime.GetSceneEdits();
    State.Tab = Edits.IsEmpty() ? Editor.Translate("editor.panel.changes")
                                : Editor.Translate("editor.changes.tab", {{"count", Edits.GetEntityCount()}});
    State.None = Edits.IsEmpty();
    const Snapshot Now{
        .SceneGeneration = TargetRuntime.GetSceneGeneration(),
        .RecordCount = Edits.GetRecordCount(),
        .FileRevision = Edits.GetFileRevision(),
        .Entities = Edits.GetEntityCount(),
        .UndoSteps = Editor.Commands->GetUndoStack().GetSteps().size(),
        .Language = std::string(Editor.Shell.GetLanguage()),
    };
    if (!Shown || ShownFor == Now) {
        return;
    }
    ShownFor = Now;
    Rows.clear();
    State.Rows.clear();
    const core::Result<core::Json> Listed =
        Editor.Commands->Invoke("scene_changes", core::Json::MakeObject(), agent::EditSource::Human());
    if (!Listed) {
        State.Note = Listed.error().Message;
        return;
    }
    for (const core::Json& Entity : (*Listed)["entities"].Elements()) {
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
    State.Note = Editor.Translate(Rows.empty() ? "editor.changes.all_saved" : "editor.changes.not_saved");
}

std::optional<core::Uuid> ChangesPanel::FindEntity(const ui::UiRequestedAction& Action) const {
    return Action.Item.has_value() && *Action.Item < Rows.size() ? std::optional(Rows[*Action.Item].Entity)
                                                                 : std::nullopt;
}

bool ChangesPanel::RunAction(const ui::UiRequestedAction& Action) {
    const bool Save = Action.Action == "editor.changes_save"_id;
    const bool Discard = Action.Action == "editor.changes_discard"_id;
    const bool DiscardAll = Action.Action == "editor.changes_discard_all"_id;
    if (!Save && !Discard && !DiscardAll) {
        return false;
    }
    core::Json Uuids = core::Json::MakeArray();
    std::string Name;
    if (DiscardAll) {
        for (const auto& [Id, Edits] : std::as_const(*Editor.RuntimePtr).GetSceneEdits().GetEntityEdits()) {
            Uuids.PushBack(Id.ToString());
        }
        Name = Editor.Translate("editor.changes.every_change");
    } else if (Action.Item.has_value() && *Action.Item < Rows.size()) {
        Uuids.PushBack(Rows[*Action.Item].Entity.ToString());
        Name = Rows[*Action.Item].Name;
    }
    if (Uuids.IsEmpty()) {
        return true;
    }
    const usize Asked = Uuids.Size();
    const core::Result<core::Json> Done = Editor.Commands->Invoke(
        Save ? "scene_save" : "scene_discard",
        core::Json{{"uuids", std::move(Uuids)}},
        agent::EditSource::Human()
    );
    if (!Done) {
        Editor.StatusBanner = Editor.Translate(
            Save ? "editor.status.save_failed" : "editor.changes.discard_failed",
            {{"reason", Done.error().Message}}
        );
        return true;
    }
    const usize Changed =
        Save ? static_cast<usize>((*Done)["edited_entities"].AsU64().value_or(0u)) : (*Done)["discarded_uuids"].Size();
    if (Changed > Asked) {
        Name = Editor.Translate("editor.changes.and_more", {{"name", Name}, {"count", Changed - Asked}});
    }
    Editor.StatusBanner = Editor.Translate(Save ? "editor.status.saved" : "editor.changes.discarded", {{"name", Name}});
    return true;
}

}  // namespace plana::editor
