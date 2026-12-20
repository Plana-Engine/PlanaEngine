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
    std::vector<VisitState> Visits;
    const auto Resolve = [&](auto& Self,
                             EntityId Entity,
                             const TransformComponent& Local,
                             GlobalTransformComponent& Global,
                             GlobalVisibilityComponent& Shown,
                             u32 Depth) -> void {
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
            if (Parent.IsValid() && State != VisitState::Visiting) {
                if (auto* ParentGlobal = TargetWorld.TryGet<GlobalTransformComponent>(Parent)) {
                    auto& ParentVisibility = TargetWorld.Get<GlobalVisibilityComponent>(Parent);
                    if (State == VisitState::Unvisited) {
                        Self(
                            Self,
                            Parent,
                            TargetWorld.Get<TransformComponent>(Parent),
                            *ParentGlobal,
                            ParentVisibility,
                            Depth + 1u
                        );
                    }
                    Result = ComposeChild(*ParentGlobal, Local, TargetWorld.TryGet<BoneSocketRuntimeComponent>(Entity));
                    if (Own == Visibility::Inherited) {
                        Visible = ParentVisibility.Visible;
                    }
                }
            }
        }
        UpdateGlobal(Global, Shown, Result, Visible);
        Visits[Entity.Index] = VisitState::Resolved;
    };
    TargetWorld.Each<TransformComponent, GlobalTransformComponent, GlobalVisibilityComponent>(
        [&](EntityId Entity,
            const TransformComponent& Local,
            GlobalTransformComponent& Global,
            GlobalVisibilityComponent& Shown) {
            Resolve(Resolve, Entity, Local, Global, Shown, 0u);
        }
    );
}

}  // namespace plana::world
