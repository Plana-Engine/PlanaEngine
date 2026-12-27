#include "PlayerStartDebugDraw.h"

#include "plana/world/World.h"

namespace plana::gameplay {

void EmitPlayerStartDebugDraw(PlayerStartDebugDrawWorld& World) {
    if (!World.GetResource<world::DebugDrawParams>().PlayerStarts ||
        World.GetResource<world::FrameTime>().SceneStarted) {
        return;
    }
    const physics::CharacterControllerComponent Shape{};
    const f32 Radius = Shape.CapsuleRadiusM;
    const f32 CylinderHalfHeight = Shape.StandingCylinderHalfHeightM;
    const core::Vec4 Color{0.35f, 0.55f, 1.0f, 1.0f};
    world::DebugDrawBuffer& Debug = World.GetResource<world::DebugDrawBuffer>();
    World.Each<PlayerStartComponent, world::TransformComponent>([&](world::EntityId,
                                                                    const PlayerStartComponent&,
                                                                    const world::TransformComponent& Start) {
        const core::WorldPosition64 Center = Start.Position.Translated(core::Axis::Up * (Radius + CylinderHalfHeight));
        // Up close, or from inside, the lines only cross the view (a player's camera often stands at a start).
        constexpr f32 MinViewDistanceRatio = 2.0f;
        const f32 ViewDistanceM = glm::length(Center.ToCameraRelative(Debug.GetViewOrigin()));
        if (ViewDistanceM < MinViewDistanceRatio * (Radius + CylinderHalfHeight)) {
            return;
        }
        const core::Vec3 Forward = Start.GetForward();
        Debug.AddWireCapsule(Center, Radius, CylinderHalfHeight, Start.Rotation, Color);
        const core::WorldPosition64 Front = Center.Translated(Forward * Radius);
        Debug.AddArrow(Front, Front.Translated(Forward * 0.65f), 0.25f, Color);
    });
}

}  // namespace plana::gameplay
