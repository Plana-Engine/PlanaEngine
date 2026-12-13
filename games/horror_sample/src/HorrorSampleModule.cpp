#include "plana/games/horror_sample/HorrorSampleModule.h"

#include <string>
#include <utility>

#include "plana/core/Json.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/GameState.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Players.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

[[nodiscard]] core::Json KeysToJson(const KeyRingComponent& Ring) {
    core::Json Keys = core::Json::MakeArray();
    for (const core::StringId Key : Ring.Keys) {
        Keys.PushBack(std::string(Key.GetText()));
    }
    return Keys;
}

}  // namespace

void HorrorSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    RegisterFlowComponents(Components);
    RegisterKeyComponents(Components);
    RegisterDoorComponents(Components);
    RegisterChaserComponents(Components);
}

core::Result<void> HorrorSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    if (core::Result<void> Added = RegisterPlayerSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = RegisterFlowSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = RegisterKeySystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = RegisterDoorSystems(Systems); !Added) {
        return Added;
    }
    return RegisterChaserSystems(Systems);
}

core::Json HorrorSampleModule::Inspect(const world::World& WorldRef) const {
    core::Json Json = core::Json::MakeObject();

    core::Json Carriers = core::Json::MakeArray();
    WorldRef.Each<KeyRingComponent>([&](world::EntityId Entity, const KeyRingComponent& Ring) {
        Carriers.PushBack({
            {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
            {"keys", KeysToJson(Ring)},
        });
    });

    core::Json Doors = core::Json::MakeArray();
    WorldRef.Each<DoorComponent>([&](world::EntityId Entity, const DoorComponent& Door) {
        Doors.PushBack({
            {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
            {"required_key", std::string(Door.RequiredKey.GetText())},
            {"unlocked", Door.Unlocked},
            {"open", Door.Open},
        });
    });

    core::Json Pickups = core::Json::MakeArray();
    WorldRef.Each<KeyPickupComponent>([&](world::EntityId Entity, const KeyPickupComponent& Pickup) {
        Pickups.PushBack({
            {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
            {"key", std::string(Pickup.Key.GetText())},
        });
    });

    core::Json Chasers = core::Json::MakeArray();
    WorldRef.Each<ChaserComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const ChaserComponent& /*Chaser*/, const world::TransformComponent& Transform) {
            Chasers.PushBack({
                {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
                {"position", gameplay::WorldPositionToJson(Transform.Position)},
            });
        }
    );

    const auto* State = WorldRef.TryGetResource<gameplay::GameStateResource>();
    Json["state"] = State != nullptr ? std::string(State->Current.GetText()) : std::string{};
    Json["chasers"] = std::move(Chasers);
    Json["key_rings"] = std::move(Carriers);
    Json["doors"] = std::move(Doors);
    Json["key_pickups"] = std::move(Pickups);
    return Json;
}

}  // namespace plana::games::horror_sample
