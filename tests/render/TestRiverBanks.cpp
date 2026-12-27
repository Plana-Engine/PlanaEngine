#if defined(PLANA_HAS_COOKER)

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestTerrainModel.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/WaterFlowMap.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/WaterFlowCooker.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

void AddQuad(
    std::vector<core::Vec3>& Triangles,
    const core::Vec3& A,
    const core::Vec3& B,
    const core::Vec3& C,
    const core::Vec3& D
) {
    Triangles.insert(Triangles.end(), {A, B, C, A, C, D});
}

void AddPlate(std::vector<core::Vec3>& Triangles, const core::Vec2& LowXz, const core::Vec2& HighXz, f32 Height) {
    AddQuad(
        Triangles,
        core::Vec3{LowXz.x, Height, LowXz.y},
        core::Vec3{LowXz.x, Height, HighXz.y},
        core::Vec3{HighXz.x, Height, HighXz.y},
        core::Vec3{HighXz.x, Height, LowXz.y}
    );
}

// A channel 3 m wide that falls from z = 0 to z = 10, closed at its head and on both sides, with a block in the middle.
std::vector<core::Vec3> MakeChannel() {
    std::vector<core::Vec3> Triangles;
    AddQuad(
        Triangles,
        core::Vec3{0.0f, 0.5f, 0.0f},
        core::Vec3{0.0f, 0.0f, 10.0f},
        core::Vec3{4.0f, 0.0f, 10.0f},
        core::Vec3{4.0f, 0.5f, 0.0f}
    );
    AddPlate(Triangles, core::Vec2{0.0f, 0.0f}, core::Vec2{0.5f, 10.0f}, 3.0f);
    AddPlate(Triangles, core::Vec2{3.5f, 0.0f}, core::Vec2{4.0f, 10.0f}, 3.0f);
    AddPlate(Triangles, core::Vec2{0.0f, 0.0f}, core::Vec2{4.0f, 0.5f}, 3.0f);
    AddPlate(Triangles, core::Vec2{1.5f, 4.0f}, core::Vec2{2.5f, 5.0f}, 2.0f);
    return Triangles;
}

water::WaterInfo FindWet(world::World& World, const core::WorldPosition64& Position) {
    const std::optional<water::WaterInfo> Water = water::FindWater(water::WaterWorld(World), Position);
    REQUIRE(Water.has_value());
    return Water.value_or(water::WaterInfo{});
}

asset::WaterFlowSample SampleWet(const asset::WaterFlowMap& Map, const core::Vec2& PositionXzM) {
    const std::optional<asset::WaterFlowSample> Sample = asset::SampleWaterFlow(Map, PositionXzM);
    CAPTURE(PositionXzM.x, PositionXzM.y);
    REQUIRE(Sample.has_value());
    return Sample.value_or(asset::WaterFlowSample{});
}

// A cooked model faces the other way than its glTF, so the head of the channel is at -Z.
constexpr std::string_view ChannelWater = R"({"Terrain": "game://models/channel", "CellSizeM": 0.25,
    "Sources": [{"PositionXzM": [-2.0, -1.5], "RadiusM": 0.8, "FlowCubicMPerSec": 0.6}]})";

i32 RunCooker(const std::filesystem::path& Input, const std::filesystem::path& Output, std::string_view Key) {
    const std::string InputText = Input.string();
    const std::string OutputText = Output.string();
    const std::array<std::string_view, 6> Arguments{"--input", InputText, "--output", OutputText, "--prefix", Key};
    return cooker::RunCookerCli(Arguments);
}

void CookChannel(const std::filesystem::path& Game) {
    const std::filesystem::path Cooked = Game / "cooked";
    plana::test::WriteTerrainModel(Game, "channel", MakeChannel());
    plana::test::WriteBytes(Game / "channel.water.json", ChannelWater);
    REQUIRE(RunCooker(Game / "channel.gltf", Cooked, "game://models/channel") == 0);
    REQUIRE(RunCooker(Game / "channel.water.json", Cooked, "game://water/channel") == 0);
}

