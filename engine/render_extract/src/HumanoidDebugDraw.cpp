#include "HumanoidDebugDraw.h"

#include <algorithm>
#include <utility>

#include "plana/core/Math.h"

namespace plana::render_extract {

void EmitHumanoidSkeletonDebugDraw(HumanoidSkeletonDebugDrawWorld ActiveWorld) {
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();
    asset::AssetManager& Assets = ActiveWorld.GetResource<asset::AssetManager>();
    ActiveWorld.Each<world::GlobalTransformComponent, anim::SkinnedMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::SkinnedMeshComponent& SkeletonComponent) {
            if (!world::IsShown(ActiveWorld, Entity)) {
                return;
            }
            const auto ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity);
            if (ModelMatrices.empty()) {
                return;
            }
            const asset::SkeletonLease SkeletonLease = Assets.LoadSkeletonSync(SkeletonComponent.SkeletonAssetPath);
            const asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(SkeletonLease);
            if (SkeletonPtr == nullptr) {
                return;
            }
            for (usize JIndex = 0; JIndex < std::min(ModelMatrices.size(), SkeletonPtr->Joints.size()); ++JIndex) {
                const core::Mat4& JMat = ModelMatrices[JIndex];
                const core::Vec3 LocalPosition = core::Vec3{JMat[3].x, JMat[3].y, JMat[3].z} * Transform.Scale;
                const core::WorldPosition64 JointWorld =
                    Transform.Position.Translated(Transform.Rotation * LocalPosition);
                Debug.AddWireSphere(JointWorld, 0.022f, core::Vec4{0.20f, 0.95f, 1.0f, 1.0f}, 6, false, 1);
                const i32 ParentIndex = SkeletonPtr->Joints[JIndex].ParentIndex;
                if (ParentIndex >= 0 && std::cmp_less(ParentIndex, ModelMatrices.size())) {
                    const core::Mat4& PMat = ModelMatrices[static_cast<usize>(ParentIndex)];
                    const core::Vec3 ParentLocalPosition =
                        core::Vec3{PMat[3].x, PMat[3].y, PMat[3].z} * Transform.Scale;
                    const core::WorldPosition64 ParentWorld =
                        Transform.Position.Translated(Transform.Rotation * ParentLocalPosition);
                    Debug.AddLine(ParentWorld, JointWorld, core::Vec4{0.95f, 0.85f, 0.25f, 1.0f}, false, 1);
                }
            }

            if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity)) {
                for (const asset::BoneSocketDescription& Socket : Avatar->Sockets) {
                    const i32 SocketJoint =
                        (Socket.JointIndex >= 0) ? Socket.JointIndex : Avatar->FindJointIndex(Socket.ParentBone);
                    if (SocketJoint >= 0 && std::cmp_less(SocketJoint, ModelMatrices.size())) {
                        const core::Mat4& BMat = ModelMatrices[static_cast<usize>(SocketJoint)];
                        const core::Vec4 SocketModel = BMat * core::Vec4{Socket.LocalOffset, 1.0f};
                        const core::WorldPosition64 SocketWorld = Transform.Position.Translated(
                            Transform.Rotation *
                            (core::Vec3{SocketModel.x, SocketModel.y, SocketModel.z} * Transform.Scale)
                        );
                        Debug.AddWireSphere(SocketWorld, 0.04f, core::Vec4{1.0f, 0.30f, 0.85f, 1.0f}, 8, false, 1);
                    }
                }
            }

            // Also visualize active Foot Placement IK targets & ground normals!
            if (const auto* FootComponent = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                FootComponent != nullptr && FootComponent->Active && FootComponent->Weight > 1e-3f) {
                const auto DrawFootTarget = [&](const core::Vec3& TargetModel, const core::Vec3& NormalModel) {
                    const core::WorldPosition64 TargetWorld =
                        Transform.Position.Translated(Transform.Rotation * (TargetModel * Transform.Scale));
                    const core::Vec3 WorldNormal = Transform.Rotation * NormalModel;
                    Debug.AddWireSphere(TargetWorld, 0.035f, core::Vec4{0.15f, 1.0f, 0.45f, 1.0f}, 8, false, 1);
                    Debug.AddLine(
                        TargetWorld,
                        TargetWorld.Translated(WorldNormal * 0.22f),
                        core::Vec4{0.35f, 1.0f, 0.65f, 1.0f},
                        false,
                        1
                    );
                };
                DrawFootTarget(FootComponent->LeftFootTargetModel, FootComponent->LeftFootNormalModel);
                DrawFootTarget(FootComponent->RightFootTargetModel, FootComponent->RightFootNormalModel);
            }
        }
    );
}

