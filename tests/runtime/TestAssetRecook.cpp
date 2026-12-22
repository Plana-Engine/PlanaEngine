#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("A game's source files get the keys its build gives them", "[runtime][asset]") {
    using runtime::FindGameCookKey;
    CHECK(FindGameCookKey("models/rock.glb") == "game://models/rock");
    CHECK(FindGameCookKey("models/rock/rock.gltf") == "game://models/rock/rock");
    CHECK(FindGameCookKey("ui/Icon.PNG") == "game://ui/Icon");
    CHECK(FindGameCookKey("materials/wet.stone.material.json") == "game://materials/wet.stone");
    CHECK(FindGameCookKey("audio/step.wav") == "game://audio/step.wav");
    CHECK(FindGameCookKey("videos/intro.mp4") == "game://videos/intro");
    for (const std::string_view NotCooked :
         {"scenes/a.scene.json", "models/rock.cook.json", "models/rock.bin", "local/a.png", "cooked/a.png", "README"}) {
        INFO(NotCooked);
        CHECK_FALSE(FindGameCookKey(NotCooked).has_value());
    }
}

TEST_CASE("A .gltf lists the files it reads", "[runtime][asset]") {
    const test::ScopedTemporaryDirectory Folder("plana_gltf_files");
    std::ofstream(Folder.Path / "a.gltf") << R"({"buffers": [{"uri": "a%20b.bin"}, {"byteLength": 4}],
        "images": [{"uri": "../t.png"}, {"uri": "data:image/png;base64,AA"}, {"uri": "../t.png"}]})";
    CHECK(
        test::ValueOf(runtime::ListGltfFiles(Folder.Path / "a.gltf")) == std::vector<std::string>{"a b.bin", "../t.png"}
    );
    std::ofstream(Folder.Path / "b.gltf") << "not json";
    CHECK(test::FailureMessage(runtime::ListGltfFiles(Folder.Path / "b.gltf")).find("not JSON") != std::string::npos);
}

#if defined(PLANA_HAS_COOKER)

namespace {

constexpr std::string_view FloorKey = "game://models/floor/floor";
constexpr std::string_view PaintKey = "game://materials/paint";

class RecookSession {
public:
    explicit RecookSession(runtime::GraphicsMode Graphics) {
        // The build cooks a game's first assets; here the running engine does.
        std::filesystem::create_directories(Game.Path / "models" / "floor");
        std::filesystem::create_directories(Game.Path / "materials");
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-asset-recook";
        Config.Graphics = Graphics;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = Game.Path.string();
        Config.EnableAssetRecook = true;
        Config.Window.Width = 64;
        Config.Window.Height = 64;
        Started = Engine.Initialize(Config).has_value();
        if (Started) {
            Engine.ClearWorldScene("asset_recook");
        }
    }
    ~RecookSession() {
        Engine.Shutdown();
    }
    RecookSession(const RecookSession&) = delete;
    RecookSession& operator=(const RecookSession&) = delete;

