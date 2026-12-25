#include <bit>
#include <cmath>

#include "RendererState.h"

namespace plana::render {

namespace {

static_assert(RenderSeaPatch::Cells == SeaPatchCells);
static_assert(RenderSeaPatchCount == SeaPatchCount);

constexpr u32 SeaGridIndexCount = (SeaGridCircles - 1u) * SeaGridSpokes * 6u;
constexpr u32 SeaWaveMips = static_cast<u32>(std::bit_width(SeaPatchCells));

// From the outer circles to the inner ones, so that near waves are drawn over the ones behind them.
[[nodiscard]] std::vector<u32> MakeSeaGridIndices() {
    std::vector<u32> Indices;
    Indices.reserve(SeaGridIndexCount);
    for (u32 Circle = SeaGridCircles - 1u; Circle > 0u; --Circle) {
        for (u32 Spoke = 0; Spoke < SeaGridSpokes; ++Spoke) {
            const u32 NextSpoke = (Spoke + 1u) % SeaGridSpokes;
            const u32 Outer = Circle * SeaGridSpokes;
            const u32 Inner = Outer - SeaGridSpokes;
            Indices.insert(
                Indices.end(),
                {Outer + Spoke, Inner + Spoke, Outer + NextSpoke, Outer + NextSpoke, Inner + Spoke, Inner + NextSpoke}
            );
        }
    }
    return Indices;
}

struct SeaWaveMip {
    u32 Side = 0;
    std::vector<core::Vec4> Texels;
};

[[nodiscard]] SeaWaveMip MakeFirstMip(const RenderSeaPatch& Patch) {
    SeaWaveMip Mip{.Side = SeaPatchCells};
    Mip.Texels.reserve(Patch.Points.size());
    for (const RenderSeaPoint& Point : Patch.Points) {
        Mip.Texels.emplace_back(Point.Slope, Point.Foam, glm::dot(Point.Slope, Point.Slope));
    }
    return Mip;
}

[[nodiscard]] SeaWaveMip HalveMip(const SeaWaveMip& Finer) {
    SeaWaveMip Mip{.Side = Finer.Side / 2u};
    Mip.Texels.reserve(static_cast<usize>(Mip.Side) * Mip.Side);
    for (u32 Row = 0; Row < Mip.Side; ++Row) {
        for (u32 Column = 0; Column < Mip.Side; ++Column) {
            const core::Vec4* const Corner = &Finer.Texels[(2u * Row * Finer.Side) + (2u * Column)];
            Mip.Texels.push_back(0.25f * (Corner[0] + Corner[1] + Corner[Finer.Side] + Corner[Finer.Side + 1u]));
        }
    }
    return Mip;
}

[[nodiscard]] rhi::TextureDescription SeaWaveTexture() {
    return rhi::TextureDescription{
        .Width = SeaPatchCells,
        .Height = SeaPatchCells,
        .MipLevels = SeaWaveMips,
        .PixelFormat = rhi::Format::RGBA16Float,
        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
        .DebugName = "SeaWaves",
    };
}

}  // namespace

GpuSubmeshDrawSlice Renderer::ImplState::MakeSeaSlice(const RenderObject& Object) {
    if (!Sea.GridFirstIndex) {
        Sea.GridFirstIndex = AssetCache.UploadIndices(MakeSeaGridIndices());
    }
    GpuSubmeshDrawSlice Slice{};
    if (!ActiveScene.Sea || !Sea.GridFirstIndex || Assets == nullptr) {
        return Slice;
    }
    Slice.FirstIndex = *Sea.GridFirstIndex;
    Slice.IndexCount = SeaGridIndexCount;
    Slice.VertexCount = SeaGridCircles * SeaGridSpokes;
    Slice.Lods[0] = GpuLodDrawRange{.FirstIndex = Slice.FirstIndex, .IndexCount = Slice.IndexCount};
    Slice.LocalSphereRadius = glm::length(ActiveScene.Sea->HalfExtentsXzM);
    Slice.MaterialIndex = AssetCache.ResolveMaterial(*Assets, Object.MaterialOverridePath, Object.WaitForAssetLoad);
    Slice.DoubleSided = AssetCache.IsMaterialDoubleSided(Slice.MaterialIndex);
    Slice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(Slice.MaterialIndex);
    return Slice;
}

bool Renderer::ImplState::UploadSeaWaves(u32 RingSlot) {
    PLANA_PROFILE_SCOPE("Renderer::UploadSeaWaves");
    std::vector<GpuSeaPoint> Points;
    Points.reserve(static_cast<usize>(SeaPatchCount) * SeaPatchCells * SeaPatchCells);
    for (u32 Patch = 0; Patch < SeaPatchCount; ++Patch) {
        for (const RenderSeaPoint& Point : ActiveScene.Sea->Patches[Patch].Points) {
            Points.push_back({.OffsetM = Point.OffsetM, .VelocityMps = Point.VelocityMps});
        }

        std::array<std::vector<u64>, SeaWaveMips> Packed;
        std::array<rhi::TextureUploadSlice, SeaWaveMips> Slices;
        SeaWaveMip Mip = MakeFirstMip(ActiveScene.Sea->Patches[Patch]);
        for (u32 Level = 0; Level < SeaWaveMips; ++Level) {
            if (Level > 0u) {
                Mip = HalveMip(Mip);
            }
            Packed[Level].resize(Mip.Texels.size());
            std::ranges::transform(Mip.Texels, Packed[Level].begin(), [](const core::Vec4& Texel) {
                return glm::packHalf4x16(Texel);
            });
            Slices[Level] = {
                .MipLevel = Level,
                .Pixels = Packed[Level].data(),
                .SizeBytes = Packed[Level].size() * sizeof(u64),
            };
        }
        // Each frame in flight has its own textures, so none changes while the GPU reads it.
        SampledTexture& Waves = Sea.Waves[RingSlot][Patch];
        if (!Waves.IsValid()) {
            const core::Result<SampledTexture> Created = CreateSampledTexture(
                RhiDevice,
                EnsureMaterialSampler(ActiveScene.PostProcess.TextureMaxAnisotropy),
                SeaWaveTexture(),
                Slices
            );
            if (!Created) {
                PLANA_LOG_ERROR("The waves of the sea could not be created: {}", Created.error().Message);
                return false;
            }
            Waves = *Created;
        } else if (!RhiDevice.UploadTextureSubresources(Waves.Texture, Slices)) {
            return false;
        }
    }
    return Sea.Points.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Points)));
}

