// Counts the engine's work on a crowd of enemies instead of timing it, because counts are the same on every machine.
// The limits are rules, not recorded values: normal new features do not reach them.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "TestAllocationCount.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr std::string_view CapsuleBody = R"("Mesh": {"mesh_asset_path": "engine://primitives/capsule"})";
constexpr std::string_view AnimatedBody = R"(
        "Mesh": {"mesh_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/mesh_0"},
        "SkinnedMesh": {
          "avatar_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/avatar",
          "skeleton_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/skeleton"
        },
        "Animator": {},
        "AnimationClipPlayer": {"clip_asset_path": "engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFast"})";

constexpr std::string_view GraphBody = R"(
        "Mesh": {"mesh_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/mesh_0"},
        "SkinnedMesh": {
          "avatar_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/avatar",
          "skeleton_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/skeleton"
        },
        "Animator": {},
        "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_blend_space.animgraph.json"})";

// A drifting physics body that holds a weapon.
std::string MakeEnemyPrefab(std::string_view BodyComponents) {
    return std::format(
        R"({{
  "schema_version": 5,
  "scene_name": "enemy",
  "entities": [
    {{
      "name": "Enemy",
      "components": {{
        "Transform": {{}},
        "Collider": {{"shape": "Capsule"}},
        "RigidBody": {{"gravity_factor": 0.0, "initial_linear_velocity_mps": [1.0, 0.0, 0.0]}},
        {}
      }}
    }},
    {{
      "name": "Weapon",
      "components": {{
        "Transform": {{}},
        "ChildOf": {{"parent": "Enemy"}},
        "Mesh": {{"mesh_asset_path": "engine://primitives/box"}}
      }}
    }}
  ]
}})",
        BodyComponents
    );
}

struct WorkCount {
    u64 VisitedEntities = std::numeric_limits<u64>::max();
    u64 Allocations = std::numeric_limits<u64>::max();
};

struct CrowdWork {
    WorkCount SpawnTick;
    WorkCount Tick;
    WorkCount RenderScene;
    WorkCount DespawnTick;
};

template <typename WorkType>
WorkCount CountWork(const world::World& World, WorkType&& Work) {
    const u64 VisitedBefore = World.GetVisitedEntityCount();
    const u64 AllocationsBefore = test::GetAllocationCount();
    Work();
    return WorkCount{
        .VisitedEntities = World.GetVisitedEntityCount() - VisitedBefore,
        .Allocations = test::GetAllocationCount() - AllocationsBefore,
    };
}

// The smallest of several rounds: loading threads may still allocate during one of them.
template <typename WorkType>
WorkCount CountRepeatedWork(const world::World& World, WorkType&& Work) {
    WorkCount Smallest;
    for (u32 Round = 0; Round < 5; ++Round) {
        const WorkCount Count = CountWork(World, Work);
        Smallest.VisitedEntities = std::min(Smallest.VisitedEntities, Count.VisitedEntities);
        Smallest.Allocations = std::min(Smallest.Allocations, Count.Allocations);
    }
    return Smallest;
}

void WriteEnemyPrefab(const std::filesystem::path& GameContent, std::string_view BodyComponents) {
    std::filesystem::create_directories(GameContent / "prefabs");
    std::ofstream(GameContent / "prefabs" / "enemy.prefab.json") << MakeEnemyPrefab(BodyComponents);
}

std::vector<world::EntityRef> SpawnEnemies(world::World& World, u32 EnemyCount) {
    constexpr u32 EnemiesPerRow = 50;
    constexpr f64 SpacingM = 3.0;
    std::vector<world::EntityRef> Enemies;
    for (u32 Index = 0; Index < EnemyCount; ++Index) {
        const u32 Row = Index / EnemiesPerRow;
        const u32 Column = Index % EnemiesPerRow;
        Enemies.push_back(World.GetCommands().SpawnPrefab(
            core::PrefabPath("game://prefabs/enemy.prefab.json"),
            world::PrefabSpawnOptions{
                .Position = core::WorldPosition64{Column * SpacingM, 0.0, Row * SpacingM},
                .Name = {},
                .RootSetters = {},
            }
        ));
    }
    return Enemies;
}

CrowdWork CountCrowdWork(std::string_view BodyComponents, u32 EnemyCount) {
    const test::ScopedTemporaryDirectory Game("plana_work_counts");
    WriteEnemyPrefab(Game.Path, BodyComponents);
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-work-counts");
    Config.GameContentRootDirectory = Game.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const auto StepOnce = [&Engine] {
        REQUIRE(Engine.StepFrames(1) == 1);
    };
    StepOnce();

    std::vector<world::EntityRef> Enemies;
    CrowdWork Work;
    Work.SpawnTick = CountWork(World, [&] {
        Enemies = SpawnEnemies(World, EnemyCount);
        StepOnce();
    });
    REQUIRE(Engine.StepFrames(5) == 5);
    REQUIRE(World.GetAliveEntityCount() >= usize{EnemyCount} * 2u);

    Work.Tick = CountRepeatedWork(World, StepOnce);
    REQUIRE(Engine.BuildWorldRenderScene({.WaitForAssets = true}).Objects.size() == usize{EnemyCount} * 2u);
    Work.RenderScene = CountRepeatedWork(World, [&Engine] {
        REQUIRE_FALSE(Engine.BuildWorldRenderScene({.WaitForAssets = false}).Objects.empty());
    });

    Work.DespawnTick = CountWork(World, [&] {
        for (const world::EntityRef& Enemy : Enemies) {
            World.GetCommands().Despawn(World.Resolve(Enemy));
        }
        StepOnce();
    });
    REQUIRE(World.GetAliveEntityCount() < EnemyCount);
    Engine.Shutdown();
    return Work;
}

