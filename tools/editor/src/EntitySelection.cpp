#include "EntitySelection.h"

#include <algorithm>
#include <utility>

#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

SelectionChange ReadSelectionChange(const platform::InputFrame& Input) noexcept {
    if (Input.IsKeyDown(platform::KeyCode::LeftControl) || Input.IsKeyDown(platform::KeyCode::RightControl)) {
        return SelectionChange::Toggle;
    }
    const bool Shift = Input.IsKeyDown(platform::KeyCode::LeftShift) || Input.IsKeyDown(platform::KeyCode::RightShift);
    return Shift ? SelectionChange::Extend : SelectionChange::Replace;
}

void EntitySelection::Set(world::EntityId Entity) {
    Entities.clear();
    Add(Entity);
}

void EntitySelection::Add(world::EntityId Entity) {
    std::erase(Entities, Entity);
    if (Entity.IsValid()) {
        Entities.push_back(Entity);
        Anchor = Entity;
        ++PickCount;
    }
}

void EntitySelection::Toggle(world::EntityId Entity) {
    if (std::erase(Entities, Entity) == 0u) {
        Add(Entity);
    }
    Anchor = Entity;
}

void EntitySelection::SetRange(std::vector<world::EntityId> Range) {
    Entities = std::move(Range);
    ++PickCount;
}

void EntitySelection::ForgetDead(const world::World& World) {
    std::erase_if(Entities, [&World](world::EntityId Entity) {
        return !World.IsAlive(Entity);
    });
}

bool EntitySelection::Contains(world::EntityId Entity) const noexcept {
    return std::ranges::contains(Entities, Entity);
}

std::vector<world::EntityId> EntitySelection::ListTopmost(const world::World& World) const {
    std::vector<world::EntityId> Topmost;
    for (const world::EntityId Entity : Entities) {
        const bool Carried = std::ranges::any_of(Entities, [&](world::EntityId Other) {
            return Other != Entity && IsUnder(World, Entity, Other);
        });
        if (World.IsAlive(Entity) && !Carried) {
            Topmost.push_back(Entity);
        }
    }
    return Topmost;
}

world::EntityId ParentOf(const world::World& World, world::EntityId Entity) {
    const auto* ChildOf = World.TryGet<world::ChildOfComponent>(Entity);
    return ChildOf != nullptr ? World.Resolve(ChildOf->Parent) : world::EntityId{};
}

bool IsUnder(const world::World& World, world::EntityId Entity, world::EntityId Ancestor) {
    for (u32 Depth = 0; Depth <= world::World::MaxTransformParentDepth && World.IsAlive(Entity); ++Depth) {
        if (Entity == Ancestor) {
            return true;
        }
        Entity = ParentOf(World, Entity);
    }
    return false;
}

}  // namespace plana::editor
