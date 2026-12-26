#pragma once

#include <string_view>

#include "plana/world/World.h"

namespace plana::editor {

// A panel as the Editor shell opens it. Screen is a file of its own whose one top node is put under the node Parent of
// shell.ui.json, after what is there. RegisterResource adds the GameResource that Screen binds to. EditorShell.cpp
// lists every panel, and EditorSessionActions.cpp what answers each action that the screens send.
struct ShellPanel {
    std::string_view Screen;
    std::string_view Parent;
    void (*RegisterResource)(world::World& State) = nullptr;
};

template <typename ResourceType>
void RegisterPanelResource(world::World& State) {
    State.RegisterGameResource<ResourceType>();
}

}  // namespace plana::editor
