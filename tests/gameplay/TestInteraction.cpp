#include <catch2/catch_test_macros.hpp>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Math.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

// A camera behind a character that faces a door 2 m tall.
struct InteractionScene {
    runtime::Runtime Engine;
    world::EntityId Camera{};
    world::EntityId Character{};
    world::EntityId Player{};
    world::EntityId Door{};

    InteractionScene() {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-interaction");
        Config.DeterministicClock = true;
        REQUIRE(Engine.Initialize(Config));
        world::World& WorldRef = Engine.GetWorld();

        Camera = WorldRef.Spawn("Camera");
        WorldRef.AddOrReplace<world::TransformComponent>(Camera).Position = core::WorldPosition64{0.0, 1.6, 3.0};
        WorldRef.AddOrReplace<world::CameraComponent>(Camera);

        Character = WorldRef.Spawn("Character");
        WorldRef.AddOrReplace<world::TransformComponent>(Character).Position = core::WorldPosition64{0.0, 0.0, 2.0};
        WorldRef.AddOrReplace<gameplay::InteractorComponent>(Character).ReachM = 3.0f;

        Player = WorldRef.Spawn("Player");
        WorldRef.AddOrReplace<gameplay::PlayerComponent>(Player) =
            gameplay::PlayerComponent{.Slot = 1, .Controlled = WorldRef.MakeRef(Character)};

        Door = WorldRef.Spawn("Door");
        WorldRef.AddOrReplace<world::TransformComponent>(Door).Position = core::WorldPosition64{0.0, 1.0, 0.0};
        WorldRef.AddOrReplace<gameplay::InteractableComponent>(Door) =
            gameplay::InteractableComponent{.Prompt = "prompt.open_door", .MaxDistanceM = 3.0f};
        WorldRef.AddOrReplace<physics::ColliderComponent>(Door).HalfExtents = core::Vec3{0.5f, 1.0f, 0.1f};
    }

    // Steps one frame and returns the InteractionMessages its tick wrote.
    std::vector<gameplay::InteractionMessage> Step() {
        REQUIRE(Engine.StepFrame());
        const std::span<const gameplay::InteractionMessage> Written =
            std::as_const(Engine.GetWorld()).ReadMessages<gameplay::InteractionMessage>();
        return {Written.begin(), Written.end()};
    }

    void PressInteract() {
        platform::ResolvedInputActions Pressed{};
        Pressed.ActionPressed["interact"_id] = true;
        Pressed.ActionDown["interact"_id] = true;
        REQUIRE(Engine.SubmitPlayerInput(1u, Pressed));
    }

    [[nodiscard]] const gameplay::InteractorRuntimeComponent& GetFocus() {
        const auto* Focus = std::as_const(Engine.GetWorld()).TryGet<gameplay::InteractorRuntimeComponent>(Character);
        REQUIRE(Focus != nullptr);
        return *Focus;
    }
};

}  // namespace

TEST_CASE(
    "An interactor focuses the interactable its player looks at and interact names it in a message",
    "[gameplay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();

    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == Scene.Door);
    CHECK(Scene.GetFocus().Prompt == "prompt.open_door");

    Scene.PressInteract();
    const std::vector<gameplay::InteractionMessage> Used = Scene.Step();
    REQUIRE(Used.size() == 1u);
    CHECK(WorldRef.Resolve(Used.front().Player) == Scene.Player);
    CHECK(WorldRef.Resolve(Used.front().Interactor) == Scene.Character);
    CHECK(WorldRef.Resolve(Used.front().Target) == Scene.Door);
    // A press is one tick.
    CHECK(Scene.Step().empty());

    // Out of the interactable's own distance: nothing is focused and interact does nothing.
    WorldRef.TryGet<gameplay::InteractableComponent>(Scene.Door)->MaxDistanceM = 1.0f;
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());
    CHECK(Scene.GetFocus().Prompt.empty());
}

TEST_CASE("A disabled interactable, a character no player steers and no camera focus or send nothing", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    world::World& WorldRef = Scene.Engine.GetWorld();

    WorldRef.TryGet<gameplay::InteractableComponent>(Scene.Door)->Enabled = false;
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());

    // Focused, but nobody steers the character: no one pressed interact for it.
    WorldRef.TryGet<gameplay::InteractableComponent>(Scene.Door)->Enabled = true;
    WorldRef.TryGet<gameplay::PlayerComponent>(Scene.Player)->Controlled = {};
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    CHECK(WorldRef.Resolve(Scene.GetFocus().Focused) == Scene.Door);

    // Without an active camera there is no look.
    WorldRef.TryGet<world::CameraComponent>(Scene.Camera)->IsActive = false;
    CHECK(Scene.Step().empty());
    CHECK_FALSE(Scene.GetFocus().Focused.Id.IsValid());
}

TEST_CASE("A press on a paused tick sends no interaction", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    InteractionScene Scene;
    CHECK(Scene.Step().empty());
    Scene.Engine.SetSimulationPaused(true);
    Scene.PressInteract();
    CHECK(Scene.Step().empty());
    // The prompt stays.
    CHECK(Scene.Engine.GetWorld().Resolve(Scene.GetFocus().Focused) == Scene.Door);
    Scene.Engine.SetSimulationPaused(false);
    Scene.PressInteract();
    CHECK(Scene.Step().size() == 1u);
}
