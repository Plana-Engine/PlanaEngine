#pragma once

#include <initializer_list>

#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"

namespace plana::test {

// The next frame's input: Key pressed with the Held keys (Ctrl, Shift, Alt) down, as a person types a shortcut.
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

}  // namespace plana::test
