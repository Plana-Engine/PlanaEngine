#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

using namespace plana;

#if defined(PLANA_HAS_COOKER)

namespace {

constexpr std::string_view FloorKey = "game://models/floor/floor.gltf";
constexpr std::string_view PaintKey = "game://materials/paint.tga";

class RecookSession {
public:
    explicit RecookSession(runtime::GraphicsMode Graphics) {
        Start(Graphics);
    }
    void Start(runtime::GraphicsMode Graphics) {
        // The build cooks a game's first assets; here the running engine does.
        std::filesystem::create_directories(Game.Path / "models" / "floor");
        std::filesystem::create_directories(Game.Path / "materials");
        std::filesystem::create_directories(Game.Path / "sounds");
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

    // What a person sees after closing the engine and starting it again.
    void Restart(const std::function<void()>& WhileClosed) {
        Engine.Shutdown();
        WhileClosed();
        Start(runtime::GraphicsMode::Off);
    }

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

    void WriteSound(f32 DurationSec) const {
        constexpr u32 SampleRate = 48000;
        const std::vector<u8> Samples(static_cast<usize>(DurationSec * f32{SampleRate}) * sizeof(i16));
        std::vector<u8> Wav;
        const auto PutText = [&Wav](std::string_view Text) {
            Wav.insert(Wav.end(), Text.begin(), Text.end());
        };
        const auto PutU32 = [&Wav](u32 Value) {
            for (const u32 Shift : {0u, 8u, 16u, 24u}) {
                Wav.push_back(static_cast<u8>(Value >> Shift));
            }
        };
        PutText("RIFF");
        PutU32(36u + static_cast<u32>(Samples.size()));
        PutText("WAVEfmt ");
        PutU32(16);
        PutU32(0x0001'0001u);  // PCM, one channel
        PutU32(SampleRate);
        PutU32(SampleRate * sizeof(i16));
        PutU32(0x0010'0002u);  // 2 bytes a frame, 16 bits a sample
        PutText("data");
        PutU32(static_cast<u32>(Samples.size()));
        Wav.insert(Wav.end(), Samples.begin(), Samples.end());
        WriteBytes(Game.Path / "sounds" / "beep.wav", Wav);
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
                   return Engine.Inspect()["HotReload"]["AssetCooking"]["Cooked"] == core::Json(Count);
               }) &&
            Engine.StepFrame();
    }

    [[nodiscard]] f64 FloorHeightM(f64 X = 0.5) const {
        const physics::RaycastHit Hit = Engine.GetPhysicsWorld().RaycastClosest(
            {.Origin = {X, 50.0, 0.25}, .Direction = -core::Axis::Up, .MaxDistance = 100.0}
        );
        return Hit.Hit ? 50.0 - Hit.Distance : -1000.0;
    }

    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory Game{"plana_asset_recook"};
    runtime::Runtime Engine;
    bool Started = false;
};

}  // namespace

TEST_CASE("A swapped asset replaces its GPU copy", "[runtime][asset][cooker][gpu]") {
    RecookSession Session(runtime::GraphicsMode::Required);
    if (!Session.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 device for the asset swap test");
    }
    runtime::Runtime& Engine = Session.Engine;
    asset::AssetManager& Assets = Engine.GetAssetManager();
    render::Renderer& Renderer = *Engine.TryGetRenderer();
    render::GpuAssetCache& Cache = Renderer.GetGpuAssetCache();
    const auto CountDrawnIndices = [&] {
        const auto Slices =
            Cache
                .ResolveCookedMesh(Assets, core::StringId::FromText(FloorKey), {}, render::MeshWinding::AsCooked, true);
        return !Slices.empty() ? Slices.front().IndexCount : 0u;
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
    CHECK(After["CachedTextures"] == Before["CachedTextures"]);
    CHECK(After["CachedMeshes"] == Before["CachedMeshes"]);
    CHECK(Engine.StepFrames(3) == 3);
}

#endif
