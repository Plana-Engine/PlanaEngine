// Times are only logged, because hosted CI runners have no real GPU; scripts/capture/benchmark.ps1 -Benchmark Upload
// runs this in a Release build on the reference PC.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr f64 FrameBudgetMs = 1000.0 / 60.0;
constexpr u32 StreamedProps = 40;
constexpr u32 BurstProps = 10;
constexpr u32 FramesBetweenProps = 2;

struct Prop {
    core::MeshPath Mesh;
    asset::MeshLease MeshLease;
    asset::MaterialLease MaterialLease;
    std::vector<asset::TextureLease> TextureLeases;
};

// A wavy sheet of 12,321 vertices, the size of a detailed prop.
asset::MeshAssetData MakePropMesh(std::string_view MaterialKey) {
    constexpr u32 Side = 111;
    asset::MeshAssetData Mesh;
    for (u32 Row = 0; Row < Side; ++Row) {
        for (u32 Column = 0; Column < Side; ++Column) {
            const f32 U = static_cast<f32>(Column) / static_cast<f32>(Side - 1u);
            const f32 V = static_cast<f32>(Row) / static_cast<f32>(Side - 1u);
            Mesh.Vertices.push_back(
                asset::PbrStaticVertex{
                    .Position = {U - 0.5f, V, 0.1f * std::sin(U * 20.0f)},
                    .Normal = {0.0f, 0.0f, 1.0f},
                    .Uv0 = {U, V},
                }
            );
        }
    }
    for (u32 Row = 0; Row + 1u < Side; ++Row) {
        for (u32 Column = 0; Column + 1u < Side; ++Column) {
            const u32 Corner = Row * Side + Column;
            for (const u32 Offset : {0u, 1u, Side, 1u, Side + 1u, Side}) {
                Mesh.Indices.push_back(Corner + Offset);
            }
        }
    }
    Mesh.MaterialSlotPaths = {std::string(MaterialKey)};
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1;
    Mesh.Header.BoundingSphere = {0.0f, 0.5f, 0.0f, 0.8f};
    asset::SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = Mesh.Header.TotalVertexCount;
    Submesh.BoundingSphere = Mesh.Header.BoundingSphere;
    Submesh.Lods[0].IndexCount = Mesh.Header.TotalIndexCount;
    Mesh.Submeshes.push_back(Submesh);
    return Mesh;
}

// 2048x2048 BC7 with every mip: 5.6 MB.
asset::TextureAssetData MakePropTexture() {
    constexpr u32 Side = 2048;
    asset::TextureAssetData Texture;
    Texture.Header.Width = Side;
    Texture.Header.Height = Side;
    Texture.Header.PixelFormat = asset::CookedPixelFormat::BC7Unorm;
    Texture.Header.IsSrgb = 0;
    for (u32 Dimension = Side; Dimension > 0u; Dimension /= 2u) {
        const usize Blocks = (static_cast<usize>(Dimension) + 3u) / 4u;
        asset::TextureMipPayload Mip{
            .MipLevel = static_cast<u32>(Texture.Mips.size()),
            .Width = Dimension,
            .Height = Dimension,
            .Pixels = std::vector<u8>(Blocks * Blocks * 16u, 0x40u),
        };
        Texture.Mips.push_back(std::move(Mip));
    }
    Texture.Header.MipLevels = static_cast<u32>(Texture.Mips.size());
    return Texture;
}

std::vector<Prop> RegisterProps(asset::AssetManager& Assets, u32 Count) {
    std::vector<Prop> Props(Count);
    for (u32 Index = 0; Index < Count; ++Index) {
        const std::string Key = "engine://tests/upload_prop_" + std::to_string(Index);
        asset::MaterialAssetData Material;
        Material.TexturePaths[asset::MaterialTextureSlot::Albedo] = Key + "/albedo";
        Material.TexturePaths[asset::MaterialTextureSlot::Normal] = Key + "/normal";
        Material.TexturePaths[asset::MaterialTextureSlot::Orm] = Key + "/orm";
        for (const std::string& TextureKey :
             {Material.TexturePaths[asset::MaterialTextureSlot::Albedo],
              Material.TexturePaths[asset::MaterialTextureSlot::Normal],
              Material.TexturePaths[asset::MaterialTextureSlot::Orm]}) {
            Props[Index].TextureLeases.push_back(Assets.RegisterMemoryTexture(TextureKey, MakePropTexture()));
        }
        Props[Index].Mesh = core::MeshPath(core::PathText{Key + "/mesh"});
        Props[Index].MeshLease = Assets.RegisterMemoryMesh(Key + "/mesh", MakePropMesh(Key + "/material"));
        Props[Index].MaterialLease = Assets.RegisterMemoryMaterial(Key + "/material", std::move(Material));
    }
    return Props;
}

void SpawnProp(world::World& World, const Prop& Spawned, u32 Index) {
    const world::EntityId Entity = World.Spawn("UploadProp");
    World.AddOrReplace<world::TransformComponent>(
        Entity,
        world::TransformComponent{.Position = core::WorldPosition64{static_cast<f64>(Index % 10u) - 4.5, 0.0, 0.0}}
    );
    World.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = Spawned.Mesh;
}

