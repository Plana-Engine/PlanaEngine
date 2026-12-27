#include "SkeletonDebugDraw.h"

#include <algorithm>
#include <span>

#include "plana/core/Math.h"

namespace plana::gameplay {

namespace {

using JointMatrices = std::span<const core::Mat4>;

[[nodiscard]] core::WorldPosition64 WorldPointOf(
    const world::GlobalTransformComponent& Transform,
    const core::Mat4& JointModel,
    const core::Vec3& LocalOffset = core::Vec3{0.0f}
) {
    return Transform.TransformPoint(core::Vec3{JointModel * core::Vec4{LocalOffset, 1.0f}});
}

void DrawJoints(
    world::DebugDrawBuffer& Debug,
    const world::GlobalTransformComponent& Transform,
    const asset::SkeletonAssetData& Skeleton,
    JointMatrices ModelMatrices
) {
    constexpr core::Vec4 JointColor{0.20f, 0.95f, 1.0f, 1.0f};
    constexpr core::Vec4 BoneColor{0.95f, 0.85f, 0.25f, 1.0f};
    for (usize Joint = 0; Joint < std::min(ModelMatrices.size(), Skeleton.Joints.size()); ++Joint) {
        const core::WorldPosition64 JointWorld = WorldPointOf(Transform, ModelMatrices[Joint]);
        Debug.AddWireSphere(JointWorld, 0.022f, JointColor, 6, false);
        if (const i32 Parent = Skeleton.Joints[Joint].ParentIndex;
            anim::IsValidJointIndex(Parent, ModelMatrices.size())) {
            const core::WorldPosition64 ParentWorld =
                WorldPointOf(Transform, ModelMatrices[static_cast<usize>(Parent)]);
            Debug.AddLine(ParentWorld, JointWorld, BoneColor, false);
        }
    }
}

void DrawSockets(
    world::DebugDrawBuffer& Debug,
    const world::GlobalTransformComponent& Transform,
    const asset::HumanoidAvatarData& Avatar,
    JointMatrices ModelMatrices
) {
    constexpr core::Vec4 SocketColor{1.0f, 0.30f, 0.85f, 1.0f};
    for (const asset::BoneSocketDescription& Socket : Avatar.Sockets) {
        const i32 Joint = Socket.JointIndex >= 0 ? Socket.JointIndex : Avatar.FindJointIndex(Socket.ParentBone);
        if (anim::IsValidJointIndex(Joint, ModelMatrices.size())) {
            const core::WorldPosition64 SocketWorld =
                WorldPointOf(Transform, ModelMatrices[static_cast<usize>(Joint)], Socket.LocalOffset);
            Debug.AddWireSphere(SocketWorld, 0.04f, SocketColor, 8, false);
        }
    }
}

void DrawFootTarget(
    world::DebugDrawBuffer& Debug,
    const world::GlobalTransformComponent& Transform,
    const core::Vec3& TargetModelM,
    const core::Vec3& ModelNormal
) {
    constexpr core::Vec4 TargetColor{0.15f, 1.0f, 0.45f, 1.0f};
    constexpr core::Vec4 NormalColor{0.35f, 1.0f, 0.65f, 1.0f};
    const core::WorldPosition64 TargetWorld = Transform.TransformPoint(TargetModelM);
    const core::WorldPosition64 NormalTip = TargetWorld.Translated(Transform.Rotation * ModelNormal * 0.22f);
    Debug.AddWireSphere(TargetWorld, 0.035f, TargetColor, 8, false);
    Debug.AddLine(TargetWorld, NormalTip, NormalColor, false);
}

}  // namespace

void EmitSkeletonDebugDraw(SkeletonDebugDrawWorld& ActiveWorld) {
    if (!ActiveWorld.GetResource<world::DebugDrawParams>().HumanoidSkeleton) {
        return;
    }
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();
    asset::AssetManager& Assets = ActiveWorld.GetResource<asset::AssetManager>();
    ActiveWorld.Each<world::GlobalTransformComponent, anim::SkinnedMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::SkinnedMeshComponent& Mesh) {
            const JointMatrices ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity);
            if (!world::IsShown(ActiveWorld, Entity) || ModelMatrices.empty()) {
                return;
            }
            const asset::SkeletonLease Lease = Assets.LoadSkeletonSync(Mesh.SkeletonAssetPath.GetPath());
            const asset::SkeletonAssetPtr Skeleton = Assets.TryGetSkeleton(Lease.Get());
            if (Skeleton == nullptr) {
                return;
            }
            DrawJoints(Debug, Transform, *Skeleton, ModelMatrices);
            if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity)) {
                DrawSockets(Debug, Transform, *Avatar, ModelMatrices);
            }
            if (const auto* Feet = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                Feet != nullptr && Feet->Active && Feet->Weight > 1e-3f) {
                DrawFootTarget(Debug, Transform, Feet->LeftFootGroundModelM, Feet->LeftFootModelNormal);
                DrawFootTarget(Debug, Transform, Feet->RightFootGroundModelM, Feet->RightFootModelNormal);
            }
        }
    );
}

}  // namespace plana::gameplay
