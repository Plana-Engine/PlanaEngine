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

TEST_CASE("The engine knows which files of a game its build cooks", "[runtime][asset]") {
    using runtime::IsCookedGameFile;
    for (const std::string_view Cooked :
         {"models/rock.glb",
          "models/rock/rock.gltf",
          "ui/Icon.PNG",
          "materials/wet.stone.material.json",
          "water/stream.water.json",
          "water/beach.shore.json",
          "audio/step.wav",
          "skies/noon.hdr",
          "lights/lamp.ies",
          "videos/intro.mp4"}) {
        INFO(Cooked);
        CHECK(IsCookedGameFile(Cooked));
    }
    for (const std::string_view NotCooked :
         {"scenes/a.scene.json",
          "models/rock.glb.cook.json",
          "models/rock.bin",
          "local/a.png",
          "cooked/a.png",
          "README"}) {
        INFO(NotCooked);
        CHECK_FALSE(IsCookedGameFile(NotCooked));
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
        Start(runtime::GraphicsMode::Disabled);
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
                   return Engine.Inspect()["hot_reload"]["asset_cooking"]["cooked"] == core::Json(Count);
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
            .MeshAssetPath = core::MeshPath(FloorKey),
        }
    );
    REQUIRE(Session.Engine.StepFrames(2) == 2);
    CHECK(Session.FloorHeightM() == Catch::Approx(1.0).margin(0.01));

    const std::filesystem::path Gltf = Session.Game.Path / "models" / "floor" / "floor.gltf";
    const auto GltfTime = std::filesystem::last_write_time(Gltf);
    Session.WriteFloor(3.0f);
    std::filesystem::last_write_time(Gltf, GltfTime);
    Session.WritePaint(4, 90);
    REQUIRE(Session.StepUntil([&] {
        return Session.FloorHeightM() > 2.0 && Assets.GetState(OldPaint.Get()) == asset::AssetLoadState::Unloaded;
    }));
    CHECK(Session.FloorHeightM() == Catch::Approx(3.0).margin(0.01));
    CHECK(TopRed() == 90);

    // A file the cooker refuses keeps the old asset, and a later good one is taken.
    RecookSession::WriteBytes(Session.Game.Path / "materials" / "paint.tga", std::vector<u8>{1, 2, 3});
    const auto Failed = [&] {
        return core::Json(test::ValueOf(Session.Engine.InspectEngineState("hot_reload"))["failed"]);
    };
    REQUIRE(Session.StepUntil([&] {
        return !Failed().IsEmpty();
    }));
    CHECK(Failed()[0]["path"] == core::Json("game://materials/paint.tga"));
    CHECK(core::ToCompactJsonText(Failed()[0]["error"]).contains("unknown image type"));
    CHECK(TopRed() == 90);
    Session.WritePaint(4, 30);
    REQUIRE(Session.StepUntil([&] {
        return TopRed() == 30 && Failed().IsEmpty();
    }));

    // The file beside the image that says what it holds is part of its cook.
    std::ofstream(Session.Game.Path / "materials" / "paint.tga.cook.json") << R"({"unrelated_channels": true})";
    REQUIRE(Session.StepUntil([&] {
        const asset::TextureLease Paint = Assets.LoadTextureSync(PaintKey);
        const asset::TextureAssetPtr Texture = Assets.GetTexture(Paint.Get());
        return Texture != nullptr && Texture->Header.IsSrgb == 0u;
    }));
}

