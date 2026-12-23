#include "ChangesPanel.h"

#include <format>
#include <optional>
#include <utility>

#include "EditorShell.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

namespace {

[[nodiscard]] std::string JoinChanges(const core::Json& Changes) {
    std::string Text;
    for (const core::Json& Change : Changes.Elements()) {
        Text += Text.empty() ? "" : ", ";
        Text += Change.StringOr("what");
    }
    return Text;
}

[[nodiscard]] std::string DescribeEditors(const core::Json& Changes) {
    bool ByPerson = false;
    bool ByAgent = false;
    for (const core::Json& Change : Changes.Elements()) {
        const std::string By = Change.StringOr("by");
        ByPerson = ByPerson || By == "person";
        ByAgent = ByAgent || By == "agent";
    }
    if (ByPerson && ByAgent) {
        return "You + AI";
    }
    return ByAgent ? "AI" : ByPerson ? "You" : "";
}

}  // namespace

void ChangesPanel::Update(agent::EditorCommandRegistry& Commands, EditorShellResource& State, bool Shown) {
    const runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const world::SceneEditSet& Edits = TargetRuntime.GetSceneEdits();
    State.ChangesTab = Edits.IsEmpty() ? "Changes" : std::format("Changes ({})", Edits.GetEntityCount());
    State.ChangesNone = Edits.IsEmpty();
    const Snapshot Now{
        .SceneGeneration = TargetRuntime.GetSceneGeneration(),
        .RecordCount = Edits.GetRecordCount(),
        .FileRevision = Edits.GetFileRevision(),
        .Entities = Edits.GetEntityCount(),
        .UndoSteps = Commands.GetUndoStack().GetSteps().size(),
    };
    if (!Shown || ShownFor == Now) {
        return;
    }
    ShownFor = Now;
    Rows.clear();
    State.ChangesRows.clear();
    const core::Result<core::Json> Listed =
        Commands.Invoke("scene_changes", core::Json::MakeObject(), agent::EditSource::Human());
    if (!Listed) {
        State.ChangesNote = Listed.error().Message;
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
        State.ChangesRows.push_back(
            EditorReportItem{
                .Label = Added.Name,
                .Value = JoinChanges(Changes),
                .Third = DescribeEditors(Changes),
                .Style = Entity["state"] == "changed" ? "editor_body" : "editor_question",
            }
        );
        Rows.push_back(std::move(Added));
    }
    State.ChangesNote = Rows.empty() ? "Everything in the scene is saved" : "Not saved in the scene yet";
}

std::optional<core::Uuid> ChangesPanel::FindEntity(const ui::UiRequestedAction& Action) const {
    return Action.Item.has_value() && *Action.Item < Rows.size() ? std::optional(Rows[*Action.Item].Entity)
                                                                 : std::nullopt;
}

bool ChangesPanel::RunAction(
    const ui::UiRequestedAction& Action,
    agent::EditorCommandRegistry& Commands,
    std::string& Status
) {
    const bool Save = Action.Action == "editor.changes_save"_id;
    const bool Discard = Action.Action == "editor.changes_discard"_id;
    const bool DiscardAll = Action.Action == "editor.changes_discard_all"_id;
    if (!Save && !Discard && !DiscardAll) {
        return false;
    }
    core::Json Uuids = core::Json::MakeArray();
    std::string Name;
    if (DiscardAll) {
        for (const auto& [Id, Edits] : std::as_const(Commands.GetRuntime()).GetSceneEdits().GetEntityEdits()) {
            Uuids.PushBack(Id.ToString());
        }
        Name = "every change";
    } else if (Action.Item.has_value() && *Action.Item < Rows.size()) {
        Uuids.PushBack(Rows[*Action.Item].Entity.ToString());
        Name = Rows[*Action.Item].Name;
    }
    if (Uuids.IsEmpty()) {
        return true;
    }
    const usize Asked = Uuids.Size();
    const core::Result<core::Json> Done = Commands.Invoke(
        Save ? "scene_save" : "scene_discard",
        core::Json{{"uuids", std::move(Uuids)}},
        agent::EditSource::Human()
    );
    if (!Done) {
        Status = std::format("{}: {}", Save ? "Save" : "Discard", Done.error().Message);
        return true;
    }
    const usize Changed =
        Save ? static_cast<usize>((*Done)["edited_entities"].AsU64().value_or(0u)) : (*Done)["discarded_uuids"].Size();
    const std::string With = Changed > Asked ? std::format(" and {} that go with it", Changed - Asked) : "";
    Status =
        Save ? std::format("Saved {}{}", Name, With) : std::format("Discarded {}{} (Undo brings it back)", Name, With);
    return true;
}

}  // namespace plana::editor
