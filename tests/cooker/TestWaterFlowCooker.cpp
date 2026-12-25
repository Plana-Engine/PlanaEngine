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
#include "plana/core/JobSystem.h"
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
constexpr std::string_view ChannelWater = R"({"terrain": "game://models/channel", "cell_size_m": 0.25,
    "sources": [{"position_xz_m": [-2.0, -1.5], "radius_m": 0.8, "flow_cubic_m_per_sec": 0.6}]})";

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
constexpr std::string_view DriftScene = R"({"schema_version": 5, "scene_name": "drift", "entities": [
    {"name": "Channel", "components": {"Transform": {},
        "Collider": {"shape": "StaticTriangleMesh", "mesh_asset_path": "game://models/channel/mesh_0"}}},
    {"name": "River", "components": {"Transform": {}, "River": {"flow": "game://water/channel"}}},
    {"name": "Pool", "components": {"Transform": {"position": [-2, 0.1, -20]},
        "StillWater": {"half_extents_xz_m": [10, 10], "depth_m": 6}}},
    {"name": "Box1", "components": {"Transform": {"position": [-1.2, 1.5, -2.5], "scale": [0.3, 0.3, 0.3]},
        "Collider": {}, "RigidBody": {"mass_kg": 12}}},
    {"name": "Box2", "components": {"Transform": {"position": [-1.3, 1.9, -2.6], "scale": [0.2, 0.2, 0.2]},
        "Collider": {}, "RigidBody": {"mass_kg": 3}}},
    {"name": "Box3", "components": {"Transform": {"position": [-2.8, 1.5, -3.5], "scale": [0.25, 0.25, 0.25]},
        "Collider": {}, "RigidBody": {"mass_kg": 8}}},
    {"name": "Person", "components": {"Transform": {"position": [-2.8, 0.6, -2.2]},
        "Ragdoll": {"auto_recover_when_settled": false}, "Animator": {},
        "Mesh": {"mesh_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/mesh_0"},
        "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_blend_space.animgraph.json"},
        "SkinnedMesh": {"avatar_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/avatar",
            "skeleton_asset_path": "engine://models/ual_mannequin/ual_mannequin.glb/skeleton"}}}]})";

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

TEST_CASE("A baked river runs down its channel and around a rock", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    const cooker::WaterFlowDescription Description{
        .Terrain = "game://models/channel",
        .CellSizeM = 0.25f,
        .Sources = {{.PositionXzM = {2.0f, 1.5f}, .RadiusM = 0.8f, .FlowCubicMPerSec = 0.6f}},
    };
    const core::Result<cooker::BakedWaterFlow> Baked = cooker::BakeWaterFlow(Description, MakeChannel(), Jobs);
    REQUIRE(Baked);
    const asset::WaterFlowMap& Map = Baked->Map;
    CHECK(Map.Header.CellCountX == 16u);
    CHECK(Map.Header.CellCountZ == 40u);

    const asset::WaterFlowSample Downstream = SampleWet(Map, {2.0f, 8.0f});
    CHECK(Downstream.VelocityXzMps.y > 0.3f);
    CHECK(Downstream.SurfaceHeightM == Catch::Approx(0.1f + Downstream.DepthM).margin(0.02));

    const asset::WaterFlowSample BesideRock = SampleWet(Map, {1.0f, 4.5f});
    const asset::WaterFlowSample BehindRock = SampleWet(Map, {2.0f, 5.3f});
    CHECK(BesideRock.VelocityXzMps.y > 2.0f * std::abs(BehindRock.VelocityXzMps.y));

    f32 LargestFoam = 0.0f;
    for (const asset::WaterFlowCell& Cell : Map.Cells) {
        CHECK((Cell.Foam >= 0.0f && Cell.Foam <= 1.0f));
        CHECK((Cell.DepthM > 0.0f || Cell.Foam == 0.0f));
        LargestFoam = std::max(LargestFoam, Cell.Foam);
    }
    CHECK(LargestFoam > 0.1f);  // around the rock

    CHECK_FALSE(asset::SampleWaterFlow(Map, {2.0f, 4.5f}));  // on the rock
    CHECK_FALSE(asset::SampleWaterFlow(Map, {0.25f, 8.0f}));  // on the bank
    CHECK_FALSE(asset::SampleWaterFlow(Map, {2.0f, 11.0f}));
    CHECK_FALSE(asset::SampleWaterFlow(Map, {-1.0f, 8.0f}));
}