TEST_CASE(
    "A cooked source that is deleted leaves a warning, as another computer has no copy",
    "[runtime][asset][cooker]"
) {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    Session.WritePaint(4, 200);
    REQUIRE(Session.StepUntilCooked(1u));

    std::atomic<bool> Warned = false;
    const u64 Sink = core::Logger::AddSink([&Warned](const core::LogRecord& Record) {
        if (Record.Message.contains(std::format("'{}' was deleted", PaintKey))) {
            Warned = true;
        }
    });
    const std::filesystem::path Materials = Session.Game.Path / "materials";
    SECTION("the file alone") {
        std::filesystem::remove(Materials / "paint.tga");
    }
    SECTION("with its folder, moved elsewhere") {
        const test::ScopedTemporaryDirectory Elsewhere("plana-recook-elsewhere");
        std::filesystem::rename(Materials, Elsewhere.Path / "materials");
    }
    CHECK(Session.StepUntil([&Warned] {
        return Warned.load();
    }));
    core::Logger::RemoveSink(Sink);
}

TEST_CASE("Humanoid bones named beside a model reach the running game", "[runtime][asset][cooker]") {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    const std::filesystem::path Models = Session.Game.Path / "models";
    std::filesystem::copy_file(
        test::GetContentDirectory() / "models" / "ual_mannequin" / "ual_mannequin.glb",
        Models / "dummy.glb"
    );
    const auto LeftToes = [&] {
        const asset::HumanoidAvatarPtr Avatar =
            Session.Engine.GetAssetManager().FindOrLoadAvatar("game://models/dummy.glb/avatar");
        return Avatar != nullptr ? Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::LeftToes)].JointName
                                 : std::string();
    };
    REQUIRE(Session.StepUntilCooked(1u));
    CHECK(LeftToes() == "ball_l");

    std::ofstream(Models / "dummy.glb.cook.json") << R"({"humanoid_bones": {"leftToes": "ball_leaf_l"}})";
    CHECK(Session.StepUntil([&] {
        return LeftToes() == "ball_leaf_l";
    }));
}

