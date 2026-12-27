#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "MultiplayerMachines.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/platform/InputFrame.h"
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

[[nodiscard]] bool ShowsBodyOf(const test::GameMachine& Seen, const core::PersonId& Person) {
    const world::EntityId Character = Seen.CharacterOf(Person);
    const world::EntityId Body =
        Seen.World().Find<anim::LeaderPoseComponent>([&](world::EntityId, const anim::LeaderPoseComponent& Pose) {
            return Seen.World().Resolve(Pose.Leader) == Character;
        });
    REQUIRE(Body.IsValid());
    return world::IsShown(Seen.World(), Body);
}

[[nodiscard]] std::vector<world::EntityId> FindBalls(const test::GameMachine& Seen) {
    std::vector<world::EntityId> Balls;
    Seen.World().Each<games::first_person_sample::ProjectileComponent>(
        [&](world::EntityId Entity, const games::first_person_sample::ProjectileComponent&) {
            Balls.push_back(Entity);
        }
    );
    return Balls;
}

[[nodiscard]] bool HasShownImpactOf(const test::GameMachine& Seen, world::EntityId Ball) {
    return Seen.World().Get<games::first_person_sample::ProjectileComponent>(Ball).ShowedImpact;
}

[[nodiscard]] core::WorldPosition64 PlaceOfCrate(const test::GameMachine& Seen, std::string_view Name) {
    return Seen.World().Get<world::TransformComponent>(Seen.World().FindEntityByName(Name)).Position;
}

}  // namespace

TEST_CASE(
    "First Person Sample: two people see each other and shoot the same crates",
    "[first_person_sample][multiplayer]"
) {
    test::ScopedTemporaryDirectory Saves{"plana_first_person_multiplayer"};
    test::GameTable Net;
    test::GameMachine Host(
        std::make_unique<games::first_person_sample::FirstPersonSampleModule>(),
        Ann,
        SampleConfig(Saves, "host", "game://scenes/first_person_sample.scene.json")
    );
    test::GameMachine Guest(
        std::make_unique<games::first_person_sample::FirstPersonSampleModule>(),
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
    CHECK_FALSE(ShowsBodyOf(Host, Ann));
    CHECK(ShowsBodyOf(Host, Ben));
    CHECK(ShowsBodyOf(Guest, Ann));
    CHECK_FALSE(ShowsBodyOf(Guest, Ben));
    for (const test::GameMachine* const Each : {&Host, &Guest}) {
        CHECK(Each->World().FindEntityByName("FirstPersonGun").IsValid());
    }

    const core::WorldPosition64 CrateBefore = PlaceOfCrate(Host, "Crate3");
    // Past Ann, then in front of the crate.
    Guest.Stick = {0.0f, 1.0f};
    Net.Run(60u);
    Guest.Stick = {-1.0f, 0.0f};
    REQUIRE(Net.RunUntil([&] {
        return Guest.PlaceOf(Ben).X < CrateBefore.X;
    }));
    Guest.Stick = {0.0f, 0.0f};
    Net.Run(20u);
    Guest.KeysDown.Add(platform::KeyCode::MouseLeft);
    Net.Step();
    Guest.KeysDown.Remove(platform::KeyCode::MouseLeft);
    REQUIRE(Net.RunUntil(
        [&] {
            return FindBalls(Host).size() == 1u && FindBalls(Guest).size() == 1u;
        },
        60u
    ));
    const world::EntityId GuestBall = FindBalls(Guest).front();
    CHECK(Guest.World().IsSteeredElsewhere(GuestBall));
    CHECK(
        Guest.World().Get<world::TransformComponent>(GuestBall).Scale ==
        Host.World().Get<world::TransformComponent>(FindBalls(Host).front()).Scale
    );
    REQUIRE(Net.RunUntil(
        [&] {
            return HasShownImpactOf(Guest, GuestBall);
        },
        60u
    ));
    Net.Run(240u);
    CHECK(PlaceOfCrate(Host, "Crate3").DistanceTo(CrateBefore) > 0.05);
    for (const char* const Crate : {"Crate1", "Crate2", "Crate3"}) {
        INFO(Crate);
        CHECK(PlaceOfCrate(Host, Crate).DistanceTo(PlaceOfCrate(Guest, Crate)) < 0.02);
    }

    Host.KeysDown.Add(platform::KeyCode::MouseLeft);
    Net.Step();
    Host.KeysDown.Remove(platform::KeyCode::MouseLeft);
    REQUIRE(Net.RunUntil(
        [&] {
            return FindBalls(Guest).size() == 2u;
        },
        60u
    ));
    // Each ball lives for 6 s.
    REQUIRE(Net.RunUntil(
        [&] {
            return FindBalls(Host).empty() && FindBalls(Guest).empty();
        },
        420u
    ));
}