struct FrameTimes {
    f64 MedianMs = 0.0;
    f64 P95Ms = 0.0;
    f64 WorstMs = 0.0;
    usize Late = 0;
    usize Count = 0;
};

FrameTimes Summarize(std::vector<f64> FramesMs) {
    std::ranges::sort(FramesMs);
    return FrameTimes{
        .MedianMs = FramesMs[FramesMs.size() / 2u],
        .P95Ms = FramesMs[FramesMs.size() * 95u / 100u],
        .WorstMs = FramesMs.back(),
        .Late = static_cast<usize>(std::ranges::count_if(
            FramesMs,
            [](f64 Ms) {
                return Ms > FrameBudgetMs;
            }
        )),
        .Count = FramesMs.size(),
    };
}

// The time the main thread needs for one frame. Paced frames start 1/60 s apart, as in a 60 Hz window.
std::vector<f64> RunFrames(runtime::Runtime& Engine, u32 Count, bool Paced, auto&& BeforeFrame) {
    using Clock = std::chrono::steady_clock;
    std::vector<f64> FramesMs;
    Clock::time_point NextStart = Clock::now();
    for (u32 Frame = 0; Frame < Count; ++Frame) {
        if (Paced) {
            while (Clock::now() < NextStart) {
                std::this_thread::yield();
            }
            NextStart =
                std::max(NextStart, Clock::now() - std::chrono::milliseconds(1)) + std::chrono::microseconds(16667);
        }
        const Clock::time_point Start = Clock::now();
        BeforeFrame(Frame);
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        FramesMs.push_back(std::chrono::duration<f64, std::milli>(Clock::now() - Start).count());
    }
    return FramesMs;
}

void MeasureUploads(u32 Width, u32 Height, bool Paced) {
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-upload-perf", "engine://scenes/lookdev_day.scene.json", Width, Height);
    Config.EnableGpuValidation = false;
    Config.EnableHotReload = false;
    // As in a window: a frame uploads only what its budget allows, where the deterministic clock uploads everything.
    Config.DeterministicClock = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping GPU upload timing");
    }
    render::Renderer& Drawing = *Engine.TryGetRenderer();
    const std::vector<Prop> Props = RegisterProps(Engine.GetAssetManager(), StreamedProps + BurstProps);
    const auto Measure = [&](std::string_view Phase, u32 Frames, auto&& BeforeFrame) {
        const FrameTimes Times = Summarize(RunFrames(Engine, Frames, Paced, BeforeFrame));
        PLANA_LOG_INFO(
            "GPU upload perf: {}x{} {}, {}: main thread median {:.2f} ms, p95 {:.2f} ms, worst {:.2f} ms, {} of {} "
            "frames late, GPU {:.2f} ms",
            Width,
            Height,
            Paced ? "at 60 fps" : "uncapped",
            Phase,
            Times.MedianMs,
            Times.P95Ms,
            Times.WorstMs,
            Times.Late,
            Times.Count,
            Drawing.GetDevice().GetLastGpuFrameTimeMs()
        );
    };
    const auto Nothing = [](u32) {};
    // Shader compilation, the scene's own uploads and the first probe updates are not timed.
    RunFrames(Engine, 120, false, Nothing);
    Measure("nothing loading", 180, Nothing);

    // The three planes of a 1920x1080 video frame, as UiVideoPlayers uploads them.
    const std::vector<u8> Luma(static_cast<usize>(1920u) * 1080u, 128u);
    const std::span<const u8> Chroma = std::span(Luma).first(Luma.size() / 4u);
    const std::array<u32, 3> Planes = {
        Drawing.CreateUiTexture(1920, 1080),
        Drawing.CreateUiTexture(960, 540),
        Drawing.CreateUiTexture(960, 540),
    };
    Measure("a 1080p video playing", 180, [&](u32) {
        REQUIRE(Drawing.UploadUiTexture(Planes[0], Luma));
        REQUIRE(Drawing.UploadUiTexture(Planes[1], Chroma));
        REQUIRE(Drawing.UploadUiTexture(Planes[2], Chroma));
    });

    Measure("one new prop every 2 frames", StreamedProps * FramesBetweenProps, [&](u32 Frame) {
        if (Frame % FramesBetweenProps == 0u) {
            SpawnProp(Engine.GetWorld(), Props[Frame / FramesBetweenProps], Frame / FramesBetweenProps);
        }
    });
    Measure("ten new props at once", 30, [&](u32 Frame) {
        for (u32 Index = StreamedProps; Frame == 0u && Index < StreamedProps + BurstProps; ++Index) {
            SpawnProp(Engine.GetWorld(), Props[Index], Index);
        }
    });
    Measure("every prop loaded", 180, Nothing);
    CHECK(Drawing.GetLastFrameStats().InstancesSubmitted >= StreamedProps + BurstProps);
    Engine.Shutdown();
}

}  // namespace

TEST_CASE("Frame times while new models and textures load during play", "[render][perf][.benchmark]") {
    // 3840x2160 on the RTX 5080 reference PC stands in for 1920x1080 on a mid-range GPU.
    for (const auto& [Width, Height] : {std::pair{1920u, 1080u}, std::pair{3840u, 2160u}}) {
        for (const bool Paced : {true, false}) {
            MeasureUploads(Width, Height, Paced);
        }
    }
}
