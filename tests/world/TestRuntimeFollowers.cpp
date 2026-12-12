// Engine state follows its game component (AGENTS.md rule `write-owner`): a RuntimeComponent is on an entity exactly
// when its RuntimeOf is, whichever path added or removed that component, with no tick in between.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "RenderExtractWriteKey.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

using LensWorld =
    world::SystemWorld<world::Reads<world::DepthOfFieldComponent>, world::Writes<world::DepthOfFieldRuntimeComponent>>;

// A world that knows the depth of field pair.
struct LensPairWorld {
    world::World World;

    LensPairWorld() {
        World.RegisterComponent<world::DepthOfFieldRuntimeComponent>();
    }
};

// A game component and the engine state that follows it, registered by no engine module.
struct GlowComponent {
    bool Lit = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<GlowComponent>("Glow", "Test game component").Field("Lit", &GlowComponent::Lit).Build();
        return Description;
    }
};

struct GlowWriteKey {};

struct GlowRuntimeComponent {
    using WriteKey = GlowWriteKey;
    using RuntimeOf = GlowComponent;
    bool Seen = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<GlowRuntimeComponent>("GlowRuntime", "Test engine state")
                .MarkRuntimeOnly()
                .Field("Seen", &GlowRuntimeComponent::Seen)
                .Build();
        return Description;
    }
};

[[nodiscard]] bool HasFocus(const world::World& Target, world::EntityId Entity) {
    return Target.Has<world::DepthOfFieldRuntimeComponent>(Entity);
}

}  // namespace

TEST_CASE("A runtime component comes and goes with its game component", "[world][ecs][runtime_pairs]") {
    LensPairWorld Pair;
    world::World& World = Pair.World;
    const world::EntityId Camera = World.Spawn("Camera");

    (void)World.AddOrReplace<world::DepthOfFieldComponent>(Camera);
    CHECK(HasFocus(World, Camera));
    // Replacing the game component keeps the engine state it already has.
    World.TryGet<world::DepthOfFieldRuntimeComponent>(render_extract::RenderExtractWrite, Camera)
        ->FocusDistanceM = 7.0f;
    (void)World.AddOrReplace<world::DepthOfFieldComponent>(Camera);
    CHECK(World.TryGet<world::DepthOfFieldRuntimeComponent>(Camera)->FocusDistanceM == 7.0f);

    REQUIRE(World.Remove<world::DepthOfFieldComponent>(Camera));
    CHECK_FALSE(HasFocus(World, Camera));
}

TEST_CASE("Registering a runtime component gives it to every holder of its game component", "[world][ecs][runtime_pairs]") {
    world::World World;
    const world::EntityId Lamp = World.Spawn("Lamp");
    (void)World.AddOrReplace<GlowComponent>(Lamp);
    CHECK_FALSE(World.Has<GlowRuntimeComponent>(Lamp));

    World.RegisterComponent<GlowRuntimeComponent>();
    CHECK(World.Has<GlowRuntimeComponent>(Lamp));
}

TEST_CASE("Commands add and remove the runtime component at the sync point", "[world][ecs][runtime_pairs]") {
    LensPairWorld Pair;
    world::World& World = Pair.World;
    const world::EntityId Camera = World.Spawn("Camera");

    World.GetCommands().Insert(Camera, world::TransformComponent{});
    World.GetCommands().Insert(Camera, world::CameraComponent{});
    World.GetCommands().Insert(Camera, world::DepthOfFieldComponent{});
    CHECK_FALSE(HasFocus(World, Camera));
    World.ApplyCommands();
    CHECK(HasFocus(World, Camera));

    World.GetCommands().Remove<world::DepthOfFieldComponent>(Camera);
    World.ApplyCommands();
    CHECK_FALSE(HasFocus(World, Camera));
}