TEST_CASE("The cooker bakes a .water.json over a cooked terrain model", "[cooker][water]") {
    const test::ScopedTemporaryDirectory Temporary("plana_water_flow");
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    const std::filesystem::path Water = Temporary.Path / "channel.water.json";
    plana::test::WriteBytes(Water, ChannelWater);

    CHECK(RunCooker(Water, Cooked, "game://water/channel") == 1);  // the terrain is not cooked yet
    plana::test::WriteTerrainModel(Temporary.Path, "channel", MakeChannel());
    REQUIRE(RunCooker(Temporary.Path / "channel.gltf", Cooked, "game://models/channel") == 0);

    const cooker::WaterFlowCookOptions Options{.LogicalKey = "game://water/channel"};
    const core::Result<cooker::WaterFlowCookSummary> First =
        cooker::CookWaterFlowFile(Water.string(), Cooked.string(), Options);
    REQUIRE(First);
    CHECK_FALSE(First->SkippedUpToDate);

    core::JobSystem Jobs;
    Jobs.Initialize();
    platform::VirtualFileSystem Files;
    Files.Initialize();
    Files.MountDirectory("cooked", Cooked.string(), 1000);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Files, Jobs));
    const asset::MeshLease SurfaceLease = Assets.LoadMeshSync("game://water/channel/surface");
    const asset::MeshAssetPtr Surface = Assets.GetMesh(SurfaceLease.Get());
    REQUIRE(Surface != nullptr);
    REQUIRE(Surface->ExtraVertices.size() == Surface->Vertices.size());
    for (usize Index = 0; Index < Surface->Vertices.size(); ++Index) {
        CHECK(Surface->Vertices[Index].Normal[1] > 0.0f);
        CHECK(Surface->ExtraVertices[Index].Uv1[1] < 0.5f);  // no corner runs up the channel faster than an eddy
    }

    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Temporary.Path / First->CookedRelativePath);
    REQUIRE(Bytes);
    const core::Result<asset::WaterFlowMap> Map = asset::ReadWaterFlowMap(*Bytes);
    REQUIRE(Map);
    const asset::WaterFlowSample Downstream = SampleWet(*Map, {-2.0f, -8.0f});
    CHECK(Downstream.VelocityXzMps.y < -0.3f);

    const std::span<const u8> CutShort = std::span<const u8>(*Bytes).first(Bytes->size() - 64u);
    CHECK_FALSE(asset::ReadWaterFlowMap(CutShort));
    CHECK_FALSE(asset::ReadWaterFlowMap({}));

    const core::Result<cooker::WaterFlowCookSummary> Again =
        cooker::CookWaterFlowFile(Water.string(), Cooked.string(), Options);
    REQUIRE(Again);
    CHECK(Again->SkippedUpToDate);
    CHECK(Again->CookedRelativePath == First->CookedRelativePath);

    const core::Result<std::vector<u8>> ManifestBytes = platform::ReadFileBytes(First->ManifestPath);
    REQUIRE(ManifestBytes);
    const core::Result<core::Json> Manifest =
        core::Json::Parse(std::string(ManifestBytes->begin(), ManifestBytes->end()));
    REQUIRE(Manifest);
    const std::string* const SurfacePath = (*Manifest)["assets"][First->SurfaceMeshKey]["cooked_path"].AsString();
    REQUIRE(SurfacePath != nullptr);
    REQUIRE(std::filesystem::remove(Temporary.Path / *SurfacePath));
    const core::Result<cooker::WaterFlowCookSummary> WithoutSurface =
        cooker::CookWaterFlowFile(Water.string(), Cooked.string(), Options);
    REQUIRE(WithoutSurface);
    CHECK_FALSE(WithoutSurface->SkippedUpToDate);
}

