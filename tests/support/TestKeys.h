#pragma once

#include <initializer_list>
#include <string_view>

#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"

namespace plana::test {

inline void PressKey(
    platform::Platform& Window,
    platform::KeyCode Key,
    std::initializer_list<platform::KeyCode> Held = {}
) {
    platform::InputFrame Frame{};
    for (const platform::KeyCode Modifier : Held) {
        Frame.SetKeyDown(Modifier, true);
    }
    Frame.SetKeyDown(Key, true);
    Frame.RecordKeyEvent(Key, true);
    Window.InjectInput(Frame);
}

// For a text field being edited, with the caret behind Old.
inline void EraseText(platform::Platform& Window, std::string_view Old) {
    for (std::size_t Left = Old.size(); Left > 0u; --Left) {
        Window.InjectTextEditKey(platform::KeyCode::Backspace);
    }
}

}  // namespace plana::test
