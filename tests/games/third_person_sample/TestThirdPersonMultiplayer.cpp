#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>

#include "MultiplayerMachines.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using test::Ann;
using test::Ben;

[[nodiscard]] runtime::RuntimeConfig SampleConfig(
    const test::ScopedTemporaryDirectory& Saves,
    const char* Name,
    std::string_view Scene
) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name, Scene);
    Config.SaveDirectory = (Saves.Path / Name).string();
    Config.DeterministicClock = true;
    return Config;
}

[[nodiscard]] core::WorldPosition64 PlaceOfCrate(const test::GameMachine& Seen, std::string_view Name) {
    return Seen.World().Get<world::TransformComponent>(Seen.World().FindEntityByName(Name)).Position;
}

}  // namespace

TEST_CASE("Third Person Sample: two people walk and push crates in one level", "[third_person_sample][multiplayer]") {
    test::ScopedTemporaryDirectory Saves{"plana_third_person_multiplayer"};
    test::GameTable Net;
    test::GameMachine Host(
        std::make_unique<games::third_person_sample::ThirdPersonSampleModule>(),
        Ann,
        SampleConfig(Saves, "host", "game://scenes/third_person_sample.scene.json")
    );
    test::GameMachine Guest(
        std::make_unique<games::third_person_sample::ThirdPersonSampleModule>(),
        Ben,
        SampleConfig(Saves, "guest", {})
    );
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return Host.HasBothCharacters() && Guest.HasBothCharacters();
    }));
    Net.Run(30u);
    CHECK(std::abs(Host.PlaceOf(Ann).X) < 0.01);
    CHECK(Host.PlaceOf(Ann).DistanceTo(Host.PlaceOf(Ben)) > 1.0);

    // Up to the crates, 3 m ahead of the row of starts, and through them.
    const core::WorldPosition64 CrateBefore = PlaceOfCrate(Host, "Crate2");
    Guest.Stick = {1.0f, 0.0f};
    REQUIRE(Net.RunUntil([&] {
        return Guest.PlaceOf(Ben).X > CrateBefore.X - 0.2;
    }));
    const auto& SeenWalk = Host.World().Get<physics::CharacterControllerRuntimeComponent>(Host.CharacterOf(Ben));
    CHECK(SeenWalk.HorizontalSpeedMps > 1.0f);
    const auto& SeenInput = Host.World().Get<anim::LocomotionInputRuntimeComponent>(Host.CharacterOf(Ben));
    CHECK(SeenInput.LocomotionSpeedMps > 1.0f);
    CHECK(SeenInput.OnGround);
    Guest.Stick = {0.0f, 1.0f};
    Net.Run(180u);
    Guest.Stick = {0.0f, 0.0f};
    Net.Run(60u);

    INFO("crate " << PlaceOfCrate(Host, "Crate2").Z << ", guest " << Guest.PlaceOf(Ben).Z);
    CHECK(PlaceOfCrate(Host, "Crate2").DistanceTo(CrateBefore) > 0.2);
    for (const char* const Crate : {"Crate1", "Crate2", "Crate3"}) {
        INFO(Crate);
        CHECK(PlaceOfCrate(Host, Crate).DistanceTo(PlaceOfCrate(Guest, Crate)) < 0.02);
    }
    CHECK(Host.PlaceOf(Ben).DistanceTo(Guest.PlaceOf(Ben)) < 0.02);
}

TEST_CASE("Third Person Sample: a guest who falls off the level starts again", "[third_person_sample][multiplayer]") {
    test::ScopedTemporaryDirectory Saves{"plana_third_person_multiplayer_fall"};
    test::GameTable Net;
    test::GameMachine Host(
        std::make_unique<games::third_person_sample::ThirdPersonSampleModule>(),
        Ann,
        SampleConfig(Saves, "host", "game://scenes/third_person_sample.scene.json")
    );
    test::GameMachine Guest(
        std::make_unique<games::third_person_sample::ThirdPersonSampleModule>(),
        Ben,
        SampleConfig(Saves, "guest", {})
    );
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return Host.HasBothCharacters() && Guest.HasBothCharacters();
    }));
    Net.Run(30u);

    const world::EntityId Fallen = Guest.CharacterOf(Ben);
    Guest.Engine.GetWorld().SendRequest(
        physics::TeleportRequest{
            .Target = Guest.World().MakeRef(Fallen),
            .Position = core::WorldPosition64{100.0, -19.0, 0.0},
        }
    );
    REQUIRE(Net.RunUntil([&] {
        return !Guest.World().IsAlive(Fallen) && Guest.HasBothCharacters();
    }));
    Net.Run(30u);
    CHECK(Guest.PlaceOf(Ben).Y > -0.1);
    CHECK_FALSE(Guest.World().IsSteeredElsewhere(Guest.CharacterOf(Ben)));

    const f64 Before = Guest.PlaceOf(Ben).Z;
    Guest.Stick = {0.0f, -1.0f};
    Net.Run(60u);
    CHECK(Host.PlaceOf(Ben).Z > Before + 0.5);
}
