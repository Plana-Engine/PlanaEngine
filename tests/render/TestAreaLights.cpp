#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/LocalLightOrder.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"
#endif

using namespace plana;

#if defined(PLANA_HAS_COOKER)
namespace {

// A square of 1 square meter that glows on both sides with this many nits in red and green, with a texture whose right
// half is black or without one.
[[nodiscard]] std::string MakeGlowingSquare(f32 Nits, bool HalfBlackTexture) {
    return std::format(
        R"({{
    "asset": {{"version": "2.0"}},
    "extensionsUsed": ["KHR_materials_emissive_strength"],
    "scene": 0,
    "scenes": [{{"nodes": [0]}}],
    "nodes": [{{"mesh": 0}}],
    "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}}, "indices": 3, "material": 0}}]}}],
    "materials": [{{
        "doubleSided": true,
        "pbrMetallicRoughness": {{"baseColorFactor": [0, 0, 0, 1], "metallicFactor": 0}},
        "emissiveFactor": [1, 1, 0]{},
        "extensions": {{"KHR_materials_emissive_strength": {{"emissiveStrength": {}}}}}
    }}],
    "textures": [{{"source": 0}}],
    "images": [{{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAFUlEQVR42mP4jwMw4AKjGkY1DF8NAMhlfpCpLgQXAAAAAElFTkSuQmCC"}}],
    "accessors": [
        {{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-0.5, -0.5, 0], "max": [0.5, 0.5, 0]}},
        {{"bufferView": 0, "byteOffset": 48, "componentType": 5126, "count": 4, "type": "VEC3"}},
        {{"bufferView": 0, "byteOffset": 96, "componentType": 5126, "count": 4, "type": "VEC2"}},
        {{"bufferView": 1, "componentType": 5123, "count": 6, "type": "SCALAR"}}
    ],
    "bufferViews": [
        {{"buffer": 0, "byteLength": 128}},
        {{"buffer": 0, "byteOffset": 128, "byteLength": 12}}
    ],
    "buffers": [{{"byteLength": 140, "uri": "data:application/octet-stream;base64,AAAAvwAAAL8AAAAAAAAAPwAAAL8AAAAAAAAAPwAAAD8AAAAAAAAAvwAAAD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAgD8AAIA/AACAPwAAgD8AAAAAAAAAAAAAAAAAAAEAAgAAAAIAAwA="}}]
}})",
        HalfBlackTexture ? R"(, "emissiveTexture": {"index": 0})" : "",
        Nits
    );
}

constexpr f32 SquareNits = 20.0f;

void CookGlowingSquare(const std::filesystem::path& ContentRoot, std::string_view Prefix, bool HalfBlackTexture) {
    const std::filesystem::path Source = ContentRoot / "source" / "square.gltf";
    std::error_code Ec;
    std::filesystem::create_directories(Source.parent_path(), Ec);
    std::ofstream(Source, std::ios::binary | std::ios::trunc) << MakeGlowingSquare(SquareNits, HalfBlackTexture);
    cooker::GltfCookOptions Options{};
    Options.LogicalPrefix = std::string(Prefix);
    const core::Result<cooker::GltfCookSummary> Cooked =
        cooker::CookGltfFile(platform::PathToUtf8(Source), platform::PathToUtf8(ContentRoot / "cooked"), Options);
    if (!Cooked) {
        FAIL("Cook error: " << Cooked.error().Message);
    }
}

