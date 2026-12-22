#pragma once

#include <string_view>

#include "plana/world/Entity.h"

namespace plana::world {

class World;
struct WorldWriteKey;

struct ActiveCamera {
    static constexpr std::string_view ResourceName = "ActiveCamera";
    using WriteKey = WorldWriteKey;

    EntityId Entity{};
};

struct ActiveCameraChoice {
    EntityId Entity{};
    bool Ambiguous = false;
};

[[nodiscard]] ActiveCameraChoice SelectActiveCamera(const World& TargetWorld);

EntityId UpdateActiveCamera(World& TargetWorld);

template <typename SourceType>
[[nodiscard]] EntityId ActiveCameraOf(const SourceType& Source) {
    const auto* Active = Source.template TryGetResource<ActiveCamera>();
    return Active != nullptr ? Active->Entity : EntityId{};
}

}  // namespace plana::world