TEST_CASE("A changed engine texture is cooked and swapped while the engine runs", "[runtime][asset][cooker]") {
    const runtime::EngineCookedFiles Files = test::ValueOf(runtime::ReadEngineCookedFiles());
    CHECK(Files.contains("models/campfire/campfire.gltf"));
    const std::string Source = "decals/painted_arrow.png";
    REQUIRE(Files.contains(Source));
    const std::string Key = "engine://" + Source;

    // An engine content folder of its own, so the checkout's stays as it is.
    const test::ScopedTemporaryDirectory Content("plana_engine_recook");
    std::filesystem::create_directories(Content.Path / "decals");
    std::filesystem::create_directories(Content.Path / "cooked");
    std::filesystem::copy_file(test::GetContentDirectory() / Source, Content.Path / Source);
    std::ofstream(Content.Path / "cooked" / "asset_manifest.json") << core::ToCompactJsonText(
        core::Json{
            {"schema_version", asset::AssetManifestSchemaVersion},
            {"assets", core::Json::MakeObject()},
            {"models", core::Json::MakeObject()},
        }
    );
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-engine-asset-recook";
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = Content.Path.string();
    Config.EnableAssetRecook = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    // A key without a cooked file resolves to itself.
    CHECK(Engine.GetAssetManager().ResolveCookedPath(Key) == Key);

    std::filesystem::copy_file(
        test::GetContentDirectory() / "decals/grime_stain.png",
        Content.Path / Source,
        std::filesystem::copy_options::overwrite_existing
    );
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (Engine.GetAssetManager().ResolveCookedPath(Key) == Key && std::chrono::steady_clock::now() < Deadline) {
        REQUIRE(Engine.StepFrame());
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(Engine.GetAssetManager().ResolveCookedPath(Key) != Key);
    Engine.Shutdown();
}

TEST_CASE("A source changed while nothing ran is cooked at the next start", "[runtime][asset][cooker]") {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    Session.WriteFloor(1.0f);
    Session.WritePaint(4, 200);
    REQUIRE(Session.StepUntilCooked(2u));
    const std::filesystem::path Stamps = Session.Game.Path / "cooked" / "source_stamps.json";
    REQUIRE(Session.StepUntil([&] {
        return std::filesystem::exists(Stamps);
    }));

    Session.Restart([&] {
        Session.WritePaint(4, 90);
    });
    REQUIRE(Session.Started);
    REQUIRE(Session.StepUntilCooked(1u));
    asset::AssetManager& Assets = Session.Engine.GetAssetManager();
    const asset::TextureLease Paint = Assets.LoadTextureSync(PaintKey);
    const asset::TextureAssetPtr Texture = Assets.GetTexture(Paint.Get());
    REQUIRE(Texture != nullptr);
    CHECK(i32{Texture->Mips.front().Pixels.front()} == 90);
}

TEST_CASE("A collider takes a whole model of several meshes", "[runtime][asset][physics][cooker]") {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    Session.WriteFloor(1.0f);
    // The same mesh once more, 20 m to the side and 4 m up. The cooker turns glTF +X to the engine's -X.
    const std::filesystem::path Gltf = Session.Game.Path / "models" / "floor" / "floor.gltf";
    core::Json Model = test::ReadJsonFile(Gltf);
    Model["scenes"][0]["nodes"] = core::Json::MakeArray({0, 1});
    Model["nodes"] = core::Json::MakeArray({
        {{"name", "low"}, {"mesh", 0}},
        {{"name", "high"}, {"mesh", 0}, {"translation", {20.0, 4.0, 0.0}}},
    });
    std::ofstream(Gltf) << core::ToCompactJsonText(Model);
    REQUIRE(Session.StepUntilCooked(1u));

    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Stairs = World.Spawn("stairs");
    World.AddOrReplace<world::TransformComponent>(Stairs);
    World.AddOrReplace<physics::ColliderComponent>(
        Stairs,
        physics::ColliderComponent{
            .Shape = physics::ColliderShapeKind::StaticTriangleMesh,
            .MeshAssetPath = core::MeshPath(core::PathText{FloorKey}),
        }
    );
    REQUIRE(Session.Engine.StepFrames(2) == 2);
    CHECK(Session.FloorHeightM() == Catch::Approx(1.0).margin(0.01));
    CHECK(Session.FloorHeightM(-19.5) == Catch::Approx(5.0).margin(0.01));
}

TEST_CASE("A sound changed while the game runs plays its new version", "[runtime][asset][audio][cooker]") {
    RecookSession Session(runtime::GraphicsMode::Disabled);
    REQUIRE(Session.Started);
    std::ofstream(Session.Game.Path / "sounds" / "beep.soundcue.json")
        << R"({"schema_version": 1, "sounds": ["game://sounds/beep.wav"]})";
    const asset::AssetManager& Assets = Session.Engine.GetAssetManager();
    const auto PlayedFrames = [&] {
        Session.Engine.GetWorld().SendRequest(
            world::SoundPlayRequest{.Cue = core::SoundCuePath("game://sounds/beep.soundcue.json"), .Spatial = false}
        );
        REQUIRE(Session.Engine.StepFrame());
        const core::Json Streams = Session.Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE_FALSE(Streams.IsEmpty());
        return test::ValueOf(Streams[Streams.Size() - 1u]["length_frames"].AsU64());
    };

    Session.WriteSound(0.5f);
    REQUIRE(Session.StepUntilCooked(1u));
    const std::string OldCooked = Assets.ResolveCookedPath("game://sounds/beep.wav");
    REQUIRE_FALSE(OldCooked.empty());
    const u64 OldFrames = PlayedFrames();

    Session.WriteSound(2.0f);
    REQUIRE(Session.StepUntil([&] {
        return Assets.ResolveCookedPath("game://sounds/beep.wav") != OldCooked;
    }));
    CHECK(PlayedFrames() > 3u * OldFrames);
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
    CHECK(After["cached_textures"] == Before["cached_textures"]);
    CHECK(After["cached_meshes"] == Before["cached_meshes"]);
    CHECK(Engine.StepFrames(3) == 3);
}

#endif
