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

// Where an entity is drawn from: its own Transform under its socket and its parent's GlobalTransform.
GlobalTransformComponent ComposeChild(
    const GlobalTransformComponent& Parent,
    const TransformComponent& Local,
    const BoneSocketRuntimeComponent* Socket
) {
    // A child's Position is an offset in the parent's space: small, so float math is exact enough.
    core::Vec3 LocalOffset{Local.Position.OffsetFrom(core::WorldPosition64{})};
    core::Quat LocalRotation = Local.Rotation;
    core::Vec3 LocalScale = Local.Scale;
    // A bone socket sits between the parent and the child's own Transform.
    if (Socket != nullptr && Socket->Found) {
        LocalOffset = Socket->OffsetM + Socket->Rotation * (Socket->Scale * LocalOffset);
        LocalRotation = glm::normalize(Socket->Rotation * LocalRotation);
        LocalScale = Socket->Scale * LocalScale;
    }
    return GlobalTransformComponent{
        .Position = Parent.Position.Translated(Parent.Rotation * (Parent.Scale * LocalOffset)),
        .Rotation = glm::normalize(Parent.Rotation * LocalRotation),
        .Scale = Parent.Scale * LocalScale,
        .TeleportSerial = Parent.TeleportSerial + Local.TeleportSerial,
    };
}

}  // namespace

void SyncTransforms(TransformSyncWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("world::SyncTransforms");
    std::vector<EntityId> Ordered;
    u32 SlotCount = 0;
    TargetWorld.Each<TransformComponent>([&](EntityId Entity, const TransformComponent& /*Transform*/) {
        Ordered.push_back(Entity);
        SlotCount = std::max(SlotCount, Entity.Index + 1u);
    });
    // An entity outside SlotCount has no Transform, so it is never a resolved parent.
    std::vector<VisitState> Visits(SlotCount, VisitState::Unvisited);

    const auto ResolveEntity = [&](auto& Self, EntityId Entity, u32 Depth) -> void {
        if (!Entity.IsValid() || Entity.Index >= SlotCount || Visits[Entity.Index] != VisitState::Unvisited) {
            return;
        }
        const TransformComponent* Local = TargetWorld.TryGet<TransformComponent>(Entity);
        if (Local == nullptr) {
            Visits[Entity.Index] = VisitState::Resolved;
            return;
        }
        Visits[Entity.Index] = VisitState::Visiting;

        GlobalTransformComponent Result{
            .Position = Local->Position,
            .Rotation = Local->Rotation,
            .Scale = Local->Scale,
            .TeleportSerial = Local->TeleportSerial,
        };
        const VisibilityComponent* OwnVisibility = TargetWorld.TryGet<VisibilityComponent>(Entity);
        const Visibility Own = OwnVisibility != nullptr ? OwnVisibility->Value : Visibility::Inherited;
        bool Visible = (Own != Visibility::Hidden);
        const ChildOfComponent* ChildOf = TargetWorld.TryGet<ChildOfComponent>(Entity);
        if (ChildOf != nullptr && ChildOf->Parent.IsSet() && Depth < World::MaxTransformParentDepth) {
            const EntityId ParentEntity = TargetWorld.Resolve(ChildOf->Parent);
            if (ParentEntity.IsValid() && ParentEntity != Entity && ParentEntity.Index < SlotCount &&
                Visits[ParentEntity.Index] != VisitState::Visiting) {
                Self(Self, ParentEntity, Depth + 1u);
                if (const GlobalTransformComponent* Parent = TargetWorld.TryGet<GlobalTransformComponent>(ParentEntity);
                    Parent != nullptr) {
                    Result = ComposeChild(*Parent, *Local, TargetWorld.TryGet<BoneSocketRuntimeComponent>(Entity));
                }
                if (const GlobalVisibilityComponent* ParentVisibility =
                        TargetWorld.TryGet<GlobalVisibilityComponent>(ParentEntity);
                    ParentVisibility != nullptr && Own == Visibility::Inherited) {
                    Visible = ParentVisibility->Visible;
                }
            }
        }
        // World keeps both on every entity with a Transform (World::MatchGlobalTransform).
        if (GlobalTransformComponent* Global = TargetWorld.TryGet<GlobalTransformComponent>(Entity)) {
            *Global = Result;
        }
        if (GlobalVisibilityComponent* GlobalVisibility = TargetWorld.TryGet<GlobalVisibilityComponent>(Entity)) {
            GlobalVisibility->Visible = Visible;
        }
        Visits[Entity.Index] = VisitState::Resolved;
    };

    for (const EntityId Entity : Ordered) {
        ResolveEntity(ResolveEntity, Entity, 0u);
    }
}

}  // namespace plana::world