// Four times the enemies may cost five times the work: a search through the crowd for each enemy costs up to sixteen.
void CheckWorkGrowsWithCrowd(std::string_view Phase, const WorkCount& Small, const WorkCount& Large) {
    INFO(Phase << ": something in this phase goes through the whole crowd once per enemy");
    CHECK(Large.VisitedEntities <= Small.VisitedEntities * 5u);
    CHECK(Large.Allocations <= Small.Allocations * 5u);
}

void CheckCrowdWorkGrowsWithCrowd(std::string_view BodyComponents) {
    const CrowdWork Small = CountCrowdWork(BodyComponents, 250);
    const CrowdWork Large = CountCrowdWork(BodyComponents, 1000);
    CheckWorkGrowsWithCrowd("spawn tick", Small.SpawnTick, Large.SpawnTick);
    CheckWorkGrowsWithCrowd("tick", Small.Tick, Large.Tick);
    CheckWorkGrowsWithCrowd("render scene", Small.RenderScene, Large.RenderScene);
    CheckWorkGrowsWithCrowd("despawn tick", Small.DespawnTick, Large.DespawnTick);
}

#if PLANA_TEST_COUNTS_ALLOCATIONS
void CheckEnemiesAllocateNothing(std::string_view BodyComponents) {
    constexpr u32 FewEnemies = 1000;
    constexpr u32 ManyEnemies = 5000;
    const CrowdWork Few = CountCrowdWork(BodyComponents, FewEnemies);
    const CrowdWork Many = CountCrowdWork(BodyComponents, ManyEnemies);
    REQUIRE(Few.SpawnTick.Allocations > FewEnemies);
    // A list that grows with the crowd allocates a few times more; anything allocated per enemy goes over this.
    constexpr u64 AllowedAllocations = (ManyEnemies - FewEnemies) / 10u;
    CHECK(Many.Tick.Allocations <= Few.Tick.Allocations + AllowedAllocations);
    CHECK(Many.RenderScene.Allocations <= Few.RenderScene.Allocations + AllowedAllocations);
}
#endif

}  // namespace

TEST_CASE("Four times the enemies cost about four times the work", "[runtime][work_count]") {
    CheckCrowdWorkGrowsWithCrowd(CapsuleBody);
}

TEST_CASE("Four times the animated enemies cost about four times the work", "[runtime][work_count]") {
#if defined(PLANA_HAS_COOKER)
    CheckCrowdWorkGrowsWithCrowd(AnimatedBody);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Enemies that are only there allocate nothing in a tick or a render scene", "[runtime][work_count]") {
#if PLANA_TEST_COUNTS_ALLOCATIONS
    CheckEnemiesAllocateNothing(CapsuleBody);
#else
    SKIP("Allocations are not counted in sanitizer and MSVC debug builds");
#endif
}

TEST_CASE("Animated enemies allocate nothing in a tick or a render scene", "[runtime][work_count]") {
#if PLANA_TEST_COUNTS_ALLOCATIONS && defined(PLANA_HAS_COOKER)
    CheckEnemiesAllocateNothing(AnimatedBody);
#else
    SKIP("Built without the cooker, or allocations are not counted in this build");
#endif
}

TEST_CASE("Animated enemies that share a graph allocate nothing in a tick or a render scene", "[runtime][work_count]") {
#if PLANA_TEST_COUNTS_ALLOCATIONS && defined(PLANA_HAS_COOKER)
    CheckEnemiesAllocateNothing(GraphBody);
#else
    SKIP("Built without the cooker, or allocations are not counted in this build");
#endif
}

TEST_CASE("Enemies that have been drawn upload nothing new to the GPU", "[runtime][render][gpu][work_count]") {
#if defined(PLANA_HAS_COOKER)
    const test::ScopedTemporaryDirectory Game("plana_upload_counts");
    WriteEnemyPrefab(Game.Path, AnimatedBody);
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-upload-counts", {}, 160, 120);
    Config.GameContentRootDirectory = Game.Path.string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping upload count test");
    }
    const rhi::Device& Device = Engine.TryGetRenderer()->GetDevice();
    REQUIRE(SpawnEnemies(Engine.GetWorld(), 4).size() == 4u);
    render::ImageRgba8 Image;
    const u64 UploadsBeforeEnemies = Device.GetUploadCount();
    REQUIRE(Engine.StepFrames(1) == 1);
    REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
    REQUIRE(Device.GetUploadCount() > UploadsBeforeEnemies);
    REQUIRE(Engine.StepFrames(5) == 5);

    // The enemies still walk and drift: what changes every frame goes through mapped memory.
    const u64 UploadsBefore = Device.GetUploadCount();
    REQUIRE(Engine.StepFrames(5) == 5);
    CHECK(Device.GetUploadCount() == UploadsBefore);
    Engine.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}
