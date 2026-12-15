#include "plana/games/horror_sample/Hiding.h"

#include <algorithm>
#include <cmath>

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
        ai::AiControllerComponent,
        ai::PerceivableComponent,
        ai::PerceptionRuntimeComponent,
        ai::BehaviorRuntimeComponent,
        DoorComponent>,
    world::Writes<HidingSpotComponent, ChaserComponent, DoorBlocksChaserMessage>>;

// Each spot with someone the chaser hunts inside remembers the chaser (its controller) whose body sees them there;
// that chaser hunts at the spot (a door heard shutting does not lead it off) and, within reach, opens the spot's door.
void SearchHidingSpots(SearchWorld& WorldRef) {
    WorldRef.Each<HidingSpotComponent, physics::SensorRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/,
            HidingSpotComponent& Spot,
            const physics::SensorRuntimeComponent& Sensor,
            const world::TransformComponent& Place) {
            const auto IsInside = [&](world::EntityId Entity) {
                return std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                    return WorldRef.Resolve(Inside) == Entity;
                });
            };
            // Someone the chaser hunts (a Perceivable entity) is inside the spot.
            const bool Occupied = std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                return WorldRef.Has<ai::PerceivableComponent>(WorldRef.Resolve(Inside));
            });
            if (!Occupied) {
                Spot.SeenInsideBy = {};
                return;
            }
            bool InSight = false;
            WorldRef.Each<ai::AiControllerComponent, ChaserComponent>([&](world::EntityId Controller,
                                                                          const ai::AiControllerComponent& Steers,
                                                                          const ChaserComponent& /*Chaser*/) {
                const auto* Senses =
                    WorldRef.TryGet<ai::PerceptionRuntimeComponent>(WorldRef.Resolve(Steers.Controlled));
                // Perception only sees Perceivable entities, so whom it sees inside is someone hiding there.
                if (Senses != nullptr && IsInside(WorldRef.Resolve(Senses->Seen))) {
                    Spot.SeenInsideBy = WorldRef.MakeRef(Controller);
                    InSight = true;
                }
            });

            const world::EntityId Chaser = WorldRef.Resolve(Spot.SeenInsideBy);
            const auto* Steers = WorldRef.TryGet<ai::AiControllerComponent>(Chaser);
            const world::EntityId Body = Steers != nullptr ? WorldRef.Resolve(Steers->Controlled) : world::EntityId{};
            const world::EntityId Door = WorldRef.Resolve(Spot.Door);
            auto* Hunter = WorldRef.TryGet<ChaserComponent>(Chaser);
            const auto* ChaserPlace = WorldRef.TryGet<world::TransformComponent>(Body);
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
                WorldRef.WriteMessage(DoorBlocksChaserMessage{.Chaser = WorldRef.MakeRef(Body), .Door = Spot.Door});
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
            .Field(
                "SeenInsideBy",
                &HidingSpotComponent::SeenInsideBy,
                core::FieldFlags::Transient | core::FieldFlags::ReadOnly
            )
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
    return Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.search_hiding_spots", .Stage = world::SystemStage::PrePhysics},
        SearchHidingSpots
    );
}

}  // namespace plana::games::horror_sample
