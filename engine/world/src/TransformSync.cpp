#include "TransformSync.h"

#include <algorithm>
#include <vector>

#include "plana/core/Profiler.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

enum class VisitState : u8 {
    Unvisited,
    Visiting,
    Resolved,
};

GlobalTransformComponent ComposeChild(
    const GlobalTransformComponent& Parent,
    const TransformComponent& Local,
    const BoneSocketRuntimeComponent* Socket
) {
    core::Vec3 LocalOffset{Local.Position.OffsetFrom(core::WorldPosition64{})};
    core::Quat LocalRotation = Local.Rotation;
    core::Vec3 LocalScale = Local.Scale;
    if (Socket != nullptr && Socket->Found) {
        LocalOffset = Socket->OffsetM + Socket->Rotation * (Socket->Scale * LocalOffset);
        LocalRotation = glm::normalize(Socket->Rotation * LocalRotation);
        LocalScale = Socket->Scale * LocalScale;
    }
    return GlobalTransformComponent{
        .Position = Parent.TransformPoint(LocalOffset),
        .Rotation = glm::normalize(Parent.Rotation * LocalRotation),
        .Scale = Parent.Scale * LocalScale,
        .TeleportSerial = Parent.TeleportSerial + Local.TeleportSerial,
    };
}

GlobalTransformComponent RootTransform(const TransformComponent& Local) {
    return {
        .Position = Local.Position,
        .Rotation = Local.Rotation,
        .Scale = Local.Scale,
        .TeleportSerial = Local.TeleportSerial
    };
}

void UpdateGlobal(
    GlobalTransformComponent& Global,
    GlobalVisibilityComponent& VisibilityResult,
    const GlobalTransformComponent& Result,
    bool Visible
) {
    if (Global.Position != Result.Position || Global.Rotation != Result.Rotation || Global.Scale != Result.Scale ||
        Global.TeleportSerial != Result.TeleportSerial) {
        Global = Result;
    }
    if (VisibilityResult.Visible != Visible) {
        VisibilityResult.Visible = Visible;
    }
}

}  // namespace

void SyncTransforms(TransformSyncWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("world::SyncTransforms");
    // Local transforms can be edited through retained references. Compare values at the sync point.
    // Roots can use their existing global components directly. Only children need dependency traversal.
    std::vector<EntityId> Children;
    u32 SlotCount = 0;
    TargetWorld.Each<TransformComponent, GlobalTransformComponent, GlobalVisibilityComponent>(
        [&](EntityId Entity,
            const TransformComponent& Local,
            GlobalTransformComponent& Global,
            GlobalVisibilityComponent& Shown) {
            const auto* Child = TargetWorld.TryGet<ChildOfComponent>(Entity);
            if (Child != nullptr && Child->Parent.IsSet()) {
                Children.push_back(Entity);
                SlotCount = std::max(SlotCount, Entity.Index + 1u);
                return;
            }
            const auto* Own = TargetWorld.TryGet<VisibilityComponent>(Entity);
            UpdateGlobal(Global, Shown, RootTransform(Local), Own == nullptr || Own->Value != Visibility::Hidden);
        }
    );
    std::vector<VisitState> Visits(SlotCount, VisitState::Resolved);
    for (const EntityId Entity : Children) {
        Visits[Entity.Index] = VisitState::Unvisited;
    }

    const auto ResolveChild = [&](auto& Self, EntityId Entity, u32 Depth) -> void {
        if (Visits[Entity.Index] != VisitState::Unvisited) {
            return;
        }
        Visits[Entity.Index] = VisitState::Visiting;
        const auto& Local = TargetWorld.Get<TransformComponent>(Entity);
        const auto* OwnVisibility = TargetWorld.TryGet<VisibilityComponent>(Entity);
        const Visibility Own = OwnVisibility != nullptr ? OwnVisibility->Value : Visibility::Inherited;
        bool Visible = Own != Visibility::Hidden;
        auto Result = RootTransform(Local);
        const EntityId ParentEntity = TargetWorld.Resolve(TargetWorld.Get<ChildOfComponent>(Entity).Parent);
        const bool ParentHasVisitSlot = ParentEntity.Index < SlotCount;
        if (ParentEntity.IsValid() && Depth < World::MaxTransformParentDepth &&
            (!ParentHasVisitSlot || Visits[ParentEntity.Index] != VisitState::Visiting)) {
            if (ParentHasVisitSlot) {
                Self(Self, ParentEntity, Depth + 1u);
            }
            if (const auto* Parent = TargetWorld.TryGet<GlobalTransformComponent>(ParentEntity)) {
                Result = ComposeChild(*Parent, Local, TargetWorld.TryGet<BoneSocketRuntimeComponent>(Entity));
                if (Own == Visibility::Inherited) {
                    Visible = TargetWorld.Get<GlobalVisibilityComponent>(ParentEntity).Visible;
                }
            }
        }
        UpdateGlobal(
            TargetWorld.Get<GlobalTransformComponent>(Entity),
            TargetWorld.Get<GlobalVisibilityComponent>(Entity),
            Result,
            Visible
        );
        Visits[Entity.Index] = VisitState::Resolved;
    };

    for (const EntityId Entity : Children) {
        ResolveChild(ResolveChild, Entity, 0u);
    }
}

}  // namespace plana::world