// Under a black sky a floor lies 2 m below the origin, where the scene's lights and the square go; the camera looks
// straight down at the floor from beside them. None means the GPU is unavailable.
class DarkRoom {
public:
    explicit DarkRoom(std::string_view Entities)
        : Temporary("area_light_room") {
        const std::filesystem::path ContentRoot = Temporary.Path / "content";
        CookGlowingSquare(ContentRoot, "game://models/square", false);
        const std::filesystem::path ScenePath = ContentRoot / "scenes" / "room.scene.json";
        std::error_code Ec;
        std::filesystem::create_directories(ScenePath.parent_path(), Ec);
        std::ofstream(ScenePath, std::ios::binary | std::ios::trunc) << std::format(
            R"({{
    "schema_version": 5,
    "scene_name": "room",
    "entities": [
        {{"name": "Sky", "components": {{"Environment": {{"sky_luminance_nits": 0.0}}}}}},
        {{"name": "Sun", "components": {{"DirectionalLight": {{"illuminance_lux": 0.0}}, "Transform": {{}}}}}},
        {{"name": "Camera", "components": {{
            "Camera": {{}}, "Exposure": {{"ev100": 4.0}}, "Projection": {{}},
            "Transform": {{"position": [0.0, 0.5, 1.5], "rotation": [-60.0, 0.0, 0.0]}}
        }}}},
        {{"name": "Floor", "components": {{
            "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
            "Transform": {{"position": [0.0, -2.05, 0.0], "scale": [40.0, 0.1, 40.0]}}
        }}}},
        {}
    ]
}})",
            Entities
        );
        runtime::RuntimeConfig Config =
            plana::test::MakeGpuSceneConfig("plana-area-lights", "game://scenes/room.scene.json");
        Config.GameContentRootDirectory = platform::PathToUtf8(ContentRoot);
        Ready = Engine.Initialize(Config).has_value();
        if (Ready) {
            REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
        }
    }
    DarkRoom(const DarkRoom&) = delete;
    DarkRoom& operator=(const DarkRoom&) = delete;
    DarkRoom(DarkRoom&&) = delete;
    DarkRoom& operator=(DarkRoom&&) = delete;
    ~DarkRoom() {
        if (Ready) {
            Engine.Shutdown();
        }
    }

    [[nodiscard]] bool IsReady() const {
        return Ready;
    }
    [[nodiscard]] world::World& GetWorld() {
        return Engine.GetWorld();
    }

    void Settle() {
        REQUIRE(Engine.StepFrames(8) == 8ULL);
    }

    [[nodiscard]] render::ImageRgba8 Render(std::string_view Name) {
        Settle();
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
        plana::test::SaveTestImage(Name, Image);
        return Image;
    }

private:
    plana::test::ScopedTemporaryDirectory Temporary;
    runtime::Runtime Engine;
    bool Ready = false;
};

[[nodiscard]] double FloorLuma(const render::ImageRgba8& Image) {
    return plana::test::MeanLuma(Image, 140, 110, 180, 130);
}

// The errors logged while it lives.
class LoggedErrors final {
public:
    LoggedErrors() {
        SinkId = core::Logger::AddSink([this](const core::LogRecord& Record) {
            if (Record.Level == core::LogLevel::Error) {
                const std::scoped_lock Lock(Mutex);
                Lines.emplace_back(Record.Message);
            }
        });
    }
    ~LoggedErrors() {
        core::Logger::RemoveSink(SinkId);
    }
    LoggedErrors(const LoggedErrors&) = delete;
    LoggedErrors& operator=(const LoggedErrors&) = delete;
    LoggedErrors(LoggedErrors&&) = delete;
    LoggedErrors& operator=(LoggedErrors&&) = delete;

    [[nodiscard]] std::ptrdiff_t Count(std::string_view Light, std::string_view Reason) {
        const std::scoped_lock Lock(Mutex);
        return std::ranges::count_if(Lines, [&](const std::string& Line) {
            return Line.find(Light) != std::string::npos && Line.find(Reason) != std::string::npos;
        });
    }

private:
    std::mutex Mutex;
    std::vector<std::string> Lines;
    u64 SinkId = 0;
};

// The lumens of the glowing square at the nits it was made with.
const f32 SquareLumens = 2.0f * std::numbers::pi_v<f32> * SquareNits * (0.2126f + 0.7152f);

}  // namespace

