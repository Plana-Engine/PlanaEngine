#pragma once

#include <optional>

#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::world {

// The one DirectionalLight that is drawn: of the shown ones, the one with the lowest uuid. Entity ids change when a
// scene is loaded again; uuids do not.
template <typename SourceType>
[[nodiscard]] EntityId FindDrawnSun(const SourceType& Source) {
    EntityId Sun{};
    std::optional<core::Uuid> SunId;
    Source.template Each<GlobalTransformComponent, GlobalVisibilityComponent, DirectionalLightComponent>(
        [&](EntityId Entity,
            const GlobalTransformComponent&,
            const GlobalVisibilityComponent& Visibility,
            const DirectionalLightComponent&) {
            const core::Uuid Id = Source.GetUuid(Entity);
            if (Visibility.Visible && (!SunId.has_value() || Id < *SunId)) {
                Sun = Entity;
                SunId = Id;
            }
        }
    );
    return Sun;
}

}  // namespace plana::world
