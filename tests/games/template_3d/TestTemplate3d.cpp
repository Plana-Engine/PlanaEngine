#include <catch2/catch_test_macros.hpp>

#include "GameSession.h"
#include "plana/gameplay/Player.h"
#include "plana/games/template_3d/Prefabs.h"
#include "plana/games/template_3d/Template3dModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("Template 3D: the player's character spawns at the PlayerStart and walks", "[template_3d][game_project]") {
    using namespace plana;
    test::GameSession<games::template_3d::Template3dModule> Session{
        test::MakeGameSessionConfig("plana-template-3d", "game://scenes/main.scene.json")
    };
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const auto* Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    const world::EntityId Character = World.Resolve(Player->Controlled);
    REQUIRE(Character.IsValid());
    const auto* Prefab = World.TryGet<world::PrefabComponent>(Character);
    REQUIRE(Prefab != nullptr);
    CHECK(Prefab->Path == games::template_3d::prefabs::PlayerCharacter());
    CHECK(World.TryGet<physics::CharacterControllerComponent>(Character) != nullptr);

    Session.Step(60, {{"move_axis", {0.0f, 1.0f}}});
    const auto* Transform = World.TryGet<world::TransformComponent>(Character);
    REQUIRE(Transform != nullptr);
    CHECK(Transform->Position.Z < -0.5);
    CHECK(Transform->Position.Y > -0.1);
}
