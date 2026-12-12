#include "PlayerStartDebugDraw.h"

#include "plana/world/World.h"

namespace plana::gameplay {

void EmitPlayerStartDebugDraw(PlayerStartDebugDrawWorld& World) {
    if (!World.GetResource<world::DebugDrawParams>().PlayerStarts) {
        return;
    }
    const physics::CharacterTuningStore& CharacterTuning =
        World.GetResource<physics::PhysicsWorld>().GetCharacterTuning();
    const physics::CharacterTuningParams& Shape = CharacterTuning.GetProfile(CharacterTuning.GetDefaultProfileName());
    const f32 Radius = Shape.CapsuleRadiusM;
    const f32 CylinderHalfHeight = Shape.StandingCapsuleHalfHeightM;
    const core::Vec4 Color{0.35f, 0.55f, 1.0f, 1.0f};
    world::DebugDrawBuffer& Debug = World.GetResource<world::DebugDrawBuffer>();
    World.Each<PlayerStartComponent, world::TransformComponent>([&](world::EntityId /*Start*/,
                                                                    const PlayerStartComponent& /*Marker*/,
                                                                    const world::TransformComponent& Start) {
        const core::WorldPosition64 Center = Start.Position.Translated(core::Axis::Up * (Radius + CylinderHalfHeight));
        const core::Vec3 Forward = Start.GetForward();
        Debug.AddWireCapsule(Center, Radius, CylinderHalfHeight, Start.Rotation, Color);
        // From the capsule's front, so the arrow does not cross the capsule.
        const core::WorldPosition64 Front = Center.Translated(Forward * Radius);
        Debug.AddArrow(Front, Front.Translated(Forward * 0.65f), 0.25f, Color);
    });
}

}  // namespace plana::gameplay