// The river runs into a pool. Everything starts in the river before DriftStartZ, close enough together to touch.
constexpr f64 DriftStartZ = -3.5;
constexpr std::string_view DriftScene = R"({"SchemaVersion": 5, "SceneName": "drift", "Entities": [
    {"Name": "Channel", "Components": {"Transform": {},
        "Collider": {"Shape": "StaticTriangleMesh", "MeshAssetPath": "game://models/channel/mesh_0"}}},
    {"Name": "River", "Components": {"Transform": {}, "River": {"Flow": "game://water/channel"}}},
    {"Name": "Pool", "Components": {"Transform": {"Position": [-2, 0.1, -20]},
        "StillWater": {"HalfExtentsXzM": [10, 10], "DepthM": 6}}},
    {"Name": "Box1", "Components": {"Transform": {"Position": [-1.2, 1.5, -2.5], "Scale": [0.3, 0.3, 0.3]},
        "Collider": {}, "RigidBody": {"MassKg": 12}}},
    {"Name": "Box2", "Components": {"Transform": {"Position": [-1.3, 1.9, -2.6], "Scale": [0.2, 0.2, 0.2]},
        "Collider": {}, "RigidBody": {"MassKg": 3}}},
    {"Name": "Box3", "Components": {"Transform": {"Position": [-2.8, 1.5, -3.5], "Scale": [0.25, 0.25, 0.25]},
        "Collider": {}, "RigidBody": {"MassKg": 8}}},
    {"Name": "Person", "Components": {"Transform": {"Position": [-2.8, 0.6, -2.2]},
        "Ragdoll": {"AutoRecoverWhenSettled": false}, "Animator": {},
        "Mesh": {"MeshAssetPath": "engine://models/ual_mannequin/ual_mannequin.glb/mesh_0"},
        "AnimationGraphPlayer": {"Graph": "engine://animation_graphs/humanoid_blend_space.animgraph.json"},
        "SkinnedMesh": {"AvatarAssetPath": "engine://models/ual_mannequin/ual_mannequin.glb/avatar",
            "SkeletonAssetPath": "engine://models/ual_mannequin/ual_mannequin.glb/skeleton"}}}]})";

constexpr u64 FallTick = 300;

class FallingPersonGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "falling_person_test";
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "falling_person_test.fall", .Stage = world::SystemStage::Input}, Fall);
    }

private:
    using FallWorld = gameplay::GameWorld<
        world::Reads<world::FixedTime, physics::RagdollComponent>,
        world::Writes<>,
        world::Sends<physics::RagdollActivateRequest>>;

    static void Fall(FallWorld& World) {
        if (World.GetResource<world::FixedTime>().Tick != FallTick) {
            return;
        }
        World.Each<physics::RagdollComponent>([&](world::EntityId Entity, const physics::RagdollComponent&) {
            World.SendRequest(physics::RagdollActivateRequest{.Target = World.MakeRef(Entity)});
        });
    }
};

}  // namespace

TEST_CASE("What stands in a river is dark up to the water", "[cooker][water][render][shader]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_river_banks");
    CookChannel(Game.Path);
    // Smooth surfaces soak up no water.
    plana::test::WriteBytes(Game.Path / "rough.material.json", R"({"SchemaVersion": 1, "Roughness": 0.9})");
    REQUIRE(RunCooker(Game.Path / "rough.material.json", Game.Path / "cooked", "game://materials/rough") == 0);
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-river-banks", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = Game.Path.string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the river bank test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"AutoExposureEnabled", false}}));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Camera.IsValid());
    World.Set(Camera, world::TransformComponent{.Position = {-2.0, 50.55, -5.5}});
    auto Projection = World.Get<world::ProjectionComponent>(Camera);
    Projection.FovYDeg = core::Degrees{40.0f};
    World.AddOrReplace<world::ProjectionComponent>(Camera, Projection);
    const world::EntityId Box = World.Spawn("Box");
    World.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Position = {-2.0, 50.5, -8.0}});
    World.AddOrReplace<world::MeshComponent>(Box).MeshAssetPath = core::MeshPath{"engine://primitives/box"};
    World.AddOrReplace<world::MaterialOverrideComponent>(Box).MaterialAssetPath =
        core::MaterialPath{"game://materials/rough"};
    const world::EntityId River = World.Spawn("River");
    World.AddOrReplace<world::TransformComponent>(River, world::TransformComponent{.Position = {0.0, 50.0, 0.0}});
    World.AddOrReplace<water::RiverComponent>(River);

    const auto LookAtBox = [&] {
        REQUIRE(Engine.StepFrames(3) == 3);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        const auto GreenAt = [&Image](u32 Row) {
            return i32{Image.Pixels[((static_cast<usize>(Row) * Image.Width) + (Image.Width / 2u)) * 4u + 1u]};
        };
        // The front of the box 0.2 m and 0.9 m above its foot.
        return std::pair{GreenAt(Image.Height * 74u / 100u), GreenAt(Image.Height * 26u / 100u)};
    };
    const auto [DryFoot, DryTop] = LookAtBox();
    World.AddOrReplace<water::RiverComponent>(River).Flow = core::WaterFlowPath("game://water/channel");
    const auto [WetFoot, WetTop] = LookAtBox();
    CAPTURE(DryFoot, DryTop, WetFoot, WetTop);
    CHECK(WetFoot < DryFoot - 15);
    CHECK(std::abs(WetTop - DryTop) <= 2);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

#endif
