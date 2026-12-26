#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "plana/agent/UndoStack.h"

namespace plana::editor {

void EditorSession::ImplState::RunFieldRowAction(const ui::UiRequestedAction& Action) {
    const FieldRows* const Rows = Action.List == "inspector_rows"_id ? &Details.GetRows()
        : Action.List == "env_mixer_rows"_id                         ? &EnvironmentMixer.GetRows()
        : Action.List == "project_settings_rows"_id                  ? &ProjectSettings.GetRows()
                                                                     : nullptr;
    const FieldRowSource* const Row = Rows != nullptr ? Rows->Find(Action) : nullptr;
    if (Row == nullptr) {
        return;
    }
    if (Action.Action == "editor.field_remove"_id) {
        if (Row->Particle.has_value()) {
            PatchEffect(ParticlePanel::MakeRemoval(*Row->Particle));
        } else if (Row->Entity.has_value()) {
            RemoveComponent(*Row);
        }
        return;
    }
    if (Row->OpensRows()) {
        if (Rows == &ProjectSettings.GetRows()) {
            ProjectSettings.FlipSection(Row->Owner);
        } else if (FieldSections& Sections = Details.GetSections(); !Sections.ShowAll) {
            // A search shows every section open, so there is nothing to close until it is cleared.
            Sections.Flip(Row->Owner);
        }
        return;
    }
    if (Row->Kind == FieldRowKind::Button) {
        RunFieldButton(*Row);
        return;
    }
    if (Action.Action == "editor.field_open"_id) {
        if (Row->Unset) {
            return;
        }
        OpenValue.Toggle(*Row);
        RevealOpenValue = true;
        return;
    }
    if (Action.Action == "editor.field_key_add"_id) {
        ProjectSettings.WaitForKey(*Row);
        return;
    }
    if (Action.Action == "editor.field_reset"_id) {
        EditField(*Row, false, [&Row](const FieldRowSource&) {
            return Row->StartValue;
        });
        return;
    }
    if (Action.Action == "editor.field_pick"_id || Action.Action == "editor.field_pick_in_viewport"_id) {
        PickEntityFor(*Row, Action.Action == "editor.field_pick_in_viewport"_id);
        return;
    }
    if (Action.Action == "editor.field_drop"_id) {
        const bool IsFile = Action.Text.contains("://");
        const bool Taken = Row->Field != nullptr &&
            (IsFile ? Row->Field->Kind == core::FieldKind::String && Row->Field->JsonKey.ends_with("path")
                    : Row->Field->Kind == core::FieldKind::EntityRef);
        if (Taken) {
            EditField(*Row, false, [&Action](const FieldRowSource&) {
                return core::Json(Action.Text);
            });
        } else {
            Editor.ShowStatus(Editor.Translate(
                "editor.status.drop_not_taken",
                {{"field", Row->Field != nullptr ? Row->Field->JsonKey : Row->Owner}}
            ));
        }
        return;
    }
    ShowNotice(CheckTypedValue(*Row, Action));
    // Each entity's own value with this edit: typing X leaves every entity's Y and Z.
    const bool Drags = IsNumberDrag(Action.Action);
    EditField(*Row, Drags || Action.Action == "editor.field_slider"_id, [&](const FieldRowSource& Edited) {
        std::optional<core::Json> Value = Drags ? ReadDrag(Edited, Action) : Particles.ReadEdit(Edited, Action);
        if (Value.has_value() && *Value != ParticlePanel::ReadShown(Edited) && (Drags || IsAxisAction(Action.Action)) &&
            Edited.OwnerKind == FieldOwnerKind::Component && Edited.Kind == FieldRowKind::Field) {
            Value = KeepOtherNumbers(Edited.Current, *std::move(Value));
        }
        return Value;
    });
}

std::optional<core::Json> EditorSession::ImplState::ReadDrag(
    const FieldRowSource& Row,
    const ui::UiRequestedAction& Action
) {
    if (Row.Kind != FieldRowKind::Field || Row.Field == nullptr || Row.Unset) {
        return std::nullopt;
    }
    const auto Start = DragStarts.try_emplace(Row.Entity.value_or(core::Uuid{}), ParticlePanel::ReadShown(Row)).first;
    return ReadNumberDrag(*Row.Field, Start->second, Action);
}

void EditorSession::ImplState::EditField(
    const FieldRowSource& Row,
    bool ByDrag,
    const std::function<std::optional<core::Json>(const FieldRowSource&)>& ReadEdit
) {
    std::vector<std::pair<FieldRowSource, core::Json>> Edits;
    std::vector<std::string> Held;
    for (FieldRowSource& Edited : Details.ListEditedRows(Row)) {
        if (Edited.OwnerKind == FieldOwnerKind::Particle) {
            Held.push_back(Effect.Path);
        } else {
            Held.push_back(Edited.Entity.has_value() ? Edited.Entity->ToString() : Edited.Owner);
        }
        std::optional<core::Json> Value = ReadEdit(Edited);
        const core::Json Before = Edited.Unset ? core::Json() : ParticlePanel::ReadShown(Edited);
        if (Value.has_value() && *Value != Before) {
            Edits.emplace_back(std::move(Edited), *std::move(Value));
        }
    }
    if (Edits.empty() || (ByDrag && PointerDragCancelled)) {
        return;
    }
    if (ByDrag) {
        BeginPointerDrag(std::move(Held));
    }
    Editor.RunAsOneStep([&] {
        for (auto& [Edited, Value] : Edits) {
            WriteFieldValue(Edited, std::move(Value));
        }
    });
}

void EditorSession::ImplState::RemoveComponent(const FieldRowSource& Row) {
    Editor.RunAsOneStep([&] {
        for (const FieldRowSource& Edited : Details.ListEditedRows(Row)) {
            const core::Json Params{
                {"uuid", Edited.Entity->ToString()},
                {"remove_components", {Edited.Owner}},
                {"keep_world_transform", true},
            };
            if (Editor.InvokeAsPerson("entity_patch", Params)) {
                Editor.ShowStatus(Editor.Translate("editor.status.removed", {{"name", Edited.Owner}}));
            }
        }
    });
}

void EditorSession::ImplState::PickEntityFor(const FieldRowSource& Row, bool InViewport) {
    EntityLinks.SetField(Details.ListEditedRows(Row));
    if (!InViewport) {
        OpenDialog(EditorDialog::PickEntity);
    } else if (CurrentPlayState() == EditorPlayState::Playing) {
        Editor.ShowStatus(Editor.Translate("editor.status.pause_to_pick"));
    } else {
        EntityLinks.WaitForClick();
    }
}

void EditorSession::ImplState::WriteFieldValue(const FieldRowSource& Row, core::Json Shown) {
    core::Json Changed = core::Json::MakeObject();
    switch (Row.OwnerKind) {
        case FieldOwnerKind::Component:
            if (Row.Entity.has_value()) {
                Details.RememberAngles(Row, Shown);
                Changed[Row.Field->JsonKey] = std::move(Shown);
                Editor.EditComponent(*Row.Entity, Row.Owner, std::move(Changed));
            }
            return;
        case FieldOwnerKind::Tuning:
            Editor.EditTuning(Row.Owner, Row.Path, std::move(Shown));
            return;
        case FieldOwnerKind::Material:
            Changed[Row.Field->JsonKey] = std::move(Shown);
            Editor.RunAsPerson("material_patch", {{"path", Row.Owner}, {"fields", std::move(Changed)}});
            return;
        case FieldOwnerKind::Particle:
            PatchEffect(ParticlePanel::MakeEdit(Row, std::move(Shown)));
            return;
        case FieldOwnerKind::HumanoidBone:
            return;  // its rows are buttons
    }
}

EditorSession::ImplState::ShownFieldRows EditorSession::ImplState::GetShownFieldRows() const {
    if (Editor.OpenWindow == EditorWindow::ProjectSettings) {
        return {.List = "project_settings_rows", .Sources = ProjectSettings.GetRows().Sources};
    }
    const core::StringId Page = Editor.Shell.GetSelectedTab("details");
    if (Page == "env_mixer"_id) {
        return {.List = "env_mixer_rows", .Sources = EnvironmentMixer.GetRows().Sources};
    }
    return {.List = "inspector_rows", .Sources = Details.GetRows().Sources};
}

const FieldRowSource* EditorSession::ImplState::FindOpenValueRow() const {
    const std::optional<FieldRowSource>& Open = OpenValue.TryGetRow();
    if (!Open.has_value()) {
        return nullptr;
    }
    const std::span<const FieldRowSource> Rows = GetShownFieldRows().Sources;
    const auto Found = std::ranges::find_if(Rows, [&Open](const FieldRowSource& Row) {
        return Row.IsSameField(*Open);
    });
    return Found != Rows.end() ? &*Found : nullptr;
}

void EditorSession::ImplState::EditOpenValue(const ui::UiRequestedAction& Action) {
    const FieldRowSource* const Row = FindOpenValueRow();
    if (Row == nullptr) {
        return;
    }
    std::optional<core::Json> Shown = OpenValue.ReadEdit(Action);
    ShowNotice(OpenValue.TakeNotice());
    EditField(*Row, false, [&Shown](const FieldRowSource& Edited) {
        return Edited.Unset ? std::nullopt : Shown;
    });
}

void EditorSession::ImplState::ShowNotice(const ValueNotice& Notice) {
    if (!Notice.Key.empty()) {
        Editor.ShowStatus(
            Editor.Translate(Notice.Key, {{"low", Notice.Low}, {"high", Notice.High}, {"names", Notice.Names}})
        );
    }
}

void EditorSession::ImplState::UpdateOpenValue() {
    const FieldRowSource* const Row = FindOpenValueRow();
    if (Row == nullptr) {
        OpenValue.Close();
        OpenValueRow.reset();
    } else {
        // An edit can add rows above, such as the one that resets an effect.
        const auto RowIndex = static_cast<usize>(Row - GetShownFieldRows().Sources.data());
        RevealOpenValue = RevealOpenValue || (OpenValueRow.has_value() && *OpenValueRow != RowIndex);
        OpenValueRow = RowIndex;
        const core::Json Shown = ParticlePanel::ReadShown(*Row);
        Editor.Shell.MoveNode(
            "value_editor",
            Editor.OpenWindow == EditorWindow::ProjectSettings ? "project_settings_page" : "details"
        );
        OpenValue.SetValue(Shown);
        if (RevealOpenValue && Editor.Shell.FindNode("value_editor").has_value()) {
            const ShownFieldRows Rows = GetShownFieldRows();
            const f32 Top = static_cast<f32>(Row - Rows.Sources.data()) * FieldRowPixels;
            Editor.Shell.ScrollIntoView(Rows.List, Top, Top + FieldRowPixels);
            RevealOpenValue = false;
        }
        std::optional<core::Json> Dragged = OpenValue.FollowPointer(Editor.Shell);
        if (Dragged.has_value() && *Dragged != Shown && !PointerDragCancelled) {
            EditField(*Row, true, [&Dragged](const FieldRowSource& Edited) {
                return Edited.Unset ? std::nullopt : Dragged;
            });
        }
        ShowNotice(OpenValue.TakeNotice());
    }
    OpenValue.Show(Editor.Shell);
}

void EditorSession::ImplState::RunFieldButton(const FieldRowSource& Row) {
    switch (Row.OwnerKind) {
        case FieldOwnerKind::Tuning:
            if (Row.Button == FieldButton::Reset) {
                Editor.DiscardTuningEdits(Row.Owner);
            } else {
                Editor.SaveTuning(Row.Owner);
            }
            return;
        case FieldOwnerKind::Material:
            if (Row.Button == FieldButton::Reset) {
                Editor.RunAsPerson("material_reset", {{"path", Row.Owner}});
            } else if (
                const core::Result<core::Json> Saved = Editor.InvokeAsPerson("material_save", {{"path", Row.Owner}})
            ) {
                Editor.ShowStatus(Editor.Translate("editor.status.saved", {{"name", Saved->StringOr("file")}}));
                // A running game cooks its own files again, the engine's only a build.
                if (Saved->StringOr("file").starts_with("engine://")) {
                    Editor.AddStatus("; " + Editor.Translate("editor.status.shown_after_build"));
                }
            }
            return;
        case FieldOwnerKind::Particle:
            RunEffectButton(Row);
            return;
        case FieldOwnerKind::HumanoidBone:
            Details.GetBoneRows().SetPickedBone(asset::ParseHumanoidBoneId(Row.Owner));
            OpenDialog(EditorDialog::PickJoint);
            return;
        case FieldOwnerKind::Component:
            if (Row.Entity.has_value()) {
                Editor.EditComponent(*Row.Entity, Row.Owner, core::Json::MakeObject());
            }
            return;
    }
}

void EditorSession::ImplState::BeginPointerDrag(std::vector<std::string> Held) {
    if (PointerDragging) {
        return;
    }
    PointerDragging = true;
    Editor.Commands->GetUndoStack().BeginGroup(agent::EditSource::Person(), std::move(Held));
}

bool EditorSession::ImplState::CancelPointerDrag() {
    const bool Changed = Editor.Commands->GetUndoStack().TryGetOpenStep(agent::EditSource::Person()) != nullptr;
    Gizmo.EndDrag();
    EndPointerDrag();
    PointerDragCancelled = true;
    return Changed;
}

void EditorSession::ImplState::EndPointerDrag() {
    Particles.EndDrag();
    DragStarts.clear();
    if (PointerDragging) {
        PointerDragging = false;
        Editor.Commands->EndUndoGroup(agent::EditSource::Person());
    }
}

// The dragged row's entity, or the whole selection when it is selected, goes under Parent; under nothing without one.
void EditorSession::ImplState::AttachEntities(std::string_view DraggedUuid, const core::Uuid& Parent) {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const std::optional<core::Uuid> DraggedId = core::Uuid::Parse(DraggedUuid);
    const world::EntityId Dragged = World.FindEntityByUuid(DraggedId.value_or(core::Uuid{}));
    if (Effect.IsOpen() || !World.IsAlive(Dragged)) {
        return;
    }
    if (!Editor.Selection.Contains(Dragged)) {
        Editor.Selection.Set(Dragged);
    }
    const std::string_view ChildOf = world::ChildOfComponent::DescribeType().Name;
    const SelectedEdits Attached =
        EditEachSelected("entity_patch", [&](world::EntityId Entity) -> std::optional<core::Json> {
            const auto* const Current = World.TryGet<world::ChildOfComponent>(Entity);
            const core::Uuid CurrentParent = Current != nullptr ? Current->Parent.Id : core::Uuid{};
            if (CurrentParent == Parent || World.GetUuid(Entity) == Parent) {
                return std::nullopt;
            }
            core::Json Params{{"keep_world_transform", true}};
            if (Parent.IsValid()) {
                Params["components"] = {{ChildOf, {{"parent", Parent.ToString()}}}};
            } else {
                Params["remove_components"] = core::Json::MakeArray({core::Json(ChildOf)});
            }
            return Params;
        });
    if (!Attached.Done.empty() && Attached.Refused > 0u) {
        Editor.ShowError(Editor.Translate("editor.status.attached", {{"count", Attached.Done.size()}}));
        AddRefused(Attached);
    }
}

}  // namespace plana::editor
