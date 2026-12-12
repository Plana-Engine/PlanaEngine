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
    // Only world.select_active_camera writes it in a system (AGENTS.md rule `write-owner`).
    using WriteKey = WorldWriteKey;

    // Invalid when the world has no active camera.
    EntityId Entity{};
};

struct ActiveCameraChoice {
    EntityId Entity{};
    // Another IsActive camera has the same highest Order (a scene mistake; the lower entity id was chosen).
    bool Ambiguous = false;
};

// Of the cameras (CameraComponent with a TransformComponent) with IsActive, the one with the highest Order; ties go to
// the lower entity id (Bevy picks by `is_active` and `order` the same way).
[[nodiscard]] ActiveCameraChoice SelectActiveCamera(const World& TargetWorld);

// Sets the ActiveCamera resource to SelectActiveCamera's choice, warning once when a newly chosen camera ties another.
// Returns the chosen camera.
EntityId UpdateActiveCamera(World& TargetWorld);

// The ActiveCamera resource's entity (invalid before the runtime set it or without an active camera), in a World or a
// system view that reads ActiveCamera.
template <typename SourceType>
[[nodiscard]] EntityId ActiveCameraOf(const SourceType& Source) {
    const auto* Active = Source.template TryGetResource<ActiveCamera>();
    return Active != nullptr ? Active->Entity : EntityId{};
}

}  // namespace plana::world