TEST_CASE("A cooked mesh stores the light its textured surface gives off", "[cooker][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Temporary("mesh_emission");
    CookGlowingSquare(Temporary.Path, "engine://models/plain", false);
    CookGlowingSquare(Temporary.Path, "engine://models/half", true);

    platform::VirtualFileSystem Vfs;
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = platform::PathToUtf8(Temporary.Path);
    Vfs.Initialize(VfsConfig);
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const auto ReadEmission = [&Assets](const std::string& Key) {
        const asset::MeshLease Lease = Assets.LoadMeshSync(Key);
        const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
        REQUIRE(Mesh != nullptr);
        REQUIRE(Mesh->Emission.has_value());
        return test::ValueOf(Mesh->Emission);
    };
    const asset::MeshEmissionBinary Plain = ReadEmission("engine://models/plain/mesh_0");
    CHECK(Plain.NitsM2[0] == Catch::Approx(2.0f * SquareNits));
    CHECK(Plain.NitsM2[1] == Catch::Approx(2.0f * SquareNits));
    CHECK(Plain.NitsM2[2] == 0.0f);
    CHECK(Plain.AreaM2 == Catch::Approx(2.0f));
    const asset::MeshEmissionBinary Half = ReadEmission("engine://models/half/mesh_0");
    CHECK(Half.NitsM2[0] == Catch::Approx(SquareNits).epsilon(0.05));
    CHECK(Half.AreaM2 == Catch::Approx(1.0f).epsilon(0.05));
}

TEST_CASE("A rectangle light lights the floor below it as its exact form factor says", "[render][lights][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr f32 RectLm = 60.0f;
    DarkRoom Room(
        std::format(
            R"({{"name": "Light", "components": {{
            "RectLight": {{"intensity_lm": {}, "size_m": [1.0, 1.0], "range_m": 50.0}},
            "Transform": {{"position": [0.0, 0.0, 0.0], "rotation": [-90.0, 0.0, 0.0]}}
        }}}})",
            RectLm
        )
    );
    if (!Room.IsReady()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping rectangle light test");
    }
    const double FromRect = FloorLuma(Room.Render("rect_light"));
    CHECK(FromRect > 0.05);

    // The floor 2 m below the middle of a square of 1 m gets 4 L x / r atan(x / r) lux, with x = 0.5 / 2 and
    // r = sqrt(1 + x x), from a luminance of L = lumens / (pi * area).
    const f32 X = 0.25f;
    const f32 R = std::sqrt(1.0f + X * X);
    const f32 Lux = 4.0f * (RectLm / std::numbers::pi_v<f32>)*(X / R) * std::atan(X / R);
    world::World& World = Room.GetWorld();
    std::optional<world::EntityId> Light;
    World.Each<world::RectLightComponent>([&Light](world::EntityId Entity, world::RectLightComponent&) {
        Light = Entity;
    });
    REQUIRE(Light.has_value());
    World.Remove<world::RectLightComponent>(test::ValueOf(Light));
    World.AddOrReplace<world::PointLightComponent>(
        test::ValueOf(Light),
        world::PointLightComponent{.IntensityLm = Lux * 4.0f * 4.0f * std::numbers::pi_v<f32>, .RangeM = 50.0f}
    );
    const double FromPoint = FloorLuma(Room.Render("rect_light_as_point"));
    CHECK(FromRect == Catch::Approx(FromPoint).epsilon(0.05));
}

