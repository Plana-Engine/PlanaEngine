#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Entity.h"

// Yoga keeps its nodes behind this opaque pointer; only UiLayout.cpp includes <yoga/Yoga.h>.
using YGNodeRef = struct YGNode*;
using YGConfigRef = struct YGConfig*;

namespace plana::ui {

// The Yoga node of every UI Node entity, kept between frames so Yoga's layout cache skips unchanged subtrees. A cache
// only: losing it costs one full layout, never a different result (AGENTS.md rule `ecs-state-placement`). ui.layout
// prunes the entries of entities that no longer hold a Node every frame.
class UiLayoutService {
public:
    static constexpr std::string_view ServiceName = "UiLayout";

    UiLayoutService();
    ~UiLayoutService();

    UiLayoutService(const UiLayoutService&) = delete;
    UiLayoutService& operator=(const UiLayoutService&) = delete;

    struct Entry {
        YGNodeRef Node = nullptr;
        // The style last given to Node, and the UiScale factor it was given at.
        NodeComponent Style{};
        f32 StyleFactor = 0.0f;
        // Set by the frame that last saw the entity.
        u64 SeenFrame = 0;
    };

    [[nodiscard]] Entry& Acquire(world::EntityId Entity);
    [[nodiscard]] Entry* Find(world::EntityId Entity) noexcept;
    // Frees the Yoga nodes of entries SeenFrame did not see.
    void Prune(u64 SeenFrame);
    [[nodiscard]] usize GetNodeCount() const noexcept {
        return Entries.size();
    }

private:
    YGConfigRef Config = nullptr;
    std::unordered_map<u64, Entry> Entries;
};

[[nodiscard]] core::Result<void> AddLayoutSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddStackSystems(UiScheduler& Systems);

}  // namespace plana::ui