    // A floor of Quads 10 m squares, one above the other from HeightM up.
    void WriteFloor(f32 HeightM, u32 Quads = 1) const {
        std::vector<f32> Corners;
        std::vector<u32> Indices;
        for (u32 Quad = 0; Quad < Quads; ++Quad) {
            const f32 Y = HeightM + static_cast<f32>(Quad);
            for (const f32 Value : {-5.0f, Y, -5.0f, -5.0f, Y, 5.0f, 5.0f, Y, 5.0f, 5.0f, Y, -5.0f}) {
                Corners.push_back(Value);
            }
            for (const u32 Corner : {0u, 1u, 2u, 0u, 2u, 3u}) {
                Indices.push_back(Quad * 4u + Corner);
            }
        }
        const std::filesystem::path Folder = Game.Path / "models" / "floor";
        WriteBytes(Folder / "corners.bin", core::BytesOfArray(Corners));
        WriteBytes(Folder / "indices.bin", core::BytesOfArray(Indices));
        std::ofstream(Folder / "floor.gltf") << std::format(
            R"({{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], "nodes": [{{"mesh": 0}}],
            "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0}}, "indices": 1}}]}}],
            "buffers": [{{"uri": "corners.bin", "byteLength": {0}}}, {{"uri": "indices.bin", "byteLength": {1}}}],
            "bufferViews": [{{"buffer": 0, "byteLength": {0}}}, {{"buffer": 1, "byteLength": {1}}}],
            "accessors": [{{"bufferView": 0, "componentType": 5126, "count": {2}, "type": "VEC3",
                "min": [-5, -100, -5], "max": [5, 100, 5]}},
                {{"bufferView": 1, "componentType": 5125, "count": {3}, "type": "SCALAR"}}]}})",
            Corners.size() * sizeof(f32),
            Indices.size() * sizeof(u32),
            Corners.size() / 3u,
            Indices.size()
        );
    }

    void WritePaint(u8 SizePixels, u8 Red) const {
        std::vector<u8> Tga{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, SizePixels, 0, SizePixels, 0, 24, 0};
        for (u32 Pixel = 0; Pixel < u32{SizePixels} * SizePixels; ++Pixel) {
            Tga.insert(Tga.end(), {u8{0}, u8{0}, Red});
        }
        WriteBytes(Game.Path / "materials" / "paint.tga", Tga);
    }

    static void WriteBytes(const std::filesystem::path& Path, std::span<const u8> Bytes) {
        std::ofstream(Path, std::ios::binary)
            .write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
    }

    // The scan and the cooker run in wall time, beside the frames.
    [[nodiscard]] bool StepUntil(const std::function<bool()>& Done) {
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!Done()) {
            if (std::chrono::steady_clock::now() > Deadline || !Engine.StepFrame()) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }

    [[nodiscard]] bool StepUntilCooked(u64 Count) {
        return StepUntil([&] {
                   return Engine.Inspect()["hot_reload"]["asset_cooking"]["cooked"] == core::Json(Count);
               }) &&
            Engine.StepFrame();
    }

    [[nodiscard]] f64 FloorHeightM() const {
        const physics::RaycastHit Hit = Engine.GetPhysicsWorld().RaycastClosest(
            {.Origin = {0.5, 50.0, 0.25}, .Direction = -core::Axis::Up, .MaxDistance = 100.0}
        );
        return Hit.Hit ? 50.0 - Hit.Distance : -1000.0;
    }

    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory Game{"plana_asset_recook"};
    runtime::Runtime Engine;
    bool Started = false;
};

}  // namespace

