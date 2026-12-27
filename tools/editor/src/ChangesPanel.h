#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/agent/UnsavedWork.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

struct EditorChangesResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // Changes: the tab's label with the count, and one row per entity, tuning, material and particle effect not saved
    // yet (Label its name, Value what changed, Third who did). None greys out Save All and Discard All.
    std::string Tab;
    std::vector<EditorReportItem> Rows;
    std::string Note;
    bool None = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Changes page of the bottom panel: what no file has yet, each row saved or discarded on its own, as the person.
class ChangesPanel {
public:
    explicit ChangesPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.changes_save"_id,
        "editor.changes_discard"_id,
        "editor.changes_discard_all"_id,
    };

    // Rewrites the tab's count, and the rows while the page is shown, when the unsaved changes changed.
    void Update(bool Shown);
    void RunAction(const ui::UiRequestedAction& Action);
    // The entity of a row; nothing for a row that is gone.
    [[nodiscard]] std::optional<core::Uuid> FindEntity(const ui::UiRequestedAction& Action) const;

private:
    struct Snapshot {
        u64 SceneGeneration = 0;
        u64 RecordCount = 0;
        u64 FileRevision = 0;
        u64 CommandsRun = 0;
        std::string Language;
        bool operator==(const Snapshot&) const = default;
    };

    enum class RowKind : u8 { Entity, Tuning, Material, ParticleEffect };
    struct Row {
        RowKind Kind = RowKind::Entity;
        core::Uuid Entity{};
        std::string Name;
    };

    [[nodiscard]] Snapshot TakeSnapshot() const;
    [[nodiscard]] core::Result<void> ListEntities(EditorChangesResource& State);
    void ListOthers(EditorChangesResource& State);
    [[nodiscard]] std::string NameWithOthers(const Row& Picked, usize Count) const;
    // Gives the status text.
    [[nodiscard]] core::Result<std::string> SaveRow(const Row& Picked);
    // Gives how many entities it discarded, 0 for a row of another kind.
    [[nodiscard]] core::Result<usize> DiscardRow(const Row& Picked);
    void DiscardAll();

    EditorContext& Editor;
    agent::UnsavedWork Work;
    std::optional<Snapshot> CountedFor;
    std::vector<Row> Rows;
    std::optional<Snapshot> ShownFor;
};

}  // namespace plana::editor
