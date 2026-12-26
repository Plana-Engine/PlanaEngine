#pragma once

// The panel under the Details, Env. Mixer and Project Settings lists that edits one color, curve or gradient with
// the pointer. It works on what the field's row shows (a color, or a list of [life, value] keys) and only says what the
// value should become; the Editor sends that through the same command as any other row's edit.

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ColorModel.h"
#include "FieldRows.h"
#include "ShellPanel.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

class EditorShell;

struct EditorValueResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // The value editor under the rows (ValueEditor): the field, which of its parts show, and their texts. ValueTop is
    // the number at the top of the graph.
    bool Shown = false;
    std::string Title;
    bool HasKeys = false;
    bool HasColor = false;
    bool HasNumber = false;
    bool HasAlpha = false;
    bool CanRemoveKey = false;
    // One key alone is at birth and stays there.
    bool LifeFixed = false;
    std::string KeysHeight = "120px";
    std::string Top;
    std::string Life;
    std::string Number;
    std::string Hex;
    std::string Brightness;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One key of a curve or gradient: a number is held in Value.x.
struct LifeKey {
    f32 Life = 0.0f;
    core::Vec4 Value{0.0f};
};

[[nodiscard]] std::vector<LifeKey> ReadLifeKeys(const core::Json& Keys);

class ValueEditor {
public:
    struct ShownRange {
        f32 Bottom = 0.0f;
        f32 Top = 1.0f;
    };
    [[nodiscard]] static ShownRange RangeOf(std::span<const LifeKey> Keys);
    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.value_close"_id,
        "editor.value_remove_key"_id,
        "editor.value_restore"_id,
        "editor.value_life"_id,
        "editor.value_number"_id,
        "editor.value_hex"_id,
        "editor.value_brightness"_id,
    };

    // Opens on the value of Opened, or closes when it is already open on it.
    void Toggle(const FieldRowSource& Opened);
    void Close();
    [[nodiscard]] bool CanRemoveKey() const noexcept {
        return Keys.size() > 1u;
    }
    // Why the last edit gave another value than asked for, once.
    [[nodiscard]] ValueNotice TakeNotice() {
        return std::exchange(Notice, ValueNotice{});
    }
    [[nodiscard]] const std::optional<FieldRowSource>& TryGetRow() const noexcept {
        return Row;
    }

    // Takes over what the row shows this frame.
    void SetValue(const core::Json& Shown);
    // The shown value the pointer asks for: a press on the panel starts a drag that lasts until the button is let go.
    [[nodiscard]] std::optional<core::Json> FollowPointer(const EditorShell& Shell);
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

    [[nodiscard]] bool HasColor() const;
    [[nodiscard]] bool HasAlpha() const;
    [[nodiscard]] core::Vec4 GetColor() const;
    [[nodiscard]] ShownRange FindRange() const;
    [[nodiscard]] static Part FindHeldPart(const EditorShell& Shell);
    void SelectKey(usize Index);
    [[nodiscard]] std::string NameColor() const;
    // The value with the picked color, or with the selected key at Life and Value.
    [[nodiscard]] std::optional<core::Json> ChangeColor(const PickedColor& Color);
    [[nodiscard]] core::Json WriteLinear(const core::Vec4& Linear) const;
    [[nodiscard]] core::Json MoveKey(f64 Life, core::Json KeyValue) const;
    // Where the graph shows Key's handle, in display pixels.
    [[nodiscard]] core::Vec2 FindHandle(const ui::UiNodeRect& Graph, const LifeKey& Key) const;
    [[nodiscard]] std::optional<core::Json> PressKeys(const EditorShell& Shell, core::Vec2 Pointer);
    [[nodiscard]] std::optional<core::Json> DragKey(const EditorShell& Shell, core::Vec2 Pointer) const;

    std::optional<FieldRowSource> Row;
    core::Json Value;
    // Value's keys; empty while it is a color alone.
    std::vector<LifeKey> Keys;
    usize Selected = 0;
    PickedColor Picked;
    // How the person wrote each color: the stored light alone does not say which hex and brightness made it.
    std::map<std::string, PickedColor, std::less<>> ChosenColors;
    // The color as it was when it was opened.
    std::optional<core::Vec4> Before;
    std::optional<Part> Dragged;
    // Where a key was pressed, until the pointer moved away.
    std::optional<core::Vec2> PressPixels;
    ValueNotice Notice;
    // Where the pointer took the key hold, from the key's middle.
    core::Vec2 GrabOffset{0.0f, 0.0f};
    // The graph does not rescale while a key is dragged.
    std::optional<ShownRange> HeldRange;
};

// Draws the swatches and small curves of the rows' colors and keys. List keeps two lists' drawings apart.
void DrawValuePreviews(std::string_view List, FieldRows& Rows, EditorShell& Shell);

}  // namespace plana::editor
