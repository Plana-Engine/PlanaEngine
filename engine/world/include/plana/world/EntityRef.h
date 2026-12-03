#pragma once

#include <nlohmann/json.hpp>
#include <string>

#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

// A component's link to another entity (AGENTS.md rule `ecs-state-placement`). Id is the identity that scenes save and
// agents read; Entity is a runtime cache that World::Resolve refreshes from Id whenever it is stale (destroyed entity,
// reloaded scene, recycled slot), so code never trusts a bare EntityId across ticks.
struct EntityRef {
    core::Uuid Id{};
    EntityId Entity{};

    [[nodiscard]] bool IsSet() const noexcept {
        return Id.IsValid();
    }

    void Reset() noexcept {
        Id = core::Uuid{};
        Entity = EntityId{};
    }
};

}  // namespace plana::world

namespace plana::core {

// Reflected as the linked entity's Uuid string; reading a new Uuid drops the stale cache.
template <>
struct FieldCodec<world::EntityRef> {
    static constexpr FieldKind Kind = FieldKind::Uuid;

    [[nodiscard]] static nlohmann::json ToJson(const world::EntityRef& Value) {
        return FieldCodec<Uuid>::ToJson(Value.Id);
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, world::EntityRef& OutValue, std::string& OutError) {
        Uuid Parsed{};
        if (!FieldCodec<Uuid>::FromJson(Json, Parsed, OutError)) {
            return false;
        }
        if (Parsed != OutValue.Id) {
            OutValue.Id = Parsed;
            OutValue.Entity = world::EntityId{};
        }
        return true;
    }
};

}  // namespace plana::core
