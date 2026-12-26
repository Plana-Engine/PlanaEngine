#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

struct EditorProjectSettingsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // Project Settings: the categories (Label, Style the row's panel) and the picked one's fields.
    bool Shown = false;
    std::vector<EditorReportItem> Categories;
    std::vector<EditorFieldItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Project Settings window: what every scene of the game shares, the tunings by category.
class ProjectSettingsPanel {
public:
    explicit ProjectSettingsPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.project_category"_id,
        "editor.project_search"_id,
    };

    void Update();
    // The search field and the categories.
    void RunAction(const ui::UiRequestedAction& Action);
    [[nodiscard]] const FieldRows& GetRows() const noexcept {
        return Rows;
    }
    // Opens or closes the section or group of a header row.
    void FlipSection(const std::string& Name);

    // The input binding row Row takes the next key pressed; a second click on the waiting row gives up.
    void WaitForKey(const FieldRowSource& Row);
    [[nodiscard]] bool IsWaitingForKey() const noexcept {
        return AddingKeyTo.has_value();
    }
    void StopWaitingForKey();
    // Gives the waiting row the key pressed this frame; true while the keys are its own. Left: the person went on to
    // something else.
    [[nodiscard]] bool TakeAddedKey(const platform::InputFrame& Keys, bool Left);

private:
    EditorContext& Editor;
    // Kept until a tuning changes.
    FieldRows Rows;
    // Slots are append-only within a World. A closed section shows no fields and needs no revision.
    std::vector<std::optional<u64>> ShownTuningRevisions;
    FieldSections Sections;
    // The string keys of the listed categories and of the picked one, the search text, and whether the search covers
    // every category, as it does until a category is picked.
    std::vector<std::string_view> ShownCategories;
    std::string_view PickedCategory = "editor.project_category.rendering";
    std::string Search;
    bool SearchesEveryCategory = true;
    // The input binding row (FieldRowSource::Path) that takes the next key pressed.
    std::optional<std::vector<std::string>> AddingKeyTo;
};

}  // namespace plana::editor
