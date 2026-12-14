#include "plana/games/horror_sample/Hiding.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using SearchWorld = gameplay::GameWorld<
    world::Reads<
        physics::SensorRuntimeComponent,
        world::TransformComponent,
        ai::PerceivableComponent,
        ai::PerceptionRuntimeComponent,
        ai::BehaviorRuntimeComponent,
        DoorComponent>,
    world::Writes<HidingSpotComponent, ChaserComponent, DoorBlocksChaserMessage>>;

// Each spot with someone the chaser hunts inside remembers the chaser that sees them there; that chaser hunts at the
// spot (a door heard shutting does not lead it off) and, within reach, opens the spot's door.
void SearchHidingSpots(SearchWorld& WorldRef) {
    WorldRef.Each<HidingSpotComponent, physics::SensorRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/,
            HidingSpotComponent& Spot,
            const physics::SensorRuntimeComponent& Sensor,
            const world::TransformComponent& Place) {
            // Someone the chaser hunts (a Perceivable entity) inside the spot.
            const auto IsHiding = [&](world::EntityId Entity) {
                return WorldRef.TryGet<ai::PerceivableComponent>(Entity) != nullptr &&
                    std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                           return WorldRef.Resolve(Inside) == Entity;
                       });
            };
            const bool Occupied = std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                return IsHiding(WorldRef.Resolve(Inside));
            });
            if (!Occupied) {
                Spot.SeenInsideBy = {};
                return;
            }
            bool InSight = false;
            WorldRef.Each<ChaserComponent, ai::PerceptionRuntimeComponent>(
                [&](world::EntityId Chaser,
                    const ChaserComponent& /*Chaser*/,
                    const ai::PerceptionRuntimeComponent& Senses) {
                    if (IsHiding(WorldRef.Resolve(Senses.Seen))) {
                        Spot.SeenInsideBy = WorldRef.MakeRef(Chaser);
                        InSight = true;
                    }
                }
            );

            const world::EntityId Chaser = WorldRef.Resolve(Spot.SeenInsideBy);
            const world::EntityId Door = WorldRef.Resolve(Spot.Door);
            auto* Hunter = WorldRef.TryGet<ChaserComponent>(Chaser);
            const auto* ChaserPlace = WorldRef.TryGet<world::TransformComponent>(Chaser);
            const auto* Behavior = WorldRef.TryGet<ai::BehaviorRuntimeComponent>(Chaser);
            const auto* DoorState = WorldRef.TryGet<DoorComponent>(Door);
            if (Hunter == nullptr || ChaserPlace == nullptr || Behavior == nullptr || DoorState == nullptr) {
                return;
            }
            // In sight, it walks to the player it sees (horror_sample.steer_chaser). Out of sight, it walks to the
            // front while the door is shut, and into the spot (turning to look inside) once it is open.
            if (!InSight) {
                Hunter->LastKnownPosition = DoorState->Open
                    ? Place.Position
                    : Place.Position.Translated(core::DVec3{Place.GetForward() * Spot.FrontM});
            }
            if (DoorState->Open) {
                return;
            }
            const f64 DistanceM =
                std::hypot(ChaserPlace->Position.X - Place.Position.X, ChaserPlace->Position.Z - Place.Position.Z);
            if (OpensHidingSpot(Spot, ChaserStateOf(Behavior->State), DistanceM)) {
                WorldRef.WriteMessage(DoorBlocksChaserMessage{.Chaser = Spot.SeenInsideBy, .Door = Spot.Door});
            }
        }
    );
}

}  // namespace

const core::TypeDescriptor& HidingSpotComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HidingSpotComponent>(
            "HidingSpot",
            "Horror sample: a wardrobe's inside (a sensor). A chaser that saw a player in it opens its Door when near."
        )
            .Field("Door", &HidingSpotComponent::Door)
            .Field("OpenReachM", &HidingSpotComponent::OpenReachM)
            .AtLeast(0.0)
            .Field("FrontM", &HidingSpotComponent::FrontM)
            .AtLeast(0.0)
            .Field("SeenInsideBy", &HidingSpotComponent::SeenInsideBy, core::FieldFlags::Inspectable)
            .Build();
    return Descriptor;
}

bool OpensHidingSpot(const HidingSpotComponent& Spot, ChaserState State, f64 DistanceM) {
    return State != ChaserState::Patrol && DistanceM <= static_cast<f64>(Spot.OpenReachM);
}

void RegisterHidingComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<HidingSpotComponent>();
}

core::Result<void> RegisterHidingSystems(gameplay::GameSystemRegistrar& Systems) {
    // PrePhysics, with what the chaser saw last tick; horror_sample.use_doors opens the door in PostPhysics.
    world::SystemPlacement Search{};
    Search.Name = "horror_sample.search_hiding_spots";
    Search.Stage = world::SystemStage::PrePhysics;
    return Systems.AddInState(HorrorState::Playing, std::move(Search), SearchHidingSpots);
}

}  // namespace plana::games::horror_sample