TEST_CASE("The banks of a river are wet a little above the water and less the farther they are", "[water]") {
    asset::WaterFlowMap Map{.Header = {.CellCountX = 5, .CellCountZ = 3, .CellSizeM = 2.0f, .MinXM = -4.0f}};
    Map.Cells.assign(15, asset::WaterFlowCell{.SurfaceHeightM = 9.0f});
    CHECK_FALSE(asset::FindRiverBanks(Map));
    Map.Cells[6] = {.SurfaceHeightM = 1.0f, .DepthM = 1.0f};
    Map.Cells[8] = {.SurfaceHeightM = 3.0f, .DepthM = 0.5f};
    const std::optional<asset::RiverBanks> Banks = asset::FindRiverBanks(Map);
    if (!Banks) {
        FAIL("a map with water has no banks");
        return;
    }
    CHECK(Banks->MinM == core::Vec3{-4.0f, 0.0f, 0.0f});
    CHECK(Banks->MaxM.x == 6.0f);
    CHECK(Banks->MaxM.y > 3.0f);
    const auto HeightM = [&](usize Cell) {
        return (0.5f + (0.5f * Banks->WetHeights[Cell])) * Banks->MaxM.y;
    };
    CHECK(HeightM(6) == Catch::Approx(1.0f));
    CHECK(HeightM(8) == Catch::Approx(3.0f));
    CHECK(HeightM(7) == Catch::Approx(2.5f));
    // From the higher water, around the lower.
    CHECK(HeightM(5) == Catch::Approx(3.0f - (0.5f * (1.0f + (2.0f * std::sqrt(2.0f))))));
    CHECK(HeightM(4) == Catch::Approx(3.0f - (0.5f * std::sqrt(2.0f))));
    CHECK(HeightM(10) == Catch::Approx(3.0f - (0.5f * (2.0f + std::sqrt(2.0f)))));
}

TEST_CASE("What stands in a river is dark up to the water", "[cooker][water][render][shader]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_river_banks");
    CookChannel(Game.Path);
    // Smooth surfaces soak up no water.
    plana::test::WriteBytes(Game.Path / "rough.material.json", R"({"schema_version": 1, "roughness": 0.9})");
    REQUIRE(RunCooker(Game.Path / "rough.material.json", Game.Path / "cooked", "game://materials/rough") == 0);
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-river-banks", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = Game.Path.string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the river bank test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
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

TEST_CASE("A river carries a floating body down the channel it was baked in", "[cooker][water][physics][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_water_drift");
    CookChannel(Game.Path);

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-water-drift");
    Config.GameContentRootDirectory = Game.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();

    // Turned to run down +X, high above the origin.
    const world::EntityId River = World.Spawn("River");
    const core::Quat Turn = glm::angleAxis(-glm::half_pi<f32>(), core::Axis::Up);
    World.AddOrReplace<world::TransformComponent>(
        River,
        world::TransformComponent{.Position = {100.0, 50.0, 0.0}, .Rotation = Turn}
    );
    World.AddOrReplace<water::RiverComponent>(River).Flow = core::WaterFlowPath("game://water/channel");
    Engine.StepFrames(1);

    const water::WaterInfo Upstream = FindWet(World, core::WorldPosition64{106.0, 50.5, -2.0});
    CHECK(Upstream.Water == River);
    CHECK(Upstream.VelocityMps.x > 0.3f);
    CHECK(Upstream.Surface.Y > 50.0);

    const world::EntityId Box = World.Spawn("Box");
    World.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Position = {106.0, 50.5, -2.0}});
    World.AddOrReplace<physics::ColliderComponent>(Box).HalfExtentsM = {0.1f, 0.1f, 0.1f};
    World.AddOrReplace<physics::RigidBodyComponent>(Box).MassKg = 1.0f;
    const auto Position = [&] {
        const auto* const Transform = World.TryGet<world::TransformComponent>(Box);
        REQUIRE(Transform != nullptr);
        return Transform->Position;
    };
    u32 Ticks = 0;
    while (Position().X < 109.0 && Ticks < 60u * 20u) {
        Engine.StepFrames(1);
        ++Ticks;
    }
    CHECK(Position().X >= 109.0);
    const water::WaterInfo Under = FindWet(World, Position());
    CHECK(Position().Y == Catch::Approx(Under.Surface.Y + 0.075).margin(0.06));
}

