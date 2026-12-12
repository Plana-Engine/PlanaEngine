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
    const f32 CylinderHeight = 2.0f * Shape.StandingCapsuleHalfHeightM;
    const core::Vec4 Color{0.35f, 0.55f, 1.0f, 1.0f};
    world::DebugDrawBuffer& Debug = World.GetResource<world::DebugDrawBuffer>();
    World.Each<PlayerStartComponent, world::TransformComponent>(
        [&](world::EntityId /*Start*/, const PlayerStartComponent& /*Marker*/, const world::TransformComponent& Start) {
            const core::Vec3 Forward = Start.GetForward();
            const core::Vec3 Right = Start.GetRight();
            const core::WorldPosition64 Bottom = Start.Position.Translated(core::Axis::Up * Radius);
            const core::WorldPosition64 Top = Bottom.Translated(core::Axis::Up * CylinderHeight);
            Debug.AddWireSphere(Bottom, Radius, Color, 16);
            Debug.AddWireSphere(Top, Radius, Color, 16);
            for (const core::Vec3& Side : {Forward, -Forward, Right, -Right}) {
                Debug.AddLine(Bottom.Translated(Side * Radius), Top.Translated(Side * Radius), Color);
            }
            const f32 ArrowLength = 2.0f * Radius + 0.3f;
            const f32 HeadLength = 0.2f;
            const core::WorldPosition64 Middle = Bottom.Translated(core::Axis::Up * (0.5f * CylinderHeight));
            const core::WorldPosition64 Tip = Middle.Translated(Forward * ArrowLength);
            Debug.AddLine(Middle, Tip, Color);
            Debug.AddLine(Tip, Tip.Translated((Right - Forward) * HeadLength), Color);
            Debug.AddLine(Tip, Tip.Translated((-Right - Forward) * HeadLength), Color);
        }
    );
}

}  // namespace plana::gameplay
