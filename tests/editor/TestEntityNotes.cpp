// What Details says above the fields when an entity does not look as its values say.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <string>
#include <string_view>

#include "EditorContext.h"
#include "EntityNotes.h"
#include "TestGpu.h"
#include "YardShell.h"
#include "plana/core/AssetPath.h"
#include "plana/core/StringId.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("plana::editor Details says why an entity does not look as its values say", "[editor][fields]") {
    test::YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("Editor");
    }
    editor::EditorContext Editor;
    Editor.RuntimePtr = &Test.Yard.GetEngine();
    world::World& World = Test.Yard.GetEngine().GetWorld();
    const auto Spawn = [&World](const char* Name) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        return Entity;
    };
    // Without a shell the text of a note is its key.
    const auto Notes = [&](world::EntityId Entity) {
        std::string All;
        for (const std::string& Note : editor::ListEntityNotes(Editor, Entity)) {
            All += Note + "\n";
        }
        return All;
    };

    const world::EntityId Crate = Spawn("odd_crate");
    World.AddOrReplace<world::MeshComponent>(Crate).MeshAssetPath = core::MeshPath("engine://primitives/box");
    CHECK(Notes(Crate).empty());
    World.AddOrReplace<world::MeshComponent>(Crate).MeshAssetPath = core::MeshPath("game://models/not_there.glb");
    CHECK(Notes(Crate).contains("editor.note.missing_file"));
    World.AddOrReplace<world::MeshComponent>(Crate).MeshAssetPath = core::MeshPath("engine://primitives/box");
    World.AddOrReplace<physics::ColliderComponent>(Crate).Layer = core::StringId::FromText("NoSuchLayer");
    CHECK(Notes(Crate).contains("editor.note.unknown_layer"));

    const world::EntityId Lamp = Spawn("odd_lamp");
    auto& Spot = World.AddOrReplace<world::SpotLightComponent>(Lamp);
    CHECK(Notes(Lamp).empty());
    Spot.InnerConeDeg.Value = Spot.OuterConeDeg.Value + 5.0f;
    CHECK(Notes(Lamp).contains("editor.note.inner_past_outer"));

    const world::EntityId FirstSun = Spawn("sun_one");
    const world::EntityId SecondSun = Spawn("sun_two");
    World.AddOrReplace<world::DirectionalLightComponent>(FirstSun);
    World.AddOrReplace<world::DirectionalLightComponent>(SecondSun);
    Test.Step(1);
    const world::EntityId Unused = World.GetUuid(FirstSun) < World.GetUuid(SecondSun) ? SecondSun : FirstSun;
    CHECK(Notes(Unused).contains("editor.note.other_sun"));
}

#endif
