#include "LocomotionDebugDraw.h"

#include "plana/core/Math.h"

namespace plana::gameplay {

namespace {

constexpr f32 DotRadiusM = 0.05f;

struct FloorPlane {
    f64 Y = 0.0;

    [[nodiscard]] core::WorldPosition64 At(core::DVec2 PointM) const noexcept {
        return core::WorldPosition64{PointM.x, Y, PointM.y};
    }
};

void DrawMoveInput(
    world::DebugDrawBuffer& Debug,
    const FloorPlane& Floor,
    core::DVec2 CapsuleM,
    const physics::CharacterMoveInputComponent& MoveIntent
) {
    if (glm::length(MoveIntent.MoveInput) <= 1e-3f) {
        return;
    }
    constexpr f32 HeadM = 0.15f;
    constexpr core::Vec4 Color{0.25f, 0.55f, 1.0f, 1.0f};
    const core::Vec3 WorldInput = MoveIntent.WorldMoveInput();
    const core::Vec2 InputXz{WorldInput.x, WorldInput.z};
    const core::DVec2 TipM = CapsuleM + core::DVec2{InputXz};
    const core::DVec2 BackM{-glm::normalize(InputXz) * HeadM};
    const core::DVec2 SideM{-BackM.y * 0.5, BackM.x * 0.5};
    Debug.AddLine(Floor.At(CapsuleM), Floor.At(TipM), Color, false);
    Debug.AddLine(Floor.At(TipM), Floor.At(TipM + BackM + SideM), Color, false);
    Debug.AddLine(Floor.At(TipM), Floor.At(TipM + BackM - SideM), Color, false);
}

void DrawMotionPaths(
    world::DebugDrawBuffer& Debug,
    const FloorPlane& Floor,
    core::DVec2 CapsuleM,
    const anim::MotionMatchingState& Motion
) {
    constexpr core::Vec4 PredictedColor{0.25f, 0.95f, 0.35f, 1.0f};
    constexpr core::Vec4 PlayingColor{1.0f, 0.6f, 0.15f, 1.0f};
    constexpr core::Vec4 BodyColor{1.0f, 1.0f, 1.0f, 1.0f};
    const core::DVec2 ShownM = Motion.HasRootFollow ? CapsuleM + core::DVec2{Motion.RootOffsetM} : CapsuleM;
    const auto DrawPath = [&](core::DVec2 FromM, const auto& PointsM, const core::Vec4& Color) {
        for (const core::DVec2& PointM : PointsM) {
            Debug.AddLine(Floor.At(FromM), Floor.At(PointM), Color, false);
            FromM = PointM;
        }
    };
    DrawPath(CapsuleM, Motion.PredictedPathWorldM, PredictedColor);
    DrawPath(ShownM, Motion.PlayingPathWorldM, PlayingColor);
    Debug.AddLine(Floor.At(CapsuleM), Floor.At(ShownM), BodyColor, false);
}

void DrawFeet(
    world::DebugDrawBuffer& Debug,
    const world::GlobalTransformComponent& Transform,
    const anim::LocomotionAdjustmentState& Locomotion,
    const anim::FootPlacementRuntimeComponent* Placement
) {
    constexpr core::Vec4 PinnedColor{1.0f, 0.2f, 0.2f, 1.0f};
    constexpr core::Vec4 TargetColor{1.0f, 0.95f, 0.2f, 1.0f};
    for (const anim::FootLockFootState* Foot : {&Locomotion.LeftFoot, &Locomotion.RightFoot}) {
        if (Foot->Locked) {
            const core::DVec3 FromEntity = Foot->LockWorld.OffsetFrom(Locomotion.PreviousEntityWorld);
            Debug.AddWireSphere(Transform.Position.Translated(FromEntity), DotRadiusM, PinnedColor, 8, false);
        }
    }
    if (Placement == nullptr || !Placement->Active || Placement->Weight <= 0.0f) {
        return;
    }
    for (const core::Vec3& TargetModelM : {Placement->LeftFootTargetModelM, Placement->RightFootTargetModelM}) {
        Debug.AddWireSphere(Transform.TransformPoint(TargetModelM), DotRadiusM * 0.6f, TargetColor, 6, false);
    }
}

}  // namespace

void EmitLocomotionDebugDraw(LocomotionDebugDrawWorld& ActiveWorld) {
    if (!ActiveWorld.GetResource<world::DebugDrawParams>().Locomotion) {
        return;
    }
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();
    ActiveWorld.Each<world::GlobalTransformComponent, anim::AnimatorRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::AnimatorRuntimeComponent& Run) {
            if (!world::IsShown(ActiveWorld, Entity)) {
                return;
            }
            constexpr f64 AboveFloorM = 0.03;
            const FloorPlane Floor{.Y = Transform.Position.Y + AboveFloorM};
            const core::DVec2 CapsuleM{Transform.Position.X, Transform.Position.Z};
            if (const auto* MoveIntent = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity)) {
                DrawMoveInput(Debug, Floor, CapsuleM, *MoveIntent);
            }
            if (Run.Trajectory.Predicted && Run.MotionMatching.Active) {
                DrawMotionPaths(Debug, Floor, CapsuleM, Run.MotionMatching);
            }
            DrawFeet(Debug, Transform, Run.Locomotion, ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity));
        }
    );
}

}  // namespace plana::gameplay
