#pragma once

#include <memory>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/world/Prefab.h"

namespace plana::agent {
class AgentDispatcher;
}

namespace plana::runtime {
class Runtime;
}

namespace plana::devtools {

// The "Content Browser" DevTools window: the prefabs of the engine and the game as tiles. A tile dragged onto the
// 3D viewport spawns that prefab where the view ray hits the world, through the agent's prefab_spawn (DevTools only
// views and picks; agents edit, AGENTS.md rule `devtools-view-agents-edit`).
class ContentBrowserPanel {
public:
    explicit ContentBrowserPanel(runtime::Runtime& InRuntime);
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    void Draw(bool* Open);
    // Call right after the viewport image: accepts a prefab tile dropped on it. ImageMin/ImageSize are the image's
    // screen rectangle.
    void AcceptViewportDrop(f32 ImageMinX, f32 ImageMinY, f32 ImageWidth, f32 ImageHeight);

private:
    void Refresh();
    void SpawnAtViewportPoint(const world::PrefabPath& Prefab, f32 NdcX, f32 NdcY);

    runtime::Runtime* RuntimePtr = nullptr;
    std::unique_ptr<agent::AgentDispatcher> Dispatcher;
    std::vector<world::PrefabPath> Prefabs;
    bool Listed = false;
    // Result of the last spawn, shown under the tiles.
    std::string StatusLine;
};

}  // namespace plana::devtools
