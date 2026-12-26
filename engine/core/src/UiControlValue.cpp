#include "plana/core/UiControlValue.h"

namespace plana::core {

const TypeDescriptor& UiControlValue::DescribeType() {
    static const TypeDescriptor Descriptor =
        TypeBuilder<UiControlValue>("What the player set a UI control to; only the control's own kind has a value")
            .Field("Checked", &UiControlValue::Checked)
            .Describe("Checkbox")
            .Field("Slider", &UiControlValue::Slider)
            .Describe("Slider")
            .Field("Option", &UiControlValue::Option)
            .Describe("Dropdown: index of the chosen option")
            .Field("TextEdit", &UiControlValue::TextEdit)
            .Describe("TextInput: a keystroke, Enter, or another control taking the focus")
            .Build();
    return Descriptor;
}

}  // namespace plana::core