bool Renderer::ImplState::PrepareSea(const FrameState& F, GpuSceneGlobals& Globals) {
    const auto Object = std::ranges::find_if(ActiveScene.Objects, &RenderObject::IsSea);
    if (!ActiveScene.Sea || Object == ActiveScene.Objects.end()) {
        return true;
    }
    if (!UploadSeaWaves(F.RingSlot)) {
        PLANA_LOG_ERROR("The waves of the sea could not be uploaded");
        return false;
    }
    const RenderSea& Drawn = *ActiveScene.Sea;
    const core::Vec3 AxisX = Object->Rotation * core::Vec3{1.0f, 0.0f, 0.0f};
    Globals.SeaAxisX = glm::normalize(core::Vec2{AxisX.x, AxisX.z});
    Globals.SeaLevelY = Object->WorldPosition.ToCameraRelative(F.Camera.WorldOrigin).y;
    for (u32 Patch = 0; Patch < SeaPatchCount; ++Patch) {
        Globals.SeaWavesBindless[Patch] = Sea.Waves[F.RingSlot][Patch].BindlessIndex;
        Globals.SeaPatchSizesM[static_cast<i32>(Patch)] = Drawn.Patches[Patch].SizeM;
    }

    const core::Vec3 Camera =
        glm::inverse(Object->Rotation) * core::Vec3{F.Camera.WorldOrigin.OffsetFrom(Object->WorldPosition)};
    const core::Vec2 Center = glm::clamp(core::Vec2{Camera.x, Camera.z}, -Drawn.HalfExtentsXzM, Drawn.HalfExtentsXzM);
    constexpr f64 LongestFrameSec = 0.25;
    const f64 PassedSec = Drawn.TimeSec - Sea.LastTimeSec;
    Sea.LastTimeSec = Drawn.TimeSec;
    Sea.FrameMesh = SeaMeshPushConstants{
        .PointBufferBindless = Sea.Points.GetBindlessIndex(F.RingSlot),
        .OutputVertexBase = Sea.OutputVertexBase,
        .DeformedVertexBase = Sea.DeformedVertexBase,
        .SinceLastFrameSec = PassedSec > 0.0 && PassedSec < LongestFrameSec ? static_cast<f32>(PassedSec) : 0.0f,
        .HalfExtentsM = Drawn.HalfExtentsXzM,
        .GridCenterM = Center,
        .FirstCircleM = std::max(0.3f, 0.2f * std::abs(Camera.y)),
        .LastCircleM = glm::length(Drawn.HalfExtentsXzM + glm::abs(Center)),
        .PatchSizesM = Globals.SeaPatchSizesM,
    };
    return true;
}

void Renderer::ImplState::AddSeaMeshPass(const FrameState& F) {
    const bool Drawn = std::ranges::any_of(ActiveScene.Objects, &RenderObject::IsSea);
    if (!ActiveScene.Sea || !Drawn || F.DeformedVertexCount == 0u) {
        return;
    }
    Graph.AddPass(
        "SeaMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            SeaMeshPushConstants Push = Sea.FrameMesh;
            Push.VertexBufferBindless = Builder.WriteBuffer(AssetCache.GetVertexBuffer());
            Push.DeformedVertexBufferBindless = Builder.WriteBuffer(Deform.DeformedVertexBuffer);
            return Push;
        },
        [this](rhi::CommandList& PassCommand, const SeaMeshPushConstants& Push) {
            constexpr u32 GroupSize = 64u;
            constexpr u32 VertexCount = SeaGridCircles * SeaGridSpokes;
            PassCommand.BindComputePipeline(Pipelines.SeaMeshPipeline);
            PassCommand.PushComputeConstants(Pipelines.SeaMeshPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((VertexCount + GroupSize - 1u) / GroupSize, 1, 1);
        }
    );
}

}  // namespace plana::render
