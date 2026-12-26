#include "EditorContext.h"

#include <format>
#include <utility>

#include "FieldRows.h"
#include "plana/agent/EditSource.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

std::string EditorContext::Translate(
    std::string_view Key,
    std::initializer_list<std::pair<std::string_view, core::Json>> Args
) const {
    return Shell.Translate(Key, Args);
}

std::string EditorContext::DescribeKey(ShortcutCommand Command) const {
    return Preferences.Keys.DescribeFor(Command, Translate("editor.shortcut.no_key"));
}

core::Result<core::Json> EditorContext::InvokeAsPerson(std::string_view CommandName, const core::Json& Params) {
    core::Result<core::Json> Done = Commands->Invoke(CommandName, Params, agent::EditSource::Human());
    if (!Done) {
        StatusBanner = std::format("{}: {}", CommandName, Done.error().Message);
    }
    return Done;
}

void EditorContext::RunAsPerson(std::string_view CommandName, const core::Json& Params) {
    if (const core::Result<core::Json> Done = Commands->Invoke(CommandName, Params, agent::EditSource::Human());
        !Done) {
        StatusBanner = std::format("{}: {}", CommandName, Done.error().Message);
    }
}

void EditorContext::EditComponent(const core::Uuid& Entity, const std::string& ComponentName, core::Json Changed) {
    core::Json Params{{"uuid", Entity.ToString()}};
    if (ComponentName == world::NameComponent::DescribeType().Name) {
        Params["set_name"] = std::move(Changed["name"]);
    } else {
        Params["keep_world_transform"] = ComponentName == world::ChildOfComponent::DescribeType().Name;
        Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
    }
    RunAsPerson("entity_patch", Params);
}

void EditorContext::RunAsOneStep(const std::function<void()>& Edits) {
    agent::UndoStack& Undo = Commands->GetUndoStack();
    if (Undo.HasOpenGroup(agent::EditSource::Human())) {
        Edits();
        return;
    }
    Undo.BeginGroup(agent::EditSource::Human());
    Edits();
    Undo.EndGroup(agent::EditSource::Human());
}

void EditorContext::EditTuning(const std::string& Name, const std::vector<std::string>& Path, core::Json Value) {
    const core::Json Live = RuntimePtr->GetWorld().TuningToJson(Name, core::FieldFilter::Saved);
    core::Json Patch = MakeTuningPatch(Live, Path, std::move(Value));
    RunAsPerson("tuning_patch", {{"domain", Name}, {"patch", std::move(Patch)}});
}

void EditorContext::SaveTuning(std::string_view Name) {
    if (const core::Result<core::Json> Saved = InvokeAsPerson("tuning_save", {{"domain", std::string(Name)}})) {
        StatusBanner = Translate("editor.status.saved", {{"name", Saved->StringOr("path")}});
    }
}

}  // namespace plana::editor
