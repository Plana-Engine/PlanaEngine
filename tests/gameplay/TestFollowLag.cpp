#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("A child with a lag trails its moving parent and comes to rest at its place", "[gameplay][follow_lag]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-follow-lag")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Parent = World.Spawn("Hero");
    World.AddOrReplace<world::TransformComponent>(Parent);
    const world::EntityId Drone = World.Spawn("Drone");
    constexpr f64 BesideM = 0.5;
    World.AddOrReplace<world::TransformComponent>(
        Drone,
        world::TransformComponent{.Position = core::WorldPosition64{BesideM, 2.0, 0.0}}
    );
    World.AddOrReplace<world::ChildOfComponent>(Drone, world::ChildOfComponent{.Parent = World.MakeRef(Parent)});
    const auto& Lag = World.AddOrReplace<world::FollowLagComponent>(Drone);
    const auto PlaceOf = [&](world::EntityId Entity) {
        return std::as_const(World).Get<world::GlobalTransformComponent>(Entity).Position;
    };
    const auto BehindXM = [&] {
        return PlaceOf(Parent).X + BesideM - PlaceOf(Drone).X;
    };
    constexpr f64 SpeedMps = 3.0;
    const auto MoveParent = [&](f64 MovedXM, bool Teleported = false) {
        auto Moved = World.Get<world::TransformComponent>(Parent);
        Moved.Position.X += MovedXM;
        if (Teleported) {
            Moved.MarkTeleported();
        }
        World.Set(Parent, Moved);
        REQUIRE(Engine.StepFrame());
    };
    REQUIRE(Engine.StepFrame());
    CHECK(BehindXM() == Catch::Approx(0.0).margin(1e-6));
    f64 PreviousX = PlaceOf(Drone).X;
    for (u32 Tick = 0; Tick < 120u; ++Tick) {
        MoveParent(SpeedMps / 60.0);
        CHECK(PlaceOf(Drone).X > PreviousX);
        PreviousX = PlaceOf(Drone).X;
    }
    CHECK(BehindXM() == Catch::Approx(SpeedMps / static_cast<f64>(Lag.CatchUpRatePerSec)).epsilon(0.1));
    CHECK(PlaceOf(Drone).Y == Catch::Approx(2.0));

    SECTION("at rest") {
        REQUIRE(Engine.StepFrames(120) == 120u);
        CHECK(PlaceOf(Drone).X == Catch::Approx(PlaceOf(Parent).X + BesideM).margin(1e-6));
    }
    SECTION("a teleport takes it along at once") {
        MoveParent(100.0, true);
        CHECK(BehindXM() == Catch::Approx(0.0).margin(1e-6));
    }
    SECTION("a new parent starts without a lag") {
        const world::EntityId Other = World.Spawn("OtherHero");
        World.AddOrReplace<world::TransformComponent>(
            Other,
            world::TransformComponent{.Position = core::WorldPosition64{50.0, 0.0, 0.0}}
        );
        World.Set(Drone, world::ChildOfComponent{.Parent = World.MakeRef(Other)});
        REQUIRE(Engine.StepFrame());
        CHECK(PlaceOf(Drone).X == Catch::Approx(50.0 + BesideM).margin(1e-6));
    }
    SECTION("a turning parent swings it around softly") {
        REQUIRE(Engine.StepFrames(120) == 120u);
        auto Turned = World.Get<world::TransformComponent>(Parent);
        Turned.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 90.0f, 0.0f});
        World.Set(Parent, Turned);
        REQUIRE(Engine.StepFrame());
        CHECK(PlaceOf(Drone).X > PlaceOf(Parent).X + (0.5 * BesideM));
        REQUIRE(Engine.StepFrames(120) == 120u);
        CHECK(PlaceOf(Drone).X == Catch::Approx(PlaceOf(Parent).X).margin(1e-6));
    }
}

TEST_CASE("A lag on an entity that follows nothing is reported", "[gameplay][follow_lag]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-follow-lag-alone")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Alone = World.Spawn("Alone");
    World.AddOrReplace<world::TransformComponent>(Alone);
    World.AddOrReplace<world::FollowLagComponent>(Alone);
    const test::ScopedConsoleSilence Silence;
    REQUIRE(Engine.StepFrame());
    const auto& Run = std::as_const(World).Get<world::FollowLagRuntimeComponent>(Alone);
    CHECK(Run.FollowsNothing);

    const world::EntityId Parent = World.Spawn("Parent");
    World.AddOrReplace<world::TransformComponent>(Parent);
    World.AddOrReplace<world::ChildOfComponent>(Alone, world::ChildOfComponent{.Parent = World.MakeRef(Parent)});
    REQUIRE(Engine.StepFrame());
    CHECK_FALSE(Run.FollowsNothing);
}
