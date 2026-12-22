#include "plana/games/horror_sample/Hiding.h"

#include <algorithm>
#include <cmath>

#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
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
    world::Writes<HidingSpotComponent, ChaserComponent>,
    world::Sends<gameplay::InteractRequest>>;

void SearchHidingSpots(SearchWorld& World) {
    World.Each<HidingSpotComponent, physics::SensorRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/,
            HidingSpotComponent& Spot,
            const physics::SensorRuntimeComponent& Sensor,
            const world::TransformComponent& Place) {
            const auto IsInside = [&](world::EntityId Entity) {
                return std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                    return World.Resolve(Inside) == Entity;
                });
            };
            const bool Occupied = std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                return World.Has<ai::PerceivableComponent>(World.Resolve(Inside));
            });
            if (!Occupied) {
                Spot.SeenInsideBy = {};
                return;
            }
            bool InSight = false;
            World.Each<ai::AiControllerComponent, ChaserComponent>([&](world::EntityId Controller,
                                                                       const ai::AiControllerComponent& Steers,
                                                                       const ChaserComponent& /*Chaser*/) {
                const auto* Senses = World.TryGet<ai::PerceptionRuntimeComponent>(Steers.Controlled);
                if (Senses != nullptr && IsInside(World.Resolve(Senses->Seen))) {
                    Spot.SeenInsideBy = World.MakeRef(Controller);
                    InSight = true;
                }
            });

            const world::EntityId Chaser = World.Resolve(Spot.SeenInsideBy);
            const auto* Steers = World.TryGet<ai::AiControllerComponent>(Chaser);
            const world::EntityId Body = Steers != nullptr ? World.Resolve(Steers->Controlled) : world::EntityId{};
            const world::EntityId Door = World.Resolve(Spot.Door);
            auto* Hunter = World.TryGet<ChaserComponent>(Chaser);
            const auto* ChaserPlace = World.TryGet<world::TransformComponent>(Body);
            const auto* Behavior = World.TryGet<ai::BehaviorRuntimeComponent>(Chaser);
            const auto* DoorState = World.TryGet<DoorComponent>(Door);
            if (Hunter == nullptr || ChaserPlace == nullptr || Behavior == nullptr || DoorState == nullptr) {
                return;
            }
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
                World.SendRequest(
                    gameplay::InteractRequest{
                        .Interactor = World.MakeRef(Body),
                        .Target = Spot.Door,
                        .Action = OpenDoorAction,
                    }
                );
            }
        }
    );
}

}  // namespace

const core::TypeDescriptor& HidingSpotComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HidingSpotComponent>(
            "Horror sample: a wardrobe's inside (a sensor). A chaser that saw a player in it opens its Door when near."
        )
            .Field("Door", &HidingSpotComponent::Door)
            .Field("OpenReachM", &HidingSpotComponent::OpenReachM)
            .AtLeast(0.0)
            .Field("FrontM", &HidingSpotComponent::FrontM)
            .AtLeast(0.0)
            .Field("SeenInsideBy", &HidingSpotComponent::SeenInsideBy)
            .ReadOnly()
            .Build();
    return Descriptor;
}

bool OpensHidingSpot(const HidingSpotComponent& Spot, ChaserState State, f64 DistanceM) {
    return State != ChaserState::Patrol && DistanceM <= static_cast<f64>(Spot.OpenReachM);
}

void RegisterHidingComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<HidingSpotComponent>();
}

void RegisterHidingSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.search_hiding_spots",
         .Stage = world::SystemStage::PrePhysics,
         .After = {"horror_sample.open_doors_for_chaser"}},
        SearchHidingSpots
    );
}

}  // namespace plana::games::horror_sample