TEST_CASE("A light shines through its source mesh and sets how bright the mesh glows", "[render][lights][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    DarkRoom Room(
        std::format(
            R"({{"name": "Square", "components": {{
            "Mesh": {{"mesh_asset_path": "game://models/square/mesh_0"}}, "Transform": {{}}
        }}}},
        {{"name": "Light", "components": {{
            "PointLight": {{"intensity_lm": {}, "range_m": 50.0, "cast_shadows": true}},
            "Transform": {{"position": [0.0, 0.2, -0.3]}}
        }}}})",
            SquareLumens
        )
    );
    if (!Room.IsReady()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping light source test");
    }
    world::World& World = Room.GetWorld();
    world::EntityRef Square;
    World.Each<world::MeshComponent, world::NameComponent>(
        [&](world::EntityId Entity, const world::MeshComponent&, const world::NameComponent& Name) {
            if (Name.Name == "Square") {
                Square = World.MakeRef(Entity);
            }
        }
    );
    REQUIRE(Square.IsSet());
    const auto SetLight = [&World, &Square](bool Linked, f32 Lumens) {
        World.Each<world::PointLightComponent>([&](world::EntityId, world::PointLightComponent& Light) {
            Light.SourceMesh = Linked ? Square : world::EntityRef{};
            Light.IntensityLm = Lumens;
        });
    };
    const auto FloorInFront = [](const render::ImageRgba8& Image) {
        return plana::test::MeanLuma(Image, 130, 190, 190, 230);
    };
    const double Blocked = FloorInFront(Room.Render("light_source_blocks"));
    SetLight(true, SquareLumens);
    const double Through = FloorInFront(Room.Render("light_source_shines"));
    INFO("floor luma behind the mesh " << Blocked << ", with the mesh as source " << Through);
    CHECK(Through > Blocked * 1.5 + 0.02);

    std::optional<world::EntityId> Camera;
    World.Each<world::CameraComponent>([&Camera](world::EntityId Entity, const world::CameraComponent&) {
        Camera = Entity;
    });
    REQUIRE(Camera.has_value());
    World.Set(test::ValueOf(Camera), world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, 2.0}});
    const double SameLumens = FloorLuma(Room.Render("light_source_glow"));
    SetLight(true, SquareLumens * 0.25f);
    const double QuarterLumens = FloorLuma(Room.Render("light_source_glow_quarter"));
    SetLight(false, SquareLumens);
    const double Unlinked = FloorLuma(Room.Render("light_source_glow_unlinked"));
    CHECK(SameLumens == Catch::Approx(Unlinked).epsilon(0.03));
    CHECK(QuarterLumens < SameLumens * 0.8);
}

TEST_CASE("A reflection probe leaves out the glow of a light source", "[render][lights][probes][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    // The range of the light ends above the floor, so only the probe can bring the glow of the square there.
    const auto RenderFloor = [](std::string_view Name, f64 SquareZ, std::string_view Link) -> std::optional<double> {
        DarkRoom Room(
            std::format(
                R"({{"name": "Probe", "components": {{
            "ReflectionProbe": {{"half_extents_m": [20.0, 4.0, 20.0]}}, "Transform": {{"position": [0.0, -1.0, 0.0]}}
        }}}},
        {{"name": "Square", "components": {{
            "Mesh": {{"mesh_asset_path": "game://models/square/mesh_0"}}, "Transform": {{"position": [0.0, 0.0, {}]}}
        }}}},
        {{"name": "Light", "components": {{
            "PointLight": {{"intensity_lm": {}, "range_m": 1.0{}}}, "Transform": {{"position": [0.0, 0.0, -1.1]}}
        }}}})",
                SquareZ,
                SquareLumens,
                Link
            )
        );
        if (!Room.IsReady()) {
            return std::nullopt;
        }
        // Probes give no light under a sky of exactly zero nits.
        Room.GetWorld().Each<world::EnvironmentComponent>([](world::EntityId, world::EnvironmentComponent& Sky) {
            Sky.SkyLuminanceNits = 0.1f;
        });
        return FloorLuma(Room.Render(Name));
    };
    const std::optional<double> Unlinked = RenderFloor("probe_glow_unlinked", -1.1, "");
    if (!Unlinked) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping light source probe test");
    }
    const double Linked = test::ValueOf(RenderFloor("probe_glow_linked", -1.1, R"(, "source_mesh": "Square")"));
    const double Without = test::ValueOf(RenderFloor("probe_glow_without", 500.0, ""));
    INFO(
        "floor luma from a glowing mesh " << *Unlinked << ", from the source mesh of a light " << Linked
                                          << ", without the mesh " << Without
    );
    CHECK(*Unlinked > Without * 1.5);
    CHECK(Linked == Catch::Approx(Without).margin(0.01));
}

