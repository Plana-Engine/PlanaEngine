#pragma once

#include <initializer_list>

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

}  // namespace plana::test
