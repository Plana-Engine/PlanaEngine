#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* SandboxScene = "engine://scenes/default_sandbox.scene.json";
constexpr const char* LookdevScene = "engine://scenes/lookdev_day.scene.json";

struct ResidentAssets {
    u64 CpuMeshes = 0;
    u64 CpuTextures = 0;
    u64 GpuMeshes = 0;
    u64 GpuTextures = 0;

    bool operator==(const ResidentAssets&) const = default;
};

ResidentAssets CountResidentAssets(runtime::Runtime& Engine) {
    const core::Json Cpu = Engine.GetAssetManager().Inspect();
    const core::Json Gpu = Engine.TryGetRenderer()->GetGpuAssetCache().Inspect();
    REQUIRE(Cpu["alive_meshes"].IsNumber());
    REQUIRE(Cpu["alive_textures"].IsNumber());
    REQUIRE(Gpu["cached_meshes"].IsNumber());
    REQUIRE(Gpu["cached_textures"].IsNumber());
    return ResidentAssets{
        .CpuMeshes = Cpu["alive_meshes"].AsU64().value_or(0),
        .CpuTextures = Cpu["alive_textures"].AsU64().value_or(0),
        .GpuMeshes = Gpu["cached_meshes"].AsU64().value_or(0),
        .GpuTextures = Gpu["cached_textures"].AsU64().value_or(0),
    };
}

}  // namespace

TEST_CASE("A scene load drops the assets nothing holds once the next frame ends", "[runtime][scene][asset]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-scene-asset-release", SandboxScene)));
    REQUIRE(Engine.StepFrame());

    asset::AssetManager& Assets = Engine.GetAssetManager();
    asset::MeshLease Kept = Assets.LoadMeshSync("engine://models/lookdev_kit/lookdev_kit.gltf/mesh_0");
    asset::MeshLease Dropped = Assets.LoadMeshSync("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
    REQUIRE(Assets.GetState(Kept.Get()) == asset::AssetLoadState::Ready);
    REQUIRE(Assets.GetState(Dropped.Get()) == asset::AssetLoadState::Ready);
    const asset::MeshAssetHandle DroppedHandle = Dropped.Get();
    Dropped.Reset();

    REQUIRE(Engine.StepFrame());
    CHECK(Assets.GetState(DroppedHandle) == asset::AssetLoadState::Ready);
    REQUIRE(Engine.LoadScene(SandboxScene));
    REQUIRE(Engine.StepFrame());
    CHECK(Assets.GetState(DroppedHandle) == asset::AssetLoadState::Unloaded);
    CHECK(Assets.GetState(Kept.Get()) == asset::AssetLoadState::Ready);
}

TEST_CASE("Loading scenes back and forth keeps only what the current scene draws", "[runtime][scene][asset][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(test::MakeGpuSceneConfig("plana-scene-asset-release-gpu", LookdevScene))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping scene asset release test");
    }
    REQUIRE(Engine.StepFrames(2) == 2);
    const ResidentAssets Lookdev = CountResidentAssets(Engine);
    REQUIRE(Lookdev.GpuMeshes > 0u);
    REQUIRE(Lookdev.GpuTextures > 0u);

    REQUIRE(Engine.LoadScene(SandboxScene));
    REQUIRE(Engine.StepFrames(2) == 2);
    const ResidentAssets Sandbox = CountResidentAssets(Engine);
    CHECK(Sandbox.GpuMeshes < Lookdev.GpuMeshes);
    CHECK(Sandbox.GpuTextures < Lookdev.GpuTextures);
    CHECK(Sandbox.CpuMeshes < Lookdev.CpuMeshes);
    CHECK(Sandbox.CpuTextures < Lookdev.CpuTextures);

    REQUIRE(Engine.LoadScene(LookdevScene));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(CountResidentAssets(Engine) == Lookdev);
    REQUIRE(Engine.LoadScene(SandboxScene));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(CountResidentAssets(Engine) == Sandbox);
}

TEST_CASE("A scene load keeps what the scene holds but does not draw yet", "[runtime][scene][asset][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(test::MakeGpuSceneConfig("plana-scene-asset-keep-hidden", LookdevScene))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping scene asset release test");
    }
    REQUIRE(Engine.StepFrames(2) == 2);
    const ResidentAssets Drawn = CountResidentAssets(Engine);

    REQUIRE(Engine.LoadScene(LookdevScene));
    world::World& LiveWorld = Engine.GetWorld();
    std::vector<world::EntityId> Meshes;
    LiveWorld.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent&) {
        Meshes.push_back(Entity);
    });
    REQUIRE_FALSE(Meshes.empty());
    for (const world::EntityId Entity : Meshes) {
        LiveWorld.AddOrReplace<world::VisibilityComponent>(
            Entity,
            world::VisibilityComponent{.Value = world::Visibility::Hidden}
        );
    }
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(CountResidentAssets(Engine) == Drawn);
}
