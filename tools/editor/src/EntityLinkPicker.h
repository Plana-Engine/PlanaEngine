#pragma once

#include <string>
#include <vector>

#include "FieldRows.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/World.h"

namespace plana::editor {

struct DialogChoice;
struct EditorContext;

// Shows the linked entity's name in the rows (from First on) of entity links, or that it is gone.
void ShowEntityLinks(const EditorContext& Editor, FieldRows& Rows, usize First);

// Links a component's field, in every entity being edited, to an entity the person picks, from a list (the Pick Entity
// dialog) or by clicking it in the 3D view.
class EntityLinkPicker {
public:
    explicit EntityLinkPicker(EditorContext& InEditor)
        : Editor(InEditor) {}

    // The field the next pick is for, one row for each edited entity.
    void SetField(const std::vector<FieldRowSource>& Rows);
    [[nodiscard]] const std::string& GetFieldLabel() const noexcept {
        return Field.Label;
    }
    [[nodiscard]] bool IsLinked() const noexcept {
        return Field.Linked;
    }

    // The entities a scene can save a link to.
    [[nodiscard]] std::vector<DialogChoice> ListChoices();
    void Link(world::EntityId Target);
    void Unlink();

    // While it waits, the next click on an entity in the 3D view links it.
    void WaitForClick() noexcept {
        WaitsForClick = true;
    }
    void StopWaiting() noexcept {
        WaitsForClick = false;
    }
    [[nodiscard]] bool IsWaitingForClick() const noexcept {
        return WaitsForClick;
    }

private:
    struct LinkField {
        std::vector<core::Uuid> Entities;
        std::string Component;
        std::string Key;
        std::string Label;
        bool Linked = false;
    };

    void Write(core::Json Target);

    EditorContext& Editor;
    LinkField Field;
    bool WaitsForClick = false;
};

}  // namespace plana::editor
