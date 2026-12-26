#pragma once

#include <span>
#include <vector>

#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::platform {
struct InputFrame;
}

namespace plana::world {
class World;
}

namespace plana::editor {

// What a click does to the selection: Ctrl toggles the clicked entity, Shift adds it (in the Outliner, selects every
// row from the last one clicked without Shift).
enum class SelectionChange : u8 { Replace, Toggle, Extend };

[[nodiscard]] SelectionChange ReadSelectionChange(const platform::InputFrame& Input) noexcept;

// The selected entities, oldest first. The newest is the active one: Details shows it and the gizmo stands on it.
class EntitySelection {
public:
    void Clear() noexcept {
        Entities.clear();
        Anchor = {};
    }
    // Selects only this entity; an invalid one clears the selection.
    void Set(world::EntityId Entity);
    // Selects it too, as the active one.
    void Add(world::EntityId Entity);
    // Adds the entity, or takes a selected one out.
    void Toggle(world::EntityId Entity);
    // Selects exactly these, the last as the active one; the anchor stays for the next range.
    void SetRange(std::vector<world::EntityId> Range);
    void ForgetDead(const world::World& World);

    [[nodiscard]] bool Contains(world::EntityId Entity) const noexcept;
    // Where a range begins: the entity last picked by itself.
    [[nodiscard]] world::EntityId GetAnchor() const noexcept {
        return Anchor;
    }
    // Goes up when an entity is picked, not when one is left out or dies.
    [[nodiscard]] u64 GetPickCount() const noexcept {
        return PickCount;
    }
    // Invalid while nothing is selected.
    [[nodiscard]] world::EntityId GetActive() const noexcept {
        return Entities.empty() ? world::EntityId{} : Entities.back();
    }
    [[nodiscard]] std::span<const world::EntityId> GetAll() const noexcept {
        return Entities;
    }
    // Without the entities under another selected one: moving, copying or deleting that one takes them along.
    [[nodiscard]] std::vector<world::EntityId> ListTopmost(const world::World& World) const;

private:
    std::vector<world::EntityId> Entities;
    world::EntityId Anchor{};
    u64 PickCount = 0;
};

// The entity it is attached to; invalid for one attached to nothing.
[[nodiscard]] world::EntityId ParentOf(const world::World& World, world::EntityId Entity);

// Whether Entity is Ancestor or under it.
[[nodiscard]] bool IsUnder(const world::World& World, world::EntityId Entity, world::EntityId Ancestor);

}  // namespace plana::editor