TEST_CASE("Edits by name add and remove the runtime component", "[world][ecs][runtime_pairs]") {
    LensPairWorld Pair;
    world::World& World = Pair.World;
    const world::EntityId Camera = World.Spawn("Camera");

    REQUIRE(World.ApplyEntityComponentsJson(Camera, core::Json{{"Transform", core::Json::MakeObject()}, {"Camera", core::Json::MakeObject()}, {"DepthOfField", core::Json::MakeObject()}}));
    CHECK(HasFocus(World, Camera));
    REQUIRE(World.RemoveEntityComponentsByName(Camera, {"DepthOfField"}));
    CHECK_FALSE(HasFocus(World, Camera));
}

TEST_CASE("A loaded scene has its runtime components before the first tick", "[world][scene][runtime_pairs]") {
    LensPairWorld Pair;
    world::World& World = Pair.World;
    const core::Json Scene{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", "lens"},
        {"entities",
         core::Json::MakeArray({core::Json{
             {"name", "Camera"},
             {"components", {{"Transform", core::Json::MakeObject()}, {"Camera", core::Json::MakeObject()}, {"DepthOfField", core::Json::MakeObject()}}},
         }})},
    };
    REQUIRE(world::SceneSerializer::FromJson(World, Scene));
    const world::EntityId Camera = World.FindEntityByName("Camera");
    REQUIRE(Camera.IsValid());
    CHECK(HasFocus(World, Camera));
}

TEST_CASE("A spawned prefab has its runtime components before the first tick", "[world][prefab][runtime_pairs]") {
    const test::ScopedTemporaryDirectory Directory("plana_runtime_followers_prefab");
    std::filesystem::create_directories(Directory.Path / "prefabs");
    const core::Json Prefab = {
        {"schema_version", 5},
        {"entities",
         {
             {{"uuid", "11111111-1111-4111-8111-111111111111"},
              {"name", "Lens"},
              {"components", {{"Transform", core::Json::MakeObject()}, {"Camera", core::Json::MakeObject()}, {"DepthOfField", core::Json::MakeObject()}}}},
         }},
    };
    std::ofstream(Directory.Path / "prefabs" / "lens.prefab.json") << core::ToCompactJsonText(Prefab);
    platform::VirtualFileSystem Vfs;
    platform::VfsConfig Config{};
    Config.GameContentRoot = Directory.Path.string();
    REQUIRE(Vfs.Initialize(Config));

    LensPairWorld Pair;
    world::World& World = Pair.World;
    World.GetPrefabs().SetFileSystem(&Vfs);
    const world::EntityRef Lens = World.GetCommands().SpawnPrefab(world::PrefabPath("game://prefabs/lens.prefab.json"));
    World.ApplyCommands();
    REQUIRE(World.Resolve(Lens).IsValid());
    CHECK(HasFocus(World, World.Resolve(Lens)));
}

TEST_CASE("A system reaches the runtime component while it walks the game components", "[world][ecs][runtime_pairs]") {
    LensPairWorld Pair;
    world::World& World = Pair.World;
    const world::EntityId Camera = World.Spawn("Camera");
    (void)World.AddOrReplace<world::DepthOfFieldComponent>(Camera);

    // The runtime component is already there, so asking for it adds nothing to a pool the walk locks.
    const LensWorld View(World, render_extract::RenderExtractWrite);
    u32 Reached = 0;
    View.Each<world::DepthOfFieldComponent>([&](world::EntityId Entity, const world::DepthOfFieldComponent&) {
        if (View.RuntimeOf<world::DepthOfFieldRuntimeComponent>(Entity) != nullptr) {
            ++Reached;
        }
    });
    CHECK(Reached == 1u);

    // Adding the game component while another pool is walked adds the runtime component too.
    const world::EntityId Other = World.Spawn("Other");
    World.Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent&) {
        if (Entity == Other) {
            (void)World.AddOrReplace<world::DepthOfFieldComponent>(Other);
        }
    });
    CHECK(HasFocus(World, Other));
}

TEST_CASE("A cloned world's runtime components follow the same game components", "[world][ecs][runtime_pairs]") {
    LensPairWorld Pair;
    world::World Clone;
    Pair.World.CloneRegisteredComponentsTo(Clone);
    const world::EntityId Camera = Clone.Spawn("Camera");
    (void)Clone.AddOrReplace<world::DepthOfFieldComponent>(Camera);
    CHECK(HasFocus(Clone, Camera));
}
