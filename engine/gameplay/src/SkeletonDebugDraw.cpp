#include "SkeletonDebugDraw.h"

#include <algorithm>
#include <utility>

#include "plana/core/Math.h"

namespace plana::gameplay {

void EmitSkeletonDebugDraw(SkeletonDebugDrawWorld& ActiveWorld) {
    if (!ActiveWorld.GetResource<world::DebugDrawParams>().HumanoidSkeleton) {
        return;
    }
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
            const asset::SkeletonLease SkeletonLease =
                Assets.LoadSkeletonSync(SkeletonComponent.SkeletonAssetPath.GetPath());
            const asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(SkeletonLease.Get());
            if (SkeletonPtr == nullptr) {
                return;
            }
            for (usize JIndex = 0; JIndex < std::min(ModelMatrices.size(), SkeletonPtr->Joints.size()); ++JIndex) {
                const core::Mat4& JMat = ModelMatrices[JIndex];
                const core::WorldPosition64 JointWorld =
                    Transform.TransformPoint(core::Vec3{JMat[3].x, JMat[3].y, JMat[3].z});
                Debug.AddWireSphere(JointWorld, 0.022f, core::Vec4{0.20f, 0.95f, 1.0f, 1.0f}, 6, false, 1);
                const i32 ParentIndex = SkeletonPtr->Joints[JIndex].ParentIndex;
                if (ParentIndex >= 0 && std::cmp_less(ParentIndex, ModelMatrices.size())) {
                    const core::Mat4& PMat = ModelMatrices[static_cast<usize>(ParentIndex)];
                    const core::WorldPosition64 ParentWorld =
                        Transform.TransformPoint(core::Vec3{PMat[3].x, PMat[3].y, PMat[3].z});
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
                        const core::WorldPosition64 SocketWorld =
                            Transform.TransformPoint(core::Vec3{SocketModel.x, SocketModel.y, SocketModel.z});
                        Debug.AddWireSphere(SocketWorld, 0.04f, core::Vec4{1.0f, 0.30f, 0.85f, 1.0f}, 8, false, 1);
                    }
                }
            }

            if (const auto* FootComponent = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                FootComponent != nullptr && FootComponent->Active && FootComponent->Weight > 1e-3f) {
                const auto DrawFootTarget = [&](const core::Vec3& TargetModel, const core::Vec3& NormalModel) {
                    const core::WorldPosition64 TargetWorld = Transform.TransformPoint(TargetModel);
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
                DrawFootTarget(FootComponent->LeftFootTargetModelM, FootComponent->LeftFootModelNormal);
                DrawFootTarget(FootComponent->RightFootTargetModelM, FootComponent->RightFootModelNormal);
            }
        }
    );
}

}  // namespace plana::gameplay
