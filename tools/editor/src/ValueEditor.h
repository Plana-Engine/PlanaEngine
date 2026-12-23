#pragma once

// The panel under the Details, World Settings and Project Settings lists that edits one color, curve or gradient with
// the pointer. It works on what the field's row shows (a color, or a list of [life, value] keys) and only says what the
// value should become; the Editor sends that through the same command as any other row's edit.

#include <optional>
#include <string_view>
#include <vector>

#include "ColorModel.h"
#include "FieldRows.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::editor {

class EditorShell;

// One key of a curve or gradient: a number is held in Value.x.
struct LifeKey {
    f32 Life = 0.0f;
    core::Vec4 Value{0.0f};
};

[[nodiscard]] std::vector<LifeKey> ReadLifeKeys(const core::Json& Keys);

class ValueEditor {
public:
    // Opens on the value of Opened, or closes when it is already open on it.
    void Toggle(const FieldRowSource& Opened);
    void Close();
    [[nodiscard]] const std::optional<FieldRowSource>& GetRow() const noexcept {
        return Row;
    }

    // Takes over what the row shows this frame.
    void SetValue(const core::Json& Shown);
    // The shown value the pointer asks for: a press on the panel starts a drag that lasts until the button is let go.
    [[nodiscard]] std::optional<core::Json> FollowPointer(const EditorShell& Shell, bool PointerDown);
    // The shown value that Action, one of the panel's fields and buttons, asks for.
    [[nodiscard]] std::optional<core::Json> ReadEdit(const ui::UiRequestedAction& Action);
    // Fills the panel, or hides it when it is closed.
    void Show(EditorShell& Shell) const;

private:
    // The part of the panel a drag holds.
    enum class Part : u8 {
        None,
        Square,
        Hue,
        Alpha,
        Key,
    };
    struct ShownRange {
        f32 Bottom = 0.0f;
        f32 Top = 1.0f;
    };

    [[nodiscard]] bool HasColor() const;
    [[nodiscard]] bool HasAlpha() const;
    [[nodiscard]] core::Vec4 GetColor() const;
    [[nodiscard]] ShownRange FindRange() const;
    [[nodiscard]] std::optional<Part> FindPart(const EditorShell& Shell, core::Vec2 Pointer) const;
    void SelectKey(usize Index);
    // The value with the picked color, or with the selected key at Life and Value.
    [[nodiscard]] std::optional<core::Json> ChangeColor(const PickedColor& Color);
    [[nodiscard]] core::Json MoveKey(f64 Life, core::Json KeyValue) const;
    [[nodiscard]] std::optional<core::Json> PressKeys(const EditorShell& Shell, core::Vec2 Pointer);
    [[nodiscard]] std::optional<core::Json> DragKey(const EditorShell& Shell, core::Vec2 Pointer) const;

    std::optional<FieldRowSource> Row;
    core::Json Value;
    // Value's keys; empty while it is a color alone.
    std::vector<LifeKey> Keys;
    usize Selected = 0;
    PickedColor Picked;
    // The color as it was when it was opened.
    std::optional<core::Vec4> Before;
    Part Dragged = Part::None;
    bool WasDown = false;
    // Where the pointer took the key hold, from the key's middle.
    core::Vec2 GrabOffset{0.0f, 0.0f};
    // The graph does not rescale while a key is dragged.
    std::optional<ShownRange> HeldRange;
};

// Draws the swatches and small curves of the rows' colors and keys. List keeps two lists' drawings apart.
void DrawValuePreviews(std::string_view List, FieldRows& Rows, EditorShell& Shell);

}  // namespace plana::editor
