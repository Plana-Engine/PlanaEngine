#include "plana/world/ActiveCamera.h"

#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::world {

ActiveCameraChoice SelectActiveCamera(const World& TargetWorld) {
    ActiveCameraChoice Choice{};
    i32 BestOrder = 0;
    TargetWorld.EachDeterministic<TransformComponent, CameraComponent>(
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

EntityId ActiveCameraOf(const World& TargetWorld) {
    const auto* Active = TargetWorld.TryGetResource<ActiveCamera>();
    return Active != nullptr ? Active->Entity : EntityId{};
}

}  // namespace plana::world