TEST_CASE(
    "Boxes and a ragdoll drift the same every time, and after a rewind",
    "[cooker][water][physics][ragdoll][runtime][determinism][rewind]"
) {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_water_replay");
    CookChannel(Game.Path);
    std::filesystem::create_directories(Game.Path / "scenes");
    plana::test::WriteBytes(Game.Path / "scenes/drift.scene.json", DriftScene);

    constexpr u32 TicksPerPart = 60;
    constexpr usize Parts = 12;
    const auto Play = [&](u32 WorkerThreads, auto&& AfterPlay) {
        runtime::RuntimeConfig Config =
            test::MakeHeadlessConfig("plana-water-replay", "game://scenes/drift.scene.json");
        Config.GameContentRootDirectory = Game.Path.string();
        FallingPersonGameModule Module;
        Config.DeterministicClock = true;
        Config.WorkerThreads = WorkerThreads;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config, &Module));
        std::vector<std::string> Hashes;
        for (usize Part = 0; Part < Parts; ++Part) {
            Engine.StepFrames(TicksPerPart);
            Hashes.push_back(Engine.ComputeSimulationStateHash());
        }
        AfterPlay(Engine, Hashes);
        return Hashes;
    };

    const std::vector<std::string> First =
        Play(4, [&](runtime::Runtime& Engine, const std::vector<std::string>& Hashes) {
            const world::World& World = Engine.GetWorld();
            for (const std::string_view Name : {"Box1", "Box2", "Box3", "Person"}) {
                CAPTURE(Name);
                const auto* const Place = World.TryGet<world::TransformComponent>(World.FindEntityByName(Name));
                REQUIRE(Place != nullptr);
                CAPTURE(Place->Position.X, Place->Position.Y, Place->Position.Z);
                CHECK(Place->Position.Z < DriftStartZ - 1.0);
                CHECK(Place->Position.Y > -1.0);
            }

            // Once to boxes in the river, and once to a ragdoll that has drifted for a while.
            const f64 TickSec = Engine.GetConfig().GetFixedTimestepSec();
            for (const usize Back : {usize{4}, usize{8}}) {
                CAPTURE(Back);
                const core::Result<core::Json> Rewound =
                    Engine.RewindTo(static_cast<f64>(TicksPerPart * Back) * TickSec);
                REQUIRE(Rewound);
                CHECK(Rewound->Contains("from_keyframe_sec"));
                for (u32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
                    Engine.StepFrames(1);
                }
                REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
                CHECK(Engine.ComputeSimulationStateHash() == Hashes[Back - 1]);
                Engine.SetSimulationPaused(false);
                for (usize Part = Back; Part < Parts; ++Part) {
                    Engine.StepFrames(TicksPerPart);
                    CAPTURE(Part);
                    CHECK(Engine.ComputeSimulationStateHash() == Hashes[Part]);
                }
            }
        });
    const auto Nothing = [](runtime::Runtime&, const std::vector<std::string>&) {};
    CHECK(Play(4, Nothing) == First);
    CHECK(Play(1, Nothing) == First);
}

TEST_CASE("A water flow file with a mistake is refused", "[cooker][water]") {
    constexpr std::string_view Source = R"({"position_xz_m": [0, 0], "radius_m": 1, "flow_cubic_m_per_sec": 1})";
    CHECK(
        cooker::ParseWaterFlowDescription(
            std::format(R"({{"terrain": "game://a", "cell_size_m": 0.1, "sources": [{}]}})", Source)
        )
    );
    CHECK_FALSE(cooker::ParseWaterFlowDescription("{"));
    CHECK_FALSE(cooker::ParseWaterFlowDescription(R"({"terrain": "game://a", "cell_size_m": 0.1})"));
    CHECK_FALSE(
        cooker::ParseWaterFlowDescription(
            std::format(R"({{"terrain": "game://a", "cell_size_m": 0, "sources": [{}]}})", Source)
        )
    );
    CHECK_FALSE(
        cooker::ParseWaterFlowDescription(
            std::format(R"({{"terrain": "game://a", "cell_size_m": 0.1, "speed": 1, "sources": [{}]}})", Source)
        )
    );
    CHECK_FALSE(
        cooker::ParseWaterFlowDescription(
            R"({"terrain": "game://a", "cell_size_m": 0.1,
            "sources": [{"position_xz_m": [0, 0], "radius_m": 1, "flow_cubic_m_per_sec": -1}]})"
        )
    );
}

#endif
