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
    Slice.Lods[0] = GpuLodDrawRange{
        .FirstIndex = Slice.FirstIndex,
        .IndexCount = Slice.IndexCount,
        .DeformedVertexCount = SeaGridCircles * SeaGridSpokes,
    };
    Slice.LocalSphereRadius = glm::length(ActiveScene.Sea->HalfExtentsXzM);
    Slice.MaterialIndex =
        AssetCache.ResolveMaterial(*Assets, Object.MaterialOverridePath.GetText(), Object.WaitForAssetLoad);
    Slice.DoubleSided = AssetCache.IsMaterialDoubleSided(Slice.MaterialIndex);
    Slice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(Slice.MaterialIndex);
    return Slice;
}

bool Renderer::ImplState::UploadSeaWaves(const RenderSea& Drawn, u32 RingSlot) {
    PLANA_PROFILE_SCOPE("Renderer::UploadSeaWaves");
    std::vector<GpuSeaPoint> Points;
    Points.reserve(static_cast<usize>(SeaPatchCount) * SeaPatchCells * SeaPatchCells);
    for (u32 Patch = 0; Patch < SeaPatchCount; ++Patch) {
        for (const RenderSeaPoint& Point : Drawn.Patches[Patch].Points) {
            Points.push_back({.OffsetM = Point.OffsetM, .VelocityMps = Point.VelocityMps});
        }

        std::array<std::vector<u64>, SeaWaveMips> Packed;
        std::array<rhi::TextureUploadSlice, SeaWaveMips> Slices;
        SeaWaveMip Mip = MakeFirstMip(Drawn.Patches[Patch]);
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

bool Renderer::ImplState::UploadSeaShore(const RenderSea& Drawn) {
    const std::shared_ptr<const asset::SeaShoreMap> Map = Drawn.Shore ? Drawn.Shore->Map : nullptr;
    if (Map == Sea.Shore) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::UploadSeaShore");
    for (SampledTexture& Old : Sea.ShoreTextures) {
        DestroySampledTexture(RhiDevice, Old);
    }
    Sea.ShoreTextures.clear();
    Sea.Shore = Map;
    if (Map == nullptr) {
        return true;
    }
    static_assert(sizeof(asset::SeaShoreArrival) == sizeof(core::Vec4));
    const auto Upload = [&](rhi::Format PixelFormat, std::span<const std::byte> Pixels) {
        const rhi::TextureDescription Description{
            .Width = Map->Header.CellCountX,
            .Height = Map->Header.CellCountZ,
            .PixelFormat = PixelFormat,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "SeaShore",
        };
        const std::array Slices = {rhi::TextureUploadSlice{.Pixels = Pixels.data(), .SizeBytes = Pixels.size()}};
        const core::Result<SampledTexture> Created =
            CreateSampledTexture(RhiDevice, LinearClampSampler, Description, Slices);
        if (Created) {
            Sea.ShoreTextures.push_back(*Created);
        }
        return Created.has_value();
    };
    if (!Upload(rhi::Format::R32Float, std::as_bytes(std::span(Map->GroundHeightsM)))) {
        return false;
    }
    for (u32 Level = 0; Level < Map->Header.LevelCount; ++Level) {
        const std::span<const asset::SeaShoreArrival> Arrivals =
            std::span(Map->Arrivals).subspan(Level * Map->CellsPerLevel(), Map->CellsPerLevel());
        if (!Upload(rhi::Format::RGBA32Float, std::as_bytes(Arrivals))) {
            return false;
        }
    }
    return true;
}

GpuSeaShore Renderer::ImplState::MakeSeaShore(const RenderSea& Drawn, const RenderObject& Water) const {
    if (Sea.Shore == nullptr || !Drawn.Shore) {
        return {};
    }
    const asset::SeaShoreHeaderBinaryDescription& Header = Sea.Shore->Header;
    const RenderSeaShore& Shore = *Drawn.Shore;
    const core::Quat ToSea = glm::inverse(Water.Rotation);
    const core::Vec3 Origin = ToSea * core::Vec3{Shore.WorldPosition.OffsetFrom(Water.WorldPosition)};
    const core::Vec3 AxisX = ToSea * Shore.Rotation * core::Axis::Right;
    const f32 LevelM = -Origin.y;
    const f32 LevelAt =
        std::clamp((LevelM - Header.LowestLevelM) / Header.LevelStepM, 0.0f, static_cast<f32>(Header.LevelCount - 1u));
    const u32 LowerLevel = static_cast<u32>(LevelAt);
    const f64 PeriodSec = static_cast<f64>(Shore.WavePeriodSec);
    const f64 WavesBefore = std::floor(Drawn.TimeSec / PeriodSec);
    return {
        .GroundBindless = Sea.ShoreTextures.front().BindlessIndex,
        .LowerLevelBindless = Sea.ShoreTextures[1u + LowerLevel].BindlessIndex,
        .HigherLevelBindless = Sea.ShoreTextures[1u + std::min(LowerLevel + 1u, Header.LevelCount - 1u)].BindlessIndex,
        .LevelBlend = LevelAt - static_cast<f32>(LowerLevel),
        .LevelM = LevelM,
        .OriginM = {Origin.x, Origin.z},
        .AxisX = glm::normalize(core::Vec2{AxisX.x, AxisX.z}),
        .MinM = {Header.MinXM, Header.MinZM},
        .SizeM =
            Header.CellSizeM * core::Vec2{static_cast<f32>(Header.CellCountX), static_cast<f32>(Header.CellCountZ)},
        .WaveHeightM = Shore.WaveHeightM,
        .PeriodSec = Shore.WavePeriodSec,
        .WaveNumber = static_cast<i32>(WavesBefore),
        .TimeInWaveSec = static_cast<f32>(Drawn.TimeSec - (WavesBefore * PeriodSec)),
    };
}

bool Renderer::ImplState::PrepareSea(const FrameState& F, GpuSceneGlobals& Globals) {
    const auto Object = std::ranges::find_if(ActiveScene.Objects, &RenderObject::IsSea);
    if (!ActiveScene.Sea || Object == ActiveScene.Objects.end()) {
        return true;
    }
    const RenderSea& Drawn = *ActiveScene.Sea;
    if (!UploadSeaWaves(Drawn, F.RingSlot)) {
        PLANA_LOG_ERROR("The waves of the sea could not be uploaded");
        return false;
    }
    if (!UploadSeaShore(Drawn)) {
        PLANA_LOG_ERROR("The shore of the sea could not be uploaded");
        return false;
    }
    const core::Vec3 AxisX = Object->Rotation * core::Axis::Right;
    Globals.SeaAxisX = glm::normalize(core::Vec2{AxisX.x, AxisX.z});
    const core::Vec3 Origin = Object->WorldPosition.ToCameraRelative(F.Camera.WorldOrigin);
    Globals.SeaLevelY = Origin.y;
    Globals.SeaOrigin = {Origin.x, Origin.z};
    Globals.SeaShore = MakeSeaShore(Drawn, *Object);
    for (u32 Patch = 0; Patch < SeaPatchCount; ++Patch) {
        Globals.SeaWavesBindless[Patch] = Sea.Waves[F.RingSlot][Patch].BindlessIndex;
        Globals.SeaPatchSizesM[static_cast<i32>(Patch)] = Drawn.Patches[Patch].SizeM;
    }

    const core::Vec3 Camera =
        glm::inverse(Object->Rotation) * core::Vec3{F.Camera.WorldOrigin.OffsetFrom(Object->WorldPosition)};
    const core::Vec2 Center = glm::clamp(core::Vec2{Camera.x, Camera.z}, -Drawn.HalfExtentsXzM, Drawn.HalfExtentsXzM);
    const core::Vec3 Ahead = glm::inverse(Object->Rotation) * F.Camera.Forward;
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
        .FirstCircleM = std::max(0.15f, 0.08f * std::abs(Camera.y)),
        .ViewAngleRad = std::atan2(Ahead.z, Ahead.x),
        .PatchSizesM = Globals.SeaPatchSizesM,
        .Shore = Globals.SeaShore,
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
