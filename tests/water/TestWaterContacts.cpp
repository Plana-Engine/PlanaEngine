#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;

struct PoolGame {
    test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    world::EntityId Pool{};

    PoolGame() {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-water-contacts-test")));
        Pool = GetWorld().Spawn("Pool");
        GetWorld().AddOrReplace<world::TransformComponent>(Pool);
        GetWorld().AddOrReplace<water::StillWaterComponent>(
            Pool,
            water::StillWaterComponent{.HalfExtentsXzM = {4.0f, 4.0f}, .DepthM = 30.0f}
        );
    }

    world::World& GetWorld() {
        return Engine.GetWorld();
    }

    void SpawnBall(const core::WorldPosition64& Position, f32 MassKg) {
        const world::EntityId Ball = GetWorld().Spawn("Ball");
        GetWorld().AddOrReplace<world::TransformComponent>(Ball, world::TransformComponent{.Position = Position});
        auto& Collider = GetWorld().AddOrReplace<physics::ColliderComponent>(Ball);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.RadiusM = 0.25f;
        GetWorld().AddOrReplace<physics::RigidBodyComponent>(Ball).MassKg = MassKg;
    }

    const water::WaterStep& LatestStep() {
        const auto* const Contacts = GetWorld().TryGetResource<water::WaterContacts>();
        REQUIRE(Contacts != nullptr);
        REQUIRE_FALSE(Contacts->RecentSteps.empty());
        return Contacts->RecentSteps.back();
    }

    // Steps until the ball touches the water. Returns how many ticks that took.
    u32 StepUntilTouched(u32 MaxTicks) {
        for (u32 Tick = 1; Tick <= MaxTicks; ++Tick) {
            Engine.StepFrames(1);
            if (!LatestStep().Contacts.empty()) {
                return Tick;
            }
        }
        return 0;
    }
};

constexpr f32 FloatingBallKg = 30.0f;

}  // namespace

TEST_CASE("A body pushes water only while it moves through the surface", "[water][physics][runtime]") {
    PoolGame Game;
    Game.SpawnBall({1.0, 1.0, 0.0}, FloatingBallKg);
    Game.SpawnBall({20.0, 0.1, 0.0}, FloatingBallKg);
    Game.Engine.StepFrames(1);
    CHECK(Game.LatestStep().Contacts.empty());

    REQUIRE(Game.StepUntilTouched(60) > 1);
    REQUIRE(Game.LatestStep().Contacts.size() == 1);
    const water::WaterContact Contact = Game.LatestStep().Contacts.front();
    CHECK(Contact.Center.X == Approx(1.0).margin(0.01));
    CHECK(Contact.SurfaceY == Approx(0.0));
    CHECK(Contact.HalfWidthM == Approx(0.25f).margin(0.01));
    CHECK(Contact.HalfHeightM == Approx(0.25f).margin(0.01));
    CHECK(Contact.MovedM.y < -0.03f);

    Game.Engine.StepFrames(1800);
    CHECK(Game.LatestStep().Contacts.empty());
    CHECK(Game.GetWorld().TryGetResource<water::WaterContacts>()->RecentSteps.size() == water::WaterContacts::MaxSteps);
}

TEST_CASE("A body that drops into water splashes once", "[water][physics][runtime]") {
    PoolGame Game;
    Game.GetWorld().AddOrReplace<water::WaterSplashComponent>(
        Game.Pool,
        water::WaterSplashComponent{
            .Prefab = core::PrefabPath("engine://editor/prefabs/preview_stage/floor.prefab.json"),
            .MinDropSpeedMps = 2.0f,
        }
    );
    const auto CountSplashes = [&] {
        u32 Count = 0;
        Game.GetWorld().Each<world::MeshComponent>([&](world::EntityId, const world::MeshComponent&) {
            ++Count;
        });
        return Count;
    };
    REQUIRE(CountSplashes() == 0);

    SECTION("a fast one") {
        Game.SpawnBall({0.0, 1.5, 0.0}, FloatingBallKg);
        Game.Engine.StepFrames(300);
        CHECK(CountSplashes() == 1);
    }
    SECTION("not one that is lowered in") {
        Game.SpawnBall({0.0, 0.3, 0.0}, FloatingBallKg);
        Game.Engine.StepFrames(300);
        CHECK(CountSplashes() == 0);
    }
}

TEST_CASE("The limbs of a ragdoll make waves, and it splashes once", "[water][physics][ragdoll][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-water-contacts-ragdoll", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    test::UsePlayerInputGame(Config);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    Engine.StepFrames(8u);

    // Knee-deep: everyone stands in it.
    const world::EntityId Pool = World.Spawn("Pool");
    World.AddOrReplace<world::TransformComponent>(Pool, world::TransformComponent{.Position = {0.0, 0.5, 0.0}});
    World.AddOrReplace<water::StillWaterComponent>(
        Pool,
        water::StillWaterComponent{.HalfExtentsXzM = {100.0f, 100.0f}, .DepthM = 0.5f}
    );
    World.AddOrReplace<water::WaterSplashComponent>(
        Pool,
        water::WaterSplashComponent{
            .Prefab = core::PrefabPath("engine://editor/prefabs/preview_stage/floor.prefab.json"),
            .MinDropSpeedMps = 0.5f,
        }
    );
    const auto CountMeshes = [&] {
        u32 Count = 0;
        World.Each<world::MeshComponent>([&](world::EntityId, const world::MeshComponent&) {
            ++Count;
        });
        return Count;
    };
    Engine.StepFrames(4u);
    const u32 MeshesBefore = CountMeshes();
    const world::EntityId Fallen = World.FindEntityByName("Mannequin");
    REQUIRE(Fallen.IsValid());
    World.SendRequest(physics::RagdollActivateRequest{.Target = World.MakeRef(Fallen)});

    usize MostContacts = 0;
    for (u32 Tick = 0; Tick < 120; ++Tick) {
        Engine.StepFrames(1u);
        MostContacts =
            std::max(MostContacts, World.TryGetResource<water::WaterContacts>()->RecentSteps.back().Contacts.size());
    }
    CHECK(MostContacts >= 4);
    CHECK(CountMeshes() == MeshesBefore + 1);
}
