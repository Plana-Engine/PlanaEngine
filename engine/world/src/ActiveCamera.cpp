#include "plana/world/ActiveCamera.h"

#include <string>
#include <utility>

#include "ActiveCameraSystem.h"
#include "plana/core/Log.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

template <typename SourceType>
[[nodiscard]] ActiveCameraChoice ChooseActiveCamera(const SourceType& Source) {
    ActiveCameraChoice Choice{};
    i32 BestOrder = 0;
    Source.template Each<TransformComponent, CameraComponent>(
        [&](EntityId Entity, const TransformComponent& /*Transform*/, const CameraComponent& Camera) {
            if (!Camera.IsActive) {
                return;
            }
            if (!Choice.Entity.IsValid() || Camera.Order > BestOrder) {
                Choice = ActiveCameraChoice{.Entity = Entity, .Ambiguous = false};
                BestOrder = Camera.Order;
            } else if (Camera.Order == BestOrder) {
                Choice.Ambiguous = true;
            }
        }
    );
    return Choice;
}

// The camera Source picks now, warning when it is a new pick that ties another camera.
template <typename SourceType>
[[nodiscard]] EntityId PickActiveCamera(const SourceType& Source, EntityId Previous) {
    const ActiveCameraChoice Choice = ChooseActiveCamera(Source);
    if (Choice.Ambiguous && Choice.Entity != Previous) {
        const auto* Name = Source.template TryGet<NameComponent>(Choice.Entity);
        PLANA_LOG_WARN(
            World,
            "Several active cameras share the highest Order; using '{}' (the lowest entity id). Give the others "
            "IsActive false or a lower Order",
            Name != nullptr ? Name->Name : std::string("<unnamed>")
        );
    }
    return Choice.Entity;
}

}  // namespace

ActiveCameraChoice SelectActiveCamera(const World& TargetWorld) {
    return ChooseActiveCamera(TargetWorld);
}

EntityId UpdateActiveCamera(World& TargetWorld) {
    const EntityId Chosen = PickActiveCamera(std::as_const(TargetWorld), ActiveCameraOf(TargetWorld));
    TargetWorld.SetResource(ActiveCamera{.Entity = Chosen});
    return Chosen;
}

void SelectActiveCameraSystem(ActiveCameraWorld& TargetWorld) {
    ActiveCamera& Active = TargetWorld.GetResource<ActiveCamera>();
    Active.Entity = PickActiveCamera(TargetWorld, Active.Entity);
}

EntityId ActiveCameraOf(const World& TargetWorld) {
    const auto* Active = TargetWorld.TryGetResource<ActiveCamera>();
    return Active != nullptr ? Active->Entity : EntityId{};
}

}  // namespace plana::world