TEST_CASE("A light says why it cannot use its source mesh", "[render][lights][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    LoggedErrors Errors;
    DarkRoom Room(R"({"name": "Square", "components": {
            "Mesh": {"mesh_asset_path": "game://models/square/mesh_0"}, "Transform": {}
        }},
        {"name": "Stretched", "components": {
            "Mesh": {"mesh_asset_path": "game://models/square/mesh_0"}, "Transform": {"scale": [1.0, 2.0, 1.0]}
        }},
        {"name": "Box", "components": {
            "Mesh": {"mesh_asset_path": "engine://primitives/box"}, "Transform": {}
        }},
        {"name": "First", "components": {"PointLight": {"source_mesh": "Square"}, "Transform": {}}},
        {"name": "Second", "components": {"PointLight": {"source_mesh": "Square"}, "Transform": {}}},
        {"name": "OfStretched", "components": {"SpotLight": {"source_mesh": "Stretched"}, "Transform": {}}},
        {"name": "OfBox", "components": {"RectLight": {"source_mesh": "Box"}, "Transform": {}}},
        {"name": "OfSky", "components": {"RectLight": {"source_mesh": "Sky"}, "Transform": {}}})");
    if (!Room.IsReady()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping light source error test");
    }
    Room.Settle();
    CHECK(Errors.Count("First", "source_mesh") + Errors.Count("Second", "source_mesh") == 1);
    CHECK(Errors.Count("", "another light already has this source") == 1);
    CHECK(Errors.Count("OfStretched", "scaled differently along its axes") == 1);
    CHECK(Errors.Count("OfBox", "does not glow") == 1);
    CHECK(Errors.Count("OfSky", "has no Mesh") == 1);
}
#endif

TEST_CASE("Local lights are stored by kind and meshes keep the light they are the source of", "[render][lights]") {
    using render::RenderLocalLightType;
    render::RenderScene Scene;
    const auto AddLight = [&](RenderLocalLightType Type, f32 SourceAreaM2, u64 EntityId) {
        Scene.LocalLights.push_back(
            render::RenderLocalLight{.Type = Type, .SourceAreaM2 = SourceAreaM2, .EntityId = EntityId}
        );
    };
    AddLight(RenderLocalLightType::Rect, 0.5f, 10);
    AddLight(RenderLocalLightType::Point, 0.1f, 11);
    AddLight(RenderLocalLightType::Spot, 0.0f, 12);
    AddLight(RenderLocalLightType::Rect, 0.0f, 13);
    AddLight(RenderLocalLightType::Point, 0.0f, 14);
    Scene.Objects.resize(3);
    Scene.Objects[0].SourceOfLight = 0u;
    Scene.Objects[1].SourceOfLight = 1u;

    render::SortLocalLightsByKind(Scene);

    std::vector<u64> Order;
    Order.reserve(Scene.LocalLights.size());
    for (const render::RenderLocalLight& Light : Scene.LocalLights) {
        Order.push_back(Light.EntityId);
    }
    CHECK(Order == std::vector<u64>{12, 14, 11, 10, 13});
    CHECK(Scene.Objects[0].SourceOfLight == 3u);
    CHECK(Scene.Objects[1].SourceOfLight == 2u);
    CHECK_FALSE(Scene.Objects[2].SourceOfLight.has_value());
    CHECK(render::FindFirstLocalLight(Scene.LocalLights, render::LocalLightKind::PointOrSpotWithSource) == 2u);
    CHECK(render::FindFirstLocalLight(Scene.LocalLights, render::LocalLightKind::Rect) == 3u);
}
