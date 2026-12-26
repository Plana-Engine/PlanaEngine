#include "ProjectSettingsPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <utility>

#include "EditorContext.h"
#include "EntityRows.h"
#include "InputRows.h"
#include "Shortcuts.h"
#include "ValueEditor.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/EnumNames.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputPrompt.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::editor {

const core::TypeDescriptor& EditorProjectSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorProjectSettingsResource>("What the Project Settings window shows")
            .Field("Shown", &EditorProjectSettingsResource::Shown)
            .Field("Categories", &EditorProjectSettingsResource::Categories)
            .Field("Rows", &EditorProjectSettingsResource::Rows)
            .Build();
    return Descriptor;
}

namespace {

// The engine's tunings in the order Project Settings lists them; the game's own come after them.
struct EngineTuning {
    // String key of its category.
    std::string_view Category;
    std::string_view Name;
};
constexpr std::array<EngineTuning, 7> EngineTunings = {{
    {.Category = "editor.project_category.rendering", .Name = render_extract::RenderTuningParams::TuningName},
    {.Category = "editor.project_category.input", .Name = platform::InputBindingsParams::TuningName},
    {.Category = "editor.project_category.input", .Name = platform::InputPromptParams::TuningName},
    {.Category = "editor.project_category.physics", .Name = physics::PhysicsLayersTuningParams::TuningName},
    {.Category = "editor.project_category.physics", .Name = physics::SurfaceMaterialsTuningParams::TuningName},
    {.Category = "editor.project_category.animation", .Name = anim::SpringBoneTuningParams::TuningName},
}};

}  // namespace

ShellPanel ProjectSettingsPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/project_settings.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorProjectSettingsResource>,
    };
}

void ProjectSettingsPanel::Update() {
    auto& State = Editor.Shell.GetResource<EditorProjectSettingsResource>();
    State.Shown = Editor.OpenWindow == EditorWindow::ProjectSettings;
    if (!State.Shown) {
        return;
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const auto Slots = World.GetTunings();
    const auto Revisions = Slots | std::views::transform([this](const world::TuningSlot& Slot) -> std::optional<u64> {
                               return Sections.IsSectionOpen(Slot.Name) ? std::optional{Slot.Revision} : std::nullopt;
                           });
    if (std::ranges::equal(ShownTuningRevisions, Revisions)) {
        return;
    }
    ShownTuningRevisions.assign(Revisions.begin(), Revisions.end());
    Rows = FieldRows{};
    const bool EveryCategory = !Search.empty() && SearchesEveryCategory;
    State.Categories.clear();
    ShownCategories.clear();
    const auto AddTuning = [&](std::string_view Category, const world::TuningSlot& Slot) {
        const std::string Name(Slot.Name);
        const bool Picked = !EveryCategory && Category == PickedCategory;
        if (ShownCategories.empty() || ShownCategories.back() != Category) {
            ShownCategories.push_back(Category);
            State.Categories.push_back(
                EditorReportItem{.Label = Editor.Translate(Category), .Style = Picked ? "editor_selected" : "row"}
            );
        }
        if (!Picked && !EveryCategory) {
            return;
        }
        const core::Json Unsaved = world::FindUnsavedTuningFields(World, Slot);
        const std::string Label = (EveryCategory ? std::format("{}: {}", Editor.Translate(Category), Name) : Name) +
            std::string(Unsaved.IsEmpty() ? std::string_view{} : UnsavedMark);
        const usize First = Rows.Items.size();
        if (Name == platform::InputBindingsParams::TuningName) {
            if (Rows.AddHeader(Name, Label, Sections)) {
                const auto& Bindings = World.GetTuning<platform::InputBindingsParams>();
                AddInputBindingRows(Rows, Bindings, Sections, AddingKeyTo, Editor.Shell);
            }
        } else if (Name == platform::InputPromptParams::TuningName) {
            if (Rows.AddHeader(Name, Label, Sections)) {
                AddInputPromptRows(Rows, World.GetTuning<platform::InputPromptParams>(), Sections, Editor.Shell);
            }
        } else {
            const FieldSection Section{.Section = Name, .Label = Label, .Owner = Name};
            Rows.AddSection(Section, *Slot.Descriptor, Slot.Find(World), Sections);
        }
        if (!Slot.GameOwned) {
            Rows.Items[First].Note = Editor.Translate("editor.project_settings.every_game");
        }
        Rows.OfferReset(First, Slot.Defaults);
        MarkUnsavedTuningFields(Editor, Rows, First, Slot, Unsaved);
        if (!Unsaved.IsEmpty() && Sections.IsSectionOpen(Name)) {
            Rows.AddButton(
                FieldOwnerKind::Tuning,
                Slot.Name,
                FieldButton::Reset,
                Editor.Translate("editor.project_settings.discard")
            );
        }
        if (Sections.IsSectionOpen(Name)) {
            Rows.AddButton(
                FieldOwnerKind::Tuning,
                Slot.Name,
                FieldButton::Save,
                Editor.Translate("editor.project_settings.save", {{"file", world::TuningFilePath(Slot)}})
            );
        }
    };
    for (const EngineTuning& Engine : EngineTunings) {
        if (const world::TuningSlot* const Slot = World.FindTuning(Engine.Name); Slot != nullptr) {
            AddTuning(Engine.Category, *Slot);
        }
    }
    for (const world::TuningSlot& Slot : Slots) {
        // A tuning of view options only, as debug drawing, is the View menu's.
        if (!Slot.Saved.IsEmpty() && !std::ranges::contains(EngineTunings, Slot.Name, &EngineTuning::Name)) {
            AddTuning("editor.project_category.game", Slot);
        }
    }
    Rows.KeepMatching(Search);
    Rows.WriteKeys();
    DrawValuePreviews("project_settings", Rows, Editor.Shell);
    State.Rows = Rows.Items;
}

void ProjectSettingsPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.project_search"_id) {
        SearchesEveryCategory = true;
        Search = Action.Text;
        Sections.ShowAll = !Search.empty();
    } else if (
        Action.Action == "editor.project_category"_id && Action.Item.has_value() &&
        *Action.Item < ShownCategories.size()
    ) {
        SearchesEveryCategory = false;
        PickedCategory = ShownCategories[*Action.Item];
    } else {
        return;
    }
    AddingKeyTo.reset();
    ShownTuningRevisions.clear();
    Editor.Shell.ScrollIntoView("project_settings_rows", 0.0f, 0.0f);
}

