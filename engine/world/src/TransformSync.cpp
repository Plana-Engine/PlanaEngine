#include "TransformSync.h"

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
    if (Global != Result) {
        Global = Result;
    }
    if (VisibilityResult.Visible != Visible) {
        VisibilityResult.Visible = Visible;
    }
}

// Places the parent first when this pass has not reached it yet.
void ResolveGlobal(
    TransformSyncWorld& TargetWorld,
    std::vector<VisitState>& Visits,
    EntityId Entity,
    const TransformComponent& Local,
    GlobalTransformComponent& Global,
    GlobalVisibilityComponent& Shown,
    u32 Depth
) {
    if (Entity.Index >= Visits.size()) {
        Visits.resize(Entity.Index + 1u);
    }
    if (Visits[Entity.Index] != VisitState::Unvisited) {
        return;
    }
    Visits[Entity.Index] = VisitState::Visiting;
    const auto* OwnVisibility = TargetWorld.TryGet<VisibilityComponent>(Entity);
    const Visibility Own = OwnVisibility != nullptr ? OwnVisibility->Value : Visibility::Inherited;
    bool Visible = Own != Visibility::Hidden;
    auto Result = RootTransform(Local);
    const auto* Child = TargetWorld.TryGet<ChildOfComponent>(Entity);
    if (Child != nullptr && Child->Parent.IsSet() && Depth < World::MaxTransformParentDepth) {
        const EntityId Parent = TargetWorld.Resolve(Child->Parent);
        const VisitState State = Parent.Index < Visits.size() ? Visits[Parent.Index] : VisitState::Unvisited;
        auto* const ParentGlobal = Parent.IsValid() && State != VisitState::Visiting
            ? TargetWorld.TryGet<GlobalTransformComponent>(Parent)
            : nullptr;
        if (ParentGlobal != nullptr) {
            auto& ParentVisibility = TargetWorld.Get<GlobalVisibilityComponent>(Parent);
            const auto& ParentLocal = TargetWorld.Get<TransformComponent>(Parent);
            ResolveGlobal(TargetWorld, Visits, Parent, ParentLocal, *ParentGlobal, ParentVisibility, Depth + 1u);
            Result = ComposeChild(*ParentGlobal, Local, TargetWorld.TryGet<BoneSocketRuntimeComponent>(Entity));
            if (const auto* Lag = TargetWorld.TryGet<FollowLagRuntimeComponent>(Entity)) {
                Result.Position = Result.Position.Translated(Lag->BehindM);
            }
            if (Own == Visibility::Inherited) {
                Visible = ParentVisibility.Visible;
            }
        }
    }
    UpdateGlobal(Global, Shown, Result, Visible);
    Visits[Entity.Index] = VisitState::Resolved;
}

}  // namespace

void SyncTransforms(TransformSyncWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("world::SyncTransforms");
    if (!TargetWorld.GetResource<TransformSyncCache>().Refresh()) {
        return;
    }
    std::vector<VisitState> Visits;
    TargetWorld.Each<TransformComponent, GlobalTransformComponent, GlobalVisibilityComponent>(
        [&](EntityId Entity,
            const TransformComponent& Local,
            GlobalTransformComponent& Global,
            GlobalVisibilityComponent& Shown) {
            ResolveGlobal(TargetWorld, Visits, Entity, Local, Global, Shown, 0u);
        }
    );
}

}  // namespace plana::world