void EmitLocomotionDebugDraw(LocomotionDebugDrawWorld ActiveWorld) {
    // Lines float this far above the capsule's base so the floor does not hide them; the arrow is this long at a full
    // stick, its head this long.
    constexpr f64 AboveFloorM = 0.03;
    constexpr f32 InputArrowM = 1.0f;
    constexpr f32 ArrowHeadM = 0.15f;
    constexpr f32 DotRadiusM = 0.05f;
    const core::Vec4 InputColor{0.25f, 0.55f, 1.0f, 1.0f};
    const core::Vec4 PredictedColor{0.25f, 0.95f, 0.35f, 1.0f};
    const core::Vec4 PlayingColor{1.0f, 0.6f, 0.15f, 1.0f};
    const core::Vec4 BodyColor{1.0f, 1.0f, 1.0f, 1.0f};
    const core::Vec4 PinnedColor{1.0f, 0.2f, 0.2f, 1.0f};
    const core::Vec4 TargetColor{1.0f, 0.95f, 0.2f, 1.0f};
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();
    ActiveWorld.Each<world::GlobalTransformComponent, anim::AnimatorRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::AnimatorRuntimeComponent& Run) {
            if (!world::IsShown(ActiveWorld, Entity)) {
                return;
            }
            const f64 FloorY = Transform.Position.Y + AboveFloorM;
            const auto OnFloor = [FloorY](core::Vec2 PointM) {
                return core::WorldPosition64{PointM.x, FloorY, PointM.y};
            };
            const core::Vec2 CapsuleM{
                static_cast<f32>(Transform.Position.X),
                static_cast<f32>(Transform.Position.Z),
            };
            if (const auto* MoveIntent = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity);
                MoveIntent != nullptr && glm::length(MoveIntent->MoveInput) > 1e-3f) {
                const f32 ReferenceYaw = MoveIntent->ReferenceYawRad.Value;
                const core::Vec3 Intent = core::YawRight(ReferenceYaw) * MoveIntent->MoveInput.x +
                    core::YawForward(ReferenceYaw) * MoveIntent->MoveInput.y;
                const core::Vec2 TipM = CapsuleM + core::Vec2{Intent.x, Intent.z} * InputArrowM;
                Debug.AddLine(OnFloor(CapsuleM), OnFloor(TipM), InputColor, false);
                const core::Vec2 Back = -glm::normalize(core::Vec2{Intent.x, Intent.z}) * ArrowHeadM;
                const core::Vec2 Side{-Back.y * 0.5f, Back.x * 0.5f};
                Debug.AddLine(OnFloor(TipM), OnFloor(TipM + Back + Side), InputColor, false);
                Debug.AddLine(OnFloor(TipM), OnFloor(TipM + Back - Side), InputColor, false);
            }
            const anim::MotionMatchingState& Motion = Run.MotionMatching;
            if (Run.Trajectory.Predicted && Motion.Active) {
                const core::Vec2 ShownM = Motion.HasRootFollow ? CapsuleM + Motion.RootOffsetM : CapsuleM;
                core::Vec2 PredictedFrom = CapsuleM;
                core::Vec2 PlayingFrom = ShownM;
                for (usize Point = 0; Point < anim::MotionTrajectoryTimesSec.size(); ++Point) {
                    Debug.AddLine(
                        OnFloor(PredictedFrom),
                        OnFloor(Motion.PredictedPathWorldM[Point]),
                        PredictedColor,
                        false
                    );
                    Debug.AddLine(OnFloor(PlayingFrom), OnFloor(Motion.PlayingPathWorldM[Point]), PlayingColor, false);
                    PredictedFrom = Motion.PredictedPathWorldM[Point];
                    PlayingFrom = Motion.PlayingPathWorldM[Point];
                }
                Debug.AddLine(OnFloor(CapsuleM), OnFloor(ShownM), BodyColor, false);
            }
            for (const anim::FootLockFootState* Foot : {&Run.Locomotion.LeftFoot, &Run.Locomotion.RightFoot}) {
                if (Foot->Locked) {
                    Debug.AddWireSphere(Foot->LockWorld, DotRadiusM, PinnedColor, 8, false);
                }
            }
            if (const auto* Feet = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                Feet != nullptr && Feet->Active && Feet->Weight > 0.0f) {
                for (const core::Vec3& TargetModel : {Feet->LeftFootTargetModel, Feet->RightFootTargetModel}) {
                    const core::WorldPosition64 TargetWorld =
                        Transform.Position.Translated(Transform.Rotation * (TargetModel * Transform.Scale));
                    Debug.AddWireSphere(TargetWorld, DotRadiusM * 0.6f, TargetColor, 6, false);
                }
            }
        }
    );
}

}  // namespace plana::render_extract