void ProjectSettingsPanel::FlipSection(const std::string& Name) {
    // A search shows every section open, so there is nothing to close until it is cleared.
    if (!Sections.ShowAll) {
        Sections.Flip(Name);
        ShownTuningRevisions.clear();
    }
}

void ProjectSettingsPanel::WaitForKey(const FieldRowSource& Row) {
    AddingKeyTo = AddingKeyTo == Row.Path ? std::nullopt : std::optional(Row.Path);
    Editor.ShowStatus(
        AddingKeyTo.has_value() ? Editor.Translate("editor.project_settings.press_key", {{"name", Row.Path.back()}})
                                : std::string()
    );
    ShownTuningRevisions.clear();
}

void ProjectSettingsPanel::StopWaitingForKey() {
    AddingKeyTo.reset();
    ShownTuningRevisions.clear();
}

bool ProjectSettingsPanel::TakeAddedKey(const platform::InputFrame& Keys, bool Left) {
    if (!AddingKeyTo.has_value()) {
        return false;
    }
    const auto Pressed = std::ranges::find_if(core::EnumValues<platform::KeyCode>, [&Keys](platform::KeyCode Key) {
        // The left button works the Editor itself, so it is typed as "Mouse Left". A modifier is meant by itself only
        // when it goes up again with no other key in between.
        return Key != platform::KeyCode::Count && Key != platform::KeyCode::MouseLeft &&
            (platform::IsModifierKey(Key) ? Keys.WasKeyReleased(Key) : Keys.WasKeyPressed(Key));
    });
    Left = Left || Keys.WasKeyPressed(platform::KeyCode::MouseLeft);
    if (!Left && Pressed == core::EnumValues<platform::KeyCode>.end()) {
        return true;
    }
    const std::vector<std::string> Path = std::move(*AddingKeyTo);
    AddingKeyTo.reset();
    Editor.ShowStatus({});
    ShownTuningRevisions.clear();
    if (Left || *Pressed == platform::KeyCode::Escape) {
        return !Left;
    }
    const auto Row = std::ranges::find(Rows.Sources, Path, &FieldRowSource::Path);
    const core::Json Name(std::string(core::EnumName(*Pressed)));
    if (Row == Rows.Sources.end()) {
        return true;
    }
    const std::string Key = KeyText(*Pressed);
    if (std::ranges::contains(Row->Current.Elements(), Name)) {
        Editor.ShowStatus(Editor.Translate("editor.project_settings.key_already", {{"key", Key}}));
        return true;
    }
    const std::string Others =
        ListKeyUses(Editor.RuntimePtr->GetWorld().TuningToJson(Row->Owner, core::FieldFilter::Saved), Path, Name);
    core::Json Names = Row->Current;
    Names.PushBack(Name);
    Editor.EditTuning(Row->Owner, Path, std::move(Names));
    if (!Others.empty()) {
        Editor.ShowStatus(Editor.Translate("editor.project_settings.key_shared", {{"key", Key}, {"names", Others}}));
    }
    return true;
}

}  // namespace plana::editor
