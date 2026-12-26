#include "EditorContext.h"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "FieldRows.h"
#include "plana/agent/EditSource.h"
#include "plana/world/Components.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::editor {

void EditorContext::ShowStatus(std::string Text) {
    Status = std::move(Text);
    StatusIsError = false;
}

void EditorContext::ShowError(std::string Text) {
    PLANA_LOG_INFO("Refused: {}", Text);
    Status = std::move(Text);
    StatusIsError = true;
}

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
    core::Result<core::Json> Done = Commands->Invoke(CommandName, Params, agent::EditSource::Person());
    if (!Done) {
        ShowError(Done.error().Message);
    }
    return Done;
}

void EditorContext::RunAsPerson(std::string_view CommandName, const core::Json& Params) {
    [[maybe_unused]] const core::Result<core::Json> Done = InvokeAsPerson(CommandName, Params);
}

void EditorContext::EditComponent(const core::Uuid& Entity, const std::string& ComponentName, core::Json Changed) {
    core::Json Params{{"uuid", Entity.ToString()}};
    if (ComponentName == world::NameComponent::DescribeType().Name) {
        Params["set_name"] = std::move(Changed["name"]);
    } else {
        Params["keep_world_transform"] = ComponentName == world::ChildOfComponent::DescribeType().Name;
        Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
    }
    core::Json Before = ReadComponent(Entity, ComponentName);
    RunAsPerson("entity_patch", Params);
    NewEdits.push_back(
        {.Entity = Entity,
         .Component = ComponentName,
         .Before = std::move(Before),
         .After = ReadComponent(Entity, ComponentName)}
    );
}

core::Json EditorContext::ReadComponent(const core::Uuid& Entity, const std::string& ComponentName) const {
    const world::World& World = RuntimePtr->GetWorld();
    const world::IComponentPool* const Pool = World.FindPoolByName(ComponentName);
    return Pool != nullptr
        ? Pool->SerializeEntityJson(World.FindEntityByUuid(Entity), core::FieldFilter::Editable).value_or(core::Json{})
        : core::Json{};
}

void EditorContext::ReportReturnedEdit() {
    for (const ComponentEdit& Edit : std::exchange(NewEdits, {})) {
        if (RuntimePtr->IsSimulationPaused() && Edit.Before != Edit.After &&
            ReadComponent(Edit.Entity, Edit.Component) == Edit.Before) {
            ShowStatus(Translate("editor.status.edit_returned", {{"component", Edit.Component}}));
        }
    }
}

std::string EditorContext::DescribeSaved(std::string_view Name, const core::Json& Saved) const {
    std::string Text = Translate("editor.status.saved", {{"name", Name}});
    if (const core::Json* const Skipped = Saved.Find("skipped_uuids"); Skipped != nullptr && !Skipped->IsEmpty()) {
        Text += "; " + Translate("editor.status.save_skipped", {{"count", Skipped->Size()}});
    }
    const core::Json* const Prefabs = Saved.Find("prefabs");
    if (Prefabs == nullptr) {
        return Text;
    }
    for (const core::Json& Prefab : Prefabs->Elements()) {
        const core::Json* const Live = Prefab.Find("live_instances");
        const u32 LiveCount = Live != nullptr ? Live->AsU32().value_or(0u) : 0u;
        Text += Translate("editor.status.saved_prefab", {{"path", Prefab.StringOr("path")}, {"count", LiveCount}});
        const core::Json* const Overruled = Prefab.Find("overruled_values");
        if (const u32 Count = Overruled != nullptr ? Overruled->AsU32().value_or(0u) : 0u; Count > 0u) {
            Text += "; " + Translate("editor.status.save_overruled", {{"count", Count}});
        }
    }
    return Text;
}

std::string EditorContext::DescribeTakenBack(const core::Json& Answer) const {
    std::vector<std::string> Targets;
    std::vector<std::string> Fields;
    for (const core::Json& Change : Answer["changes"].Elements()) {
        if (const std::string Target = Change.StringOr("target"); !std::ranges::contains(Targets, Target)) {
            Targets.push_back(Target);
        }
        if (const std::string What = Change.StringOr("what"); !std::ranges::contains(Fields, What)) {
            Fields.push_back(What);
        }
    }
    if (Targets.empty()) {
        return Answer.StringOr("summary");
    }
    std::string What = Targets.size() == 1u
        ? Targets.front()
        : Translate("editor.status.taken_back_more", {{"name", Targets.front()}, {"count", Targets.size() - 1u}});
    if (Fields.size() == 1u) {
        What += ", " + Fields.front();
    }
    return Answer["by"] == "agent" ? Translate("editor.status.taken_back_by_ai", {{"what", What}}) : What;
}

void EditorContext::RunAsOneStep(const std::function<void()>& Edits) {
    agent::UndoStack& Undo = Commands->GetUndoStack();
    if (Undo.HasOpenGroup(agent::EditSource::Person())) {
        Edits();
        return;
    }
    Undo.BeginGroup(agent::EditSource::Person());
    Edits();
    Commands->EndUndoGroup(agent::EditSource::Person());
}

void EditorContext::EditTuning(const std::string& Name, const std::vector<std::string>& Path, core::Json Value) {
    const core::Json Live = RuntimePtr->GetWorld().TuningToJson(Name, core::FieldFilter::Saved);
    core::Json Patch = MakeTuningPatch(Live, Path, std::move(Value));
    RunAsPerson("tuning_patch", {{"domain", Name}, {"patch", std::move(Patch)}});
}

void EditorContext::DiscardTuningEdits(std::string_view Name) {
    const world::World& World = RuntimePtr->GetWorld();
    const world::TuningSlot* const Slot = World.FindTuning(Name);
    if (Slot == nullptr) {
        return;
    }
    const core::Json Unsaved = world::FindUnsavedTuningFields(World, *Slot);
    core::Json InFile = core::Json::MakeObject();
    for (const auto& [Key, Value] : Unsaved.Members()) {
        const core::Json* const Saved = Slot->Saved.Find(Key);
        InFile[Key] = Saved != nullptr ? *Saved : Slot->Defaults[Key];
    }
    RunAsPerson("tuning_patch", {{"domain", std::string(Name)}, {"patch", std::move(InFile)}});
}

void EditorContext::SaveTuning(std::string_view Name) {
    if (const core::Result<core::Json> Saved = InvokeAsPerson("tuning_save", {{"domain", std::string(Name)}})) {
        ShowStatus(Translate("editor.status.saved", {{"name", Saved->StringOr("path")}}));
    }
}

std::vector<core::Uuid> ReadUuids(const core::Json& Texts) {
    std::vector<core::Uuid> Ids;
    for (const core::Json& Text : Texts.Elements()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(*Text.AsString())) {
            Ids.push_back(*Id);
        }
    }
    return Ids;
}

}  // namespace plana::editor
