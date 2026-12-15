#pragma once

// The camera every system and the renderer look through this tick and frame, as a World resource
// (World::SetResource). UpdateActiveCamera sets it from SelectActiveCamera before each tick's first stage, and the
// world.select_active_camera system in FrameUpdate before the frame is drawn, so everyone agrees on one camera. Nothing
// else picks a camera.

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