TEST_CASE("A changed model and texture are cooked and swapped while the game runs", "[runtime][asset][cooker]") {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    asset::AssetManager& Assets = Session.Engine.GetAssetManager();
    const auto TopRed = [&] {
        const asset::TextureLease Paint = Assets.LoadTextureSync(PaintKey);
        const asset::TextureAssetPtr Texture = Assets.GetTexture(Paint.Get());
        return Texture != nullptr ? i32{Texture->Mips.front().Pixels.front()} : -1;
    };

    // The game has no cooked asset yet, so this also starts watching its manifest.
    Session.WriteFloor(1.0f);
    Session.WritePaint(4, 200);
    REQUIRE(Session.StepUntilCooked(2u));
    CHECK(TopRed() == 200);
    const asset::TextureLease OldPaint = Assets.LoadTextureSync(PaintKey);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Floor = World.Spawn("floor");
    World.AddOrReplace<world::TransformComponent>(Floor);
    World.AddOrReplace<physics::ColliderComponent>(
        Floor,
        physics::ColliderComponent{
            .Shape = physics::ColliderShapeKind::StaticTriangleMesh,
            .MeshAssetPath = core::MeshPath(std::string(FloorKey)),
        }
    );
    REQUIRE(Session.Engine.StepFrames(2) == 2);
    CHECK(Session.FloorHeightM() == Catch::Approx(1.0).margin(0.01));

    // Only a file the .gltf reads and the image change.
    const std::filesystem::path Gltf = Session.Game.Path / "models" / "floor" / "floor.gltf";
    const auto GltfTime = std::filesystem::last_write_time(Gltf);
    Session.WriteFloor(3.0f);
    std::filesystem::last_write_time(Gltf, GltfTime);
    Session.WritePaint(4, 90);
    REQUIRE(Session.StepUntil([&] {
        return Session.FloorHeightM() > 2.0 &&
            Assets.GetTextureState(OldPaint.Get()) == asset::AssetLoadState::Unloaded;
    }));
    CHECK(Session.FloorHeightM() == Catch::Approx(3.0).margin(0.01));
    CHECK(TopRed() == 90);

    // A file the cooker refuses keeps the old asset, and a later good one is taken.
    RecookSession::WriteBytes(Session.Game.Path / "materials" / "paint.tga", std::vector<u8>{1, 2, 3});
    const auto Failed = [&] {
        core::Json State;
        CHECK(Session.Engine.InspectEngineState("hot_reload", State));
        return core::Json(State["failed"]);
    };
    REQUIRE(Session.StepUntil([&] {
        return !Failed().IsEmpty();
    }));
    CHECK(Failed()[0]["path"] == core::Json("game://materials/paint.tga"));
    CHECK(core::ToCompactJsonText(Failed()[0]["error"]).contains("unknown image type"));
    CHECK(TopRed() == 90);
    Session.WritePaint(4, 30);
    REQUIRE(Session.StepUntil([&] {
        return TopRed() == 30;
    }));
    CHECK(Failed().IsEmpty());
}

TEST_CASE("A swapped asset replaces its GPU copy", "[runtime][asset][cooker][gpu]") {
    RecookSession Session(runtime::GraphicsMode::Enabled);
    if (!Session.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 device for the asset swap test");
    }
    runtime::Runtime& Engine = Session.Engine;
    asset::AssetManager& Assets = Engine.GetAssetManager();
    render::Renderer& Renderer = *Engine.TryGetRenderer();
    render::GpuAssetCache& Cache = Renderer.GetGpuAssetCache();
    const auto CountDrawnIndices = [&] {
        std::vector<render::GpuSubmeshDrawSlice> Slices;
        return Cache.ResolveCookedMesh(Assets, FloorKey, {}, true, Slices) ? Slices.front().IndexCount : 0u;
    };
    Session.WriteFloor(0.0f);
    Session.WritePaint(4, 200);
    REQUIRE(Session.StepUntilCooked(2u));

    const u32 OldTexture = Cache.ResolveTexture(Assets, PaintKey, true);
    REQUIRE(OldTexture != rhi::Device::InvalidBindlessIndex);
    CHECK(Cache.ResolveTexture(Assets, PaintKey, true) == OldTexture);
    CHECK(CountDrawnIndices() == 6u);
    CHECK(test::ValueOf(Renderer.ResolveUiImage(PaintKey)).WidthPixels == 4u);
    const core::Json Before = Cache.Inspect();

    Session.WriteFloor(0.0f, 3u);
    Session.WritePaint(8, 90);
    REQUIRE(Session.StepUntil([&] {
        return test::ValueOf(Renderer.ResolveUiImage(PaintKey)).WidthPixels == 8u && CountDrawnIndices() == 18u;
    }));
    CHECK(Cache.ResolveTexture(Assets, PaintKey, true) != OldTexture);
    const core::Json After = Cache.Inspect();
    CHECK(After["cached_textures"] == Before["cached_textures"]);
    CHECK(After["cached_meshes"] == Before["cached_meshes"]);
    CHECK(Engine.StepFrames(3) == 3);
}

#endif
