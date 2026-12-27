#pragma once

#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

struct EditorEnvironmentMixerResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<EditorFieldItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Env. Mixer page: the light, fog and toon look that the open scene saves.
class EnvironmentMixerPanel {
public:
    explicit EnvironmentMixerPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();

    // Rewrites the rows that match Search while the page is shown.
    void Update(std::string_view Search, const FieldSections& Sections);
    [[nodiscard]] const FieldRows& GetRows() const noexcept {
        return Rows;
    }

private:
    // One section per look component of the scene's sun and sky, or a button that adds the missing one.
    void AddLookRows(const FieldSections& Sections);

    EditorContext& Editor;
    FieldRows Rows;
};

}  // namespace plana::editor
