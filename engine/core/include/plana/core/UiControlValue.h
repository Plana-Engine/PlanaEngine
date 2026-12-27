#pragma once

#include <optional>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::core {

enum class UiTextEdit : u8 {
    Typed,
    Submitted,
    // The player went to another control without Enter.
    Left,
    // Up on the first line of a field and Down on its last. The player goes on typing.
    Above,
    Below,
};

// What the player set a UI control to. Only the field of that kind of control has a value; a button has none.
struct UiControlValue {
    std::optional<bool> Checked;
    std::optional<f32> Slider;
    std::optional<u32> Option;
    std::optional<UiTextEdit> TextEdit;

    // Whether a text field asked and the player is done with it.
    [[nodiscard]] bool EndsTextEdit() const noexcept {
        return TextEdit == UiTextEdit::Submitted || TextEdit == UiTextEdit::Left;
    }

    bool operator==(const UiControlValue&) const = default;

    [[nodiscard]] static const TypeDescriptor& DescribeType();
};

}  // namespace plana::core
