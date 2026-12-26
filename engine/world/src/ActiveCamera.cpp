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
[[nodiscard]] ActiveCameraChoice HighestOrderCamera(const SourceType& Source) {
    ActiveCameraChoice Choice{};
    i32 BestOrder = 0;
    Source.template Each<TransformComponent, CameraComponent>(
        [&](EntityId Entity, const TransformComponent&, const CameraComponent& Camera) {
            if (!Camera.IsActive) {
                return;
            }
            if (!Choice.Entity.IsValid() || Camera.Order > BestOrder) {
                Choice = ActiveCameraChoice{.Entity = Entity, .Ambiguous = false};
                BestOrder = Camera.Order;
            } else if (Camera.Order == BestOrder) {
                // Entity ids change when a scene is loaded again; uuids do not.
                if (Source.GetUuid(Entity) < Source.GetUuid(Choice.Entity)) {
                    Choice.Entity = Entity;
                }
                Choice.Ambiguous = true;
            }
        }
    );
    return Choice;
}

template <typename SourceType>
[[nodiscard]] EntityId PickActiveCamera(const SourceType& Source, EntityId Previous) {
    const ActiveCameraChoice Choice = HighestOrderCamera(Source);
    if (Choice.Ambiguous && Choice.Entity != Previous) {
        const auto* Name = Source.template TryGet<NameComponent>(Choice.Entity);
        PLANA_LOG_WARN(
            "Several active cameras share the highest Order; using '{}' (the lowest uuid). Give the others "
            "IsActive false or a lower Order",
            Name != nullptr ? Name->Name : std::string("<unnamed>")
        );
    }
    return Choice.Entity;
}

}  // namespace

ActiveCameraChoice ChooseActiveCamera(const World& TargetWorld) {
    return HighestOrderCamera(TargetWorld);
}

EntityId UpdateActiveCamera(World& TargetWorld) {
    const EntityId Chosen = PickActiveCamera(std::as_const(TargetWorld), ActiveCameraOf(TargetWorld));
    TargetWorld.SetResource(ActiveCamera{.Entity = Chosen});
    return Chosen;
}

void UpdateActiveCameraSystem(ActiveCameraWorld& TargetWorld) {
    ActiveCamera& Active = TargetWorld.GetResource<ActiveCamera>();
    Active.Entity = PickActiveCamera(TargetWorld, Active.Entity);
}

}  // namespace plana::world
