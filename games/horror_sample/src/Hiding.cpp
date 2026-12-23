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

[[nodiscard]] bool HoldsPlayer(SearchWorld& World, const physics::SensorRuntimeComponent& Sensor) {
    return std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
        return World.Has<ai::PerceivableComponent>(World.Resolve(Inside));
    });
}

// The controller of a chaser that sees something in the sensor right now, or an invalid id.
[[nodiscard]] world::EntityId FindChaserSeeingInto(SearchWorld& World, const physics::SensorRuntimeComponent& Sensor) {
    world::EntityId Seeing{};
    World.Each<ai::AiControllerComponent, ChaserComponent>(
        [&](world::EntityId Controller, const ai::AiControllerComponent& Steers, const ChaserComponent& /*Chaser*/) {
            const auto* Senses = World.TryGet<ai::PerceptionRuntimeComponent>(Steers.Controlled);
            const bool SeesInto =
                Senses != nullptr && std::ranges::any_of(Sensor.Inside, [&](const world::EntityRef& Inside) {
                    return World.Resolve(Inside) == World.Resolve(Senses->Seen);
                });
            if (SeesInto) {
                Seeing = Controller;
            }
        }
    );
    return Seeing;
}

// Sends the chaser that saw the player get in to the spot, and has it open the door when near.
void SearchSpot(
    SearchWorld& World,
    const HidingSpotComponent& Spot,
    const world::TransformComponent& Place,
    bool InSight
) {
    const world::EntityId Controller = World.Resolve(Spot.SeenInsideBy);
    auto* Chaser = World.TryGet<ChaserComponent>(Controller);
    const auto* Behavior = World.TryGet<ai::BehaviorRuntimeComponent>(Controller);
    const auto* Steers = World.TryGet<ai::AiControllerComponent>(Controller);
    const auto* Door = World.TryGet<DoorComponent>(World.Resolve(Spot.Door));
    if (Chaser == nullptr || Behavior == nullptr || Steers == nullptr || Door == nullptr) {
        return;
    }
    const world::EntityId Body = World.Resolve(Steers->Controlled);
    const auto* ChaserPlace = World.TryGet<world::TransformComponent>(Body);
    if (ChaserPlace == nullptr) {
        return;
    }
    if (!InSight) {
        Chaser->LastKnownPosition =
            Door->Open ? Place.Position : Place.Position.Translated(core::DVec3{Place.GetForward() * Spot.FrontM});
    }
    const f64 DistanceM =
        std::hypot(ChaserPlace->Position.X - Place.Position.X, ChaserPlace->Position.Z - Place.Position.Z);
    if (!Door->Open && OpensHidingSpot(Spot, ChaserStateOf(Behavior->State), DistanceM)) {
        World.SendRequest(
            gameplay::InteractRequest{
                .Interactor = World.MakeRef(Body),
                .Target = Spot.Door,
                .Action = OpenDoorAction,
            }
        );
    }
}

void SearchHidingSpots(SearchWorld& World) {
    World.Each<HidingSpotComponent, physics::SensorRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/,
            HidingSpotComponent& Spot,
            const physics::SensorRuntimeComponent& Sensor,
            const world::TransformComponent& Place) {
            if (!HoldsPlayer(World, Sensor)) {
                Spot.SeenInsideBy = {};
                return;
            }
            const world::EntityId Seeing = FindChaserSeeingInto(World, Sensor);
            if (Seeing.IsValid()) {
                Spot.SeenInsideBy = World.MakeRef(Seeing);
            }
            SearchSpot(World, Spot, Place, Seeing.IsValid());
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
            .ReadOnlyNotSaved()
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
