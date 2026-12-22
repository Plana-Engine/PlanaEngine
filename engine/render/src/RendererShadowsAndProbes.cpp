#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureLocalShadowAtlas(u32 Resolution) {
    if (Shadows.LocalShadowAtlasTexture.IsValid() && Shadows.LocalShadowAtlasResolution == Resolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureLocalShadowAtlas");
    if (Shadows.LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex) {
        RhiDevice.UnregisterBindlessShadowArray(Shadows.LocalShadowAtlasBindless);
        Shadows.LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    }
    if (Shadows.LocalShadowAtlasTexture.IsValid()) {
        RhiDevice.DestroyTexture(Shadows.LocalShadowAtlasTexture);
        Shadows.LocalShadowAtlasTexture = {};
    }
    Shadows.LocalShadowAtlasTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .ArrayLayers = 1,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "LocalShadowAtlas",
        }
    );
    if (!Shadows.LocalShadowAtlasTexture.IsValid()) {
        Shadows.LocalShadowAtlasResolution = 0;
        return false;
    }
    Shadows.LocalShadowAtlasBindless =
        RhiDevice.RegisterBindlessShadowArray(Shadows.LocalShadowAtlasTexture, ShadowCompareSampler);
    Shadows.LocalShadowAtlasResolution = Resolution;
    Shadows.LocalShadowAtlasState = rhi::ResourceState::Undefined;
    return Shadows.LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex;
}

bool Renderer::ImplState::PrepareLocalShadows(const CameraData& Camera) {
    Shadows.LocalShadowViews.clear();
    Shadows.CpuLocalShadows.clear();
    Shadows.ShadowCandidates.clear();
    const RenderLocalLightSettings& Settings = ActiveScene.LocalLightSettings;
    if (Settings.MaxShadowedLights == 0u) {
        return true;
    }
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
        const RenderLocalLight& Light = Lights[Index];
        if (!Light.CastShadows || !IsLightSphereInFrustum(Index, Camera)) {
            continue;
        }
        const core::Vec3 Position = core::Vec3(LightClusters.CpuLocalLights[Index].PositionAndRange);
        const f32 Distance = std::max(glm::length(Position), 0.5f);
        Shadows.ShadowCandidates.push_back(
            LocalShadowCandidate{
                .LightIndex = Index,
                .Priority = std::max(Light.RangeM, 0.01f) / Distance,
                .IsPoint = Light.Type == RenderLocalLightType::Point,
            }
        );
    }
    AllocateLocalShadowTiles(
        Shadows.ShadowCandidates,
        Settings.MaxShadowedLights,
        interop::LocalShadowViewCount,
        Settings.ShadowAtlasResolution,
        Shadows.ShadowTiles
    );
    if (Shadows.ShadowTiles.empty()) {
        return true;
    }
    if (!EnsureLocalShadowAtlas(Settings.ShadowAtlasResolution)) {
        return false;
    }

    const f32 AtlasF = static_cast<f32>(Shadows.LocalShadowAtlasResolution);
    for (const LocalShadowTile& Tile : Shadows.ShadowTiles) {
        GpuLocalLight& Gpu = LightClusters.CpuLocalLights[Tile.LightIndex];
        const core::Mat4 ViewProj = BuildLocalShadowViewProj(Lights[Tile.LightIndex], Gpu, Tile);
        if (Tile.Face == 0u) {
            Gpu.SpotParams.w = static_cast<f32>(Shadows.LocalShadowViews.size());
        }
        Shadows.CpuLocalShadows.push_back(
            GpuLocalShadow{
                .CameraRelativeViewProj = ViewProj,
                .AtlasRect = core::Vec4{
                    static_cast<f32>(Tile.X) / AtlasF,
                    static_cast<f32>(Tile.Y) / AtlasF,
                    static_cast<f32>(Tile.Size) / AtlasF,
                    static_cast<f32>(Tile.Size) / AtlasF,
                },
            }
        );
        Shadows.LocalShadowViews.push_back(
            LocalShadowView{.ViewProj = ViewProj, .X = Tile.X, .Y = Tile.Y, .Size = Tile.Size}
        );
    }
    return true;
}

core::Mat4 Renderer::ImplState::BuildLocalShadowViewProj(
    const RenderLocalLight& Light,
    const GpuLocalLight& Gpu,
    const LocalShadowTile& Tile
) {
    constexpr f32 PointShadowGuardTexels = 3.0f;
    const core::Vec3 Position = core::Vec3(Gpu.PositionAndRange);
    const f32 Range = Gpu.PositionAndRange.w;
    const f32 NearPlane = std::max(0.05f, Range * 0.002f);
    if (Light.Type == RenderLocalLightType::Point) {
        static_assert(LocalShadowPointFaceCount == ReflectionProbeFaceCount, "both are the six cube map faces");
        const f32 TangentHalfFov = 1.0f + (2.0f * PointShadowGuardTexels / static_cast<f32>(std::max(Tile.Size, 8u)));
        return glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, Range) *
            BuildCubeFaceView(Tile.Face, Position);
    }
    const core::Vec3 Direction = core::Vec3(Gpu.DirectionAndCosOuter);
    const core::Vec3 Up = (std::abs(Direction.y) > 0.99f) ? -core::Axis::Forward : core::Axis::Up;
    const f32 FovY = std::min((Light.OuterConeRadians * 2.0f) + glm::radians(2.0f), glm::radians(176.0f));
    return glm::perspectiveRH_ZO(FovY, 1.0f, NearPlane, Range) * glm::lookAtRH(Position, Position + Direction, Up);
}

bool Renderer::ImplState::EnsureShadowMapArray(u32 DesiredResolution) {
    const u32 ClampedResolution = std::clamp(DesiredResolution, 256u, 4096u);
    if (Shadows.ShadowArrayTexture.IsValid() && Shadows.ShadowMapResolution == ClampedResolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureShadowMapArray::Recreate");

    if (Shadows.ShadowArrayBindless != rhi::Device::InvalidBindlessIndex) {
        RhiDevice.UnregisterBindlessShadowArray(Shadows.ShadowArrayBindless);
        Shadows.ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
    }
    if (Shadows.ShadowArrayTexture.IsValid()) {
        RhiDevice.DestroyTexture(Shadows.ShadowArrayTexture);
        Shadows.ShadowArrayTexture = {};
    }

    Shadows.ShadowArrayTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ClampedResolution,
            .Height = ClampedResolution,
            .MipLevels = 1,
            .ArrayLayers = 4,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "CsmShadowDepthArray",
        }
    );
    if (!Shadows.ShadowArrayTexture.IsValid()) {
        return false;
    }

    Shadows.ShadowArrayBindless =
        RhiDevice.RegisterBindlessShadowArray(Shadows.ShadowArrayTexture, ShadowCompareSampler);
    Shadows.ShadowMapResolution = ClampedResolution;
    Shadows.ShadowArrayState = rhi::ResourceState::Undefined;
    return Shadows.ShadowArrayBindless != rhi::Device::InvalidBindlessIndex;
}

bool Renderer::ImplState::EnsureCasterMap(CasterMap& Map, u32 Resolution) {
    if (Map.Resolution == Resolution) {
        return true;
    }
    if (Map.Bindless != rhi::Device::InvalidBindlessIndex) {
        RhiDevice.UnregisterBindlessTexture(Map.Bindless);
    }
    if (Map.Texture.IsValid()) {
        RhiDevice.DestroyTexture(Map.Texture);
    }
    Map = {};
    if (Resolution == 0u) {
        return true;
    }
    Map.Texture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .PixelFormat = CasterMapFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ShadowCasterMap",
        }
    );
    if (!Map.Texture.IsValid()) {
        return false;
    }
    Map.Bindless = RhiDevice.RegisterBindlessTexture(Map.Texture, LinearClampSampler);
    Map.Resolution = Resolution;
    return Map.Bindless != rhi::Device::InvalidBindlessIndex;
}

bool Renderer::ImplState::NeedsLocalCasterMap() const {
    return Shadows.CascadeCasterMaps[0].Texture.IsValid() && !Shadows.LocalShadowViews.empty() &&
        LightClusters.LastToonKeyLightIndex < LightClusters.CpuLocalLights.size();
}

void Renderer::ImplState::AddShadowPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;

    const u32 ShadowResolution = Shadows.ShadowMapResolution;
    for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
        const core::Mat4 CascadeMatrix = CascadeMatrices[CascadeIndex];
        const RenderGraphTextureHandle CasterMapTarget = F.RenderGraphCascadeCasterMaps[CascadeIndex];
        const rhi::GraphicsPipelineHandle Pipeline =
            CasterMapTarget.IsValid() ? Pipelines.CsmShadowWithCasterPipeline : Pipelines.CsmShadowPipeline;
        Graph.AddPass(
            "CsmShadowPass_" + std::to_string(CascadeIndex),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RenderGraphShadowArray, 0, CascadeIndex, true, 1.0f);
                if (CasterMapTarget.IsValid()) {
                    Builder.WriteColor(CasterMapTarget, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                }
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this,
             Pipeline,
             RingSlot,
             CascadeIndex,
             CascadeMatrix,
             ShadowResolution,
             PbrInstanceCount,
             IndirectSliceCapacity](rhi::CommandList& PassCommand) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetViewportAndScissor(ShadowResolution, ShadowResolution, true);
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                ShadowPushConstants Push{};
                Push.LightViewProj = CascadeMatrix;
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
                Push.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
                Push.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
                Push.BonePaletteBufferBindless = FrameBuffers.BonePaletteBindless[RingSlot];
                Push.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
                Push.ActiveMorphBufferBindless = FrameBuffers.ActiveMorphBindless[RingSlot];
                PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);

                const u64 CommandOffset =
                    static_cast<u64>(CascadeIndex) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.DrawIndexedIndirectCount(
                    FrameBuffers.IndirectBuffers[RingSlot],
                    CommandOffset,
                    FrameBuffers.DrawCountBuffers[RingSlot],
                    CascadeIndex * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    if (!FrameLocalShadowViews.empty()) {
        RenderGraphLocalShadowAtlas = Graph.ImportTexture(
            "LocalShadowAtlas",
            Shadows.LocalShadowAtlasTexture,
            Shadows.LocalShadowAtlasState,
            1u,
            1u
        );
        LastStats.LocalShadowTiles = static_cast<u32>(FrameLocalShadowViews.size());
        const rhi::GraphicsPipelineHandle Pipeline = F.RenderGraphLocalCasterMap.IsValid()
            ? Pipelines.LocalShadowWithCasterPipeline
            : Pipelines.LocalShadowPipeline;
        Graph.AddPass(
            "LocalShadowAtlasPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RenderGraphLocalShadowAtlas, 0, 0, true, 1.0f);
                if (F.RenderGraphLocalCasterMap.IsValid()) {
                    Builder.WriteColor(F.RenderGraphLocalCasterMap, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                }
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, Pipeline, RingSlot, PbrInstanceCount, IndirectSliceCapacity, FrameLocalShadowViews](
                rhi::CommandList& PassCommand
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
                for (u32 TileIndex = 0; TileIndex < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIndex) {
                    const LocalShadowView& View = FrameLocalShadowViews[TileIndex];
                    PassCommand.SetViewportRect(
                        static_cast<i32>(View.X),
                        static_cast<i32>(View.Y),
                        View.Size,
                        View.Size,
                        true
                    );
                    ShadowPushConstants Push{};
                    Push.LightViewProj = View.ViewProj;
                    Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                    Push.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
                    Push.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
                    Push.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
                    Push.BonePaletteBufferBindless = FrameBuffers.BonePaletteBindless[RingSlot];
                    Push.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
                    Push.ActiveMorphBufferBindless = FrameBuffers.ActiveMorphBindless[RingSlot];
                    PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);

                    const u32 Slot = interop::IndirectViewLocalShadow0 + TileIndex;
                    const u64 CommandOffset =
                        static_cast<u64>(Slot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        FrameBuffers.IndirectBuffers[RingSlot],
                        CommandOffset,
                        FrameBuffers.DrawCountBuffers[RingSlot],
                        Slot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
            }
        );
    }
}

void Renderer::ImplState::BakeIblEnvironmentIfNeeded(
    const core::Vec3& SafeSunDirection,
    const RenderEnvironmentSettings& Environment
) {
    const auto VectorDiff = [](const core::Vec3& A, const core::Vec3& B) {
        return glm::length(A - B) > 0.005f;
    };
    const u32 SkyTexture = !Environment.SkyTexturePath.empty() && Assets != nullptr
        ? AssetCache.ResolveTexture(*Assets, Environment.SkyTexturePath, true)
        : rhi::Device::InvalidBindlessIndex;
    const bool SameSkyTexture =
        SkyTexture == Ibl.BakedSkyTexture && Environment.SkyYawRadians == Ibl.BakedSkyYawRadians;
    const bool IsPanorama = SkyTexture != rhi::Device::InvalidBindlessIndex;
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    const SkyCubeSizes Cubes = IsPanorama ? PanoramaSkyCubes(Advanced.SkyPanoramaCubeResolution)
                                          : GradientSkyCubes(Advanced.SkyGradientCubeResolution);
    if (!Ibl.IblDirty && Ibl.BrdfLutBaked && SameSkyTexture && Cubes == Ibl.CubeSizes &&
        Advanced.SkyLightSampleCount == Ibl.BakedSampleCount && !VectorDiff(SafeSunDirection, Ibl.BakedSunDirection) &&
        !VectorDiff(Environment.SkyZenithColor, Ibl.BakedZenith) &&
        !VectorDiff(Environment.SkyHorizonColor, Ibl.BakedHorizon) &&
        !VectorDiff(Environment.GroundColor, Ibl.BakedGround)) {
        return;
    }

    PLANA_PROFILE_SCOPE("Renderer::BakeIblEnvironment");
    const u32 PanoramaCubeDimension = IsPanorama ? Cubes.SkyDimension : 0u;
    if (Cubes != Ibl.CubeSizes && !CreateSkyCubes(Cubes)) {
        PLANA_LOG_ERROR("Failed to create the sky cubemaps");
        return;
    }
    const bool Baked = RhiDevice.ImmediateSubmit([&](rhi::CommandList& BakeCommand) {
        BakeCommand
            .TextureTransition(Ibl.SkyCubeTexture, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
        BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
        for (u32 Mip = 0; Mip < Cubes.SkyMips; ++Mip) {
            const u32 MipDimension = std::max(1u, Cubes.SkyDimension >> Mip);
            for (u32 Face = 0; Face < 6u; ++Face) {
                rhi::RenderingInfo Info{};
                Info.RenderAreaWidth = MipDimension;
                Info.RenderAreaHeight = MipDimension;
                Info.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = Ibl.SkyCubeTexture,
                        .LoadClear = false,
                        .Store = true,
                        .UseSubresource = true,
                        .MipLevel = Mip,
                        .ArrayLayer = Face,
                    }
                );
                BakeCommand.BeginRendering(Info);
                BakeCommand.SetViewportAndScissor(MipDimension, MipDimension, false);

                IblBakePushConstants Push{};
                Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, 0.0f};
                Push.ZenithColor = core::Vec4{Environment.SkyZenithColor, 1.0f};
                Push.HorizonColor = core::Vec4{Environment.SkyHorizonColor, 1.0f};
                Push.GroundColor = core::Vec4{Environment.GroundColor, 1.0f};
                Push.Mode = 0;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = Ibl.SkyCubeBindless;
                Push.SampleCount = 1;
                Push.SkyTextureBindless = SkyTexture;
                Push.SkyYawRadians = Environment.SkyYawRadians;
                Push.PanoramaCubeDimension = MipDimension;
                BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                BakeCommand.Draw(3, 1, 0, 0);
                BakeCommand.EndRendering();
            }
        }
        BakeCommand
            .TextureTransition(Ibl.SkyCubeTexture, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);

        BakeCommand.TextureTransition(
            Ibl.IrradianceCubeTexture,
            rhi::ResourceState::Undefined,
            rhi::ResourceState::ColorAttachment
        );
        BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
        for (u32 Face = 0; Face < 6u; ++Face) {
            rhi::RenderingInfo Info{};
            Info.RenderAreaWidth = IrradianceCubeDimension;
            Info.RenderAreaHeight = IrradianceCubeDimension;
            Info.ColorAttachments.push_back(
                rhi::RenderAttachment{
                    .Texture = Ibl.IrradianceCubeTexture,
                    .LoadClear = false,
                    .Store = true,
                    .UseSubresource = true,
                    .MipLevel = 0,
                    .ArrayLayer = Face,
                }
            );
            BakeCommand.BeginRendering(Info);
            BakeCommand.SetViewportAndScissor(IrradianceCubeDimension, IrradianceCubeDimension, false);

            IblBakePushConstants Push{};
            Push.Mode = 1;
            Push.FaceIndex = Face;
            Push.SourceCubeBindless = Ibl.SkyCubeBindless;
            Push.SampleCount = Advanced.SkyLightSampleCount;
            Push.PanoramaCubeDimension = PanoramaCubeDimension;
            BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
            BakeCommand.Draw(3, 1, 0, 0);
            BakeCommand.EndRendering();
        }
        BakeCommand.TextureTransition(
            Ibl.IrradianceCubeTexture,
            rhi::ResourceState::ColorAttachment,
            rhi::ResourceState::ShaderRead
        );

        BakeCommand.TextureTransition(
            Ibl.PrefilteredCubeTexture,
            rhi::ResourceState::Undefined,
            rhi::ResourceState::ColorAttachment
        );
        BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
        for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
            const u32 MipDimension = std::max(1u, Cubes.PrefilterDimension >> Mip);
            const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
            for (u32 Face = 0; Face < 6u; ++Face) {
                rhi::RenderingInfo Info{};
                Info.RenderAreaWidth = MipDimension;
                Info.RenderAreaHeight = MipDimension;
                Info.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = Ibl.PrefilteredCubeTexture,
                        .LoadClear = false,
                        .Store = true,
                        .UseSubresource = true,
                        .MipLevel = Mip,
                        .ArrayLayer = Face,
                    }
                );
                BakeCommand.BeginRendering(Info);
                BakeCommand.SetViewportAndScissor(MipDimension, MipDimension, false);

                IblBakePushConstants Push{};
                Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, Roughness};
                Push.Mode = 2;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = Ibl.SkyCubeBindless;
                Push.SampleCount = Advanced.SkyLightSampleCount;
                Push.PanoramaCubeDimension = PanoramaCubeDimension;
                BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                BakeCommand.Draw(3, 1, 0, 0);
                BakeCommand.EndRendering();
            }
        }
        BakeCommand.TextureTransition(
            Ibl.PrefilteredCubeTexture,
            rhi::ResourceState::ColorAttachment,
            rhi::ResourceState::ShaderRead
        );

        if (!Ibl.BrdfLutBaked) {
            BakeCommand.TextureTransition(
                Ibl.BrdfLutTexture,
                rhi::ResourceState::Undefined,
                rhi::ResourceState::ColorAttachment
            );
            rhi::RenderingInfo LutInfo{};
            LutInfo.RenderAreaWidth = BrdfLutDimension;
            LutInfo.RenderAreaHeight = BrdfLutDimension;
            LutInfo.ColorAttachments.push_back(
                rhi::RenderAttachment{
                    .Texture = Ibl.BrdfLutTexture,
                    .LoadClear = false,
                    .Store = true,
                }
            );
            BakeCommand.BeginRendering(LutInfo);
            BakeCommand.SetViewportAndScissor(BrdfLutDimension, BrdfLutDimension, false);
            BakeCommand.BindGraphicsPipeline(Pipelines.IblBrdfLutPipeline);

            IblBakePushConstants Push{};
            Push.Mode = 3;
            Push.SampleCount = 128;
            BakeCommand.PushConstants(Pipelines.IblBrdfLutPipeline, &Push, sizeof(Push), 0);
            BakeCommand.Draw(3, 1, 0, 0);
            BakeCommand.EndRendering();
            BakeCommand.TextureTransition(
                Ibl.BrdfLutTexture,
                rhi::ResourceState::ColorAttachment,
                rhi::ResourceState::ShaderRead
            );
        }
    });
    if (!Baked) {
        return;
    }

    Ibl.BrdfLutBaked = true;
    Ibl.BakedSunDirection = SafeSunDirection;
    Ibl.BakedZenith = Environment.SkyZenithColor;
    Ibl.BakedHorizon = Environment.SkyHorizonColor;
    Ibl.BakedGround = Environment.GroundColor;
    Ibl.BakedSkyTexture = SkyTexture;
    Ibl.BakedSkyYawRadians = Environment.SkyYawRadians;
    Ibl.BakedSampleCount = Advanced.SkyLightSampleCount;
    Ibl.IblDirty = false;
}

void Renderer::ImplState::DestroyReflectionProbeTextures() {
    const auto DestroyCube = [&](rhi::TextureHandle Cube, u32 Bindless) {
        RhiDevice.UnregisterBindlessCubemap(Bindless);
        RhiDevice.DestroyTexture(Cube);
    };
    UnregisterAndDestroyTexture(Probes.FaceColor, Probes.FaceColorBindless);
    RhiDevice.DestroyTexture(Probes.FaceVelocity);
    RhiDevice.DestroyTexture(Probes.FaceDepth);
    DestroyCube(Probes.CaptureCube, Probes.CaptureCubeBindless);
    DestroyCube(Probes.SourceCube, Probes.SourceCubeBindless);
    Probes.FaceColorState = rhi::ResourceState::Undefined;
    Probes.FaceVelocityState = rhi::ResourceState::Undefined;
    Probes.FaceDepthState = rhi::ResourceState::Undefined;
    Probes.CaptureCubeState = rhi::ResourceState::Undefined;
    Probes.SourceCubeState = rhi::ResourceState::Undefined;
    for (ReflectionProbeSlot& Slot : Probes.Slots) {
        if (Slot.Irradiance.IsValid()) {
            DestroyCube(Slot.Irradiance, Slot.IrradianceBindless);
            DestroyCube(Slot.Prefiltered, Slot.PrefilteredBindless);
        }
        Slot = ReflectionProbeSlot{};
    }
}

bool Renderer::ImplState::EnsureReflectionProbeTargets(u32 Resolution) {
    if (Probes.FaceColor.IsValid()) {
        if (Probes.Resolution == Resolution) {
            return true;
        }
        DestroyReflectionProbeTextures();
    }
    Probes.Resolution = Resolution;
    const auto Create = [&](rhi::Format Format, rhi::TextureUsage Usage, bool Cube, u32 Mips, const char* Name) {
        return RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Probes.Resolution,
                .Height = Probes.Resolution,
                .MipLevels = Mips,
                .ArrayLayers = Cube ? 6u : 1u,
                .Dimension = Cube ? rhi::TextureDimension::TextureCube : rhi::TextureDimension::Texture2D,
                .PixelFormat = Format,
                .Usage = Usage,
                .DebugName = Name,
            }
        );
    };
    const rhi::TextureUsage ColorSampled = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    Probes.FaceColor = Create(rhi::Format::RGBA16Float, ColorSampled, false, 1u, "ReflectionProbeFaceColor");
    Probes.FaceVelocity =
        Create(rhi::Format::RG16Float, rhi::TextureUsage::ColorAttachment, false, 1u, "ReflectionProbeFaceVelocity");
    Probes.FaceDepth =
        Create(rhi::Format::D32Float, rhi::TextureUsage::DepthStencilAttachment, false, 1u, "ReflectionProbeFaceDepth");
    Probes.CaptureCube = Create(rhi::Format::RGBA16Float, ColorSampled, true, 1u, "ReflectionProbeCaptureCube");
    Probes.SourceCube =
        Create(rhi::Format::RGBA16Float, ColorSampled, true, ProbeSourceMips, "ReflectionProbeSourceCube");
    if (!Probes.FaceColor.IsValid() || !Probes.FaceVelocity.IsValid() || !Probes.FaceDepth.IsValid() ||
        !Probes.CaptureCube.IsValid() || !Probes.SourceCube.IsValid()) {
        PLANA_LOG_ERROR("Failed to create the reflection probe capture targets");
        return false;
    }
    Probes.FaceColorBindless = RhiDevice.RegisterBindlessTexture(Probes.FaceColor, LinearClampSampler);
    Probes.CaptureCubeBindless = RhiDevice.RegisterBindlessCubemap(Probes.CaptureCube, LinearClampSampler);
    Probes.SourceCubeBindless = RhiDevice.RegisterBindlessCubemap(Probes.SourceCube, LinearClampSampler);
    return true;
}

bool Renderer::ImplState::EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot) {
    if (Slot.Irradiance.IsValid()) {
        return true;
    }
    const auto CreateCube = [&](u32 Dimension, u32 Mips, const char* Name) {
        return RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Dimension,
                .Height = Dimension,
                .MipLevels = Mips,
                .ArrayLayers = 6,
                .Dimension = rhi::TextureDimension::TextureCube,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = Name,
            }
        );
    };
    Slot.Irradiance = CreateCube(IrradianceCubeDimension, 1u, "ReflectionProbeIrradianceCube");
    Slot.Prefiltered = CreateCube(Probes.Resolution / 2u, PrefilterCubeMips, "ReflectionProbePrefilteredCube");
    if (!Slot.Irradiance.IsValid() || !Slot.Prefiltered.IsValid()) {
        PLANA_LOG_ERROR("Failed to create reflection probe cubemaps");
        return false;
    }
    Slot.IrradianceBindless = RhiDevice.RegisterBindlessCubemap(Slot.Irradiance, LinearClampSampler);
    Slot.PrefilteredBindless = RhiDevice.RegisterBindlessCubemap(Slot.Prefiltered, LinearClampSampler);
    return true;
}

void Renderer::ImplState::UpdateReflectionProbeContentRevision(const core::Vec3& SafeSun) {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const std::array<f32, 21> Values{
        SafeSun.x,
        SafeSun.y,
        SafeSun.z,
        Environment.SunColor.x * Environment.SunIntensity,
        Environment.SunColor.y * Environment.SunIntensity,
        Environment.SunColor.z * Environment.SunIntensity,
        Environment.IblIntensity,
        Environment.SkyZenithColor.x,
        Environment.SkyZenithColor.y,
        Environment.SkyZenithColor.z,
        Environment.SkyHorizonColor.x,
        Environment.SkyHorizonColor.y,
        Environment.SkyHorizonColor.z,
        Environment.GroundColor.x,
        Environment.GroundColor.y,
        Environment.GroundColor.z,
        static_cast<f32>(Ibl.BakedSkyTexture),
        Ibl.BakedSkyYawRadians,
        static_cast<f32>(ActiveScene.PostProcess.Advanced.SkyLightSampleCount),
        static_cast<f32>(ActiveScene.Objects.size()),
        static_cast<f32>(ActiveScene.LocalLights.size()),
    };
    u64 Signature = 0xCBF29CE484222325ULL;
    for (const f32 Value : Values) {
        Signature = (Signature ^ std::bit_cast<u32>(Value)) * 0x100000001B3ULL;
    }
    if (AssetCache.GetLastFrameUploadedBytes() > 0u || Signature != Probes.ContentSignature) {
        ++Probes.ContentRevision;
        Probes.ContentSignature = Signature;
        Probes.QuietFrames = 0;
    } else if (Probes.QuietFrames < ProbeQuietFramesBeforeCapture) {
        ++Probes.QuietFrames;
    }
}

void Renderer::ImplState::PrepareReflectionProbes(
    const CameraData& Camera,
    u32 RingSlot,
    const core::Vec3& SafeSun,
    GpuSceneGlobals& Globals
) {
    Probes.Capture = ReflectionProbeCapturePlan{};
    Probes.CpuProbes.clear();
    const std::vector<RenderReflectionProbe>& SceneProbes = ActiveScene.ReflectionProbes;
    if (SceneProbes.empty() || !EnsureReflectionProbeTargets(ActiveScene.PostProcess.ReflectionProbeResolution)) {
        return;
    }
    UpdateReflectionProbeContentRevision(SafeSun);
    const std::vector<u32> Order = OrderReflectionProbes(SceneProbes);
    const std::vector<u32> SlotOfOrder = AssignReflectionProbeSlots(SceneProbes, Order, Probes.SlotEntityIds);
    const bool CaptureAllowed = Probes.QuietFrames >= ProbeQuietFramesBeforeCapture ||
        Probes.FramesSinceCapture >= ProbeMaxFramesBetweenCaptures;
    const f32 InverseIblIntensity = 1.0f / std::max(ActiveScene.Environment.IblIntensity, 1.0e-4f);
    for (usize OrderIndex = 0; OrderIndex < Order.size(); ++OrderIndex) {
        const RenderReflectionProbe& Probe = SceneProbes[Order[OrderIndex]];
        const u32 SlotIndex = SlotOfOrder[OrderIndex];
        ReflectionProbeSlot& Slot = Probes.Slots[SlotIndex];
        if (!EnsureReflectionProbeSlotTextures(Slot)) {
            continue;
        }
        const core::Vec3 Center = Probe.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        const u64 Key = ComputeReflectionProbeCaptureKey(Probe, Probes.ContentRevision);
        if (Slot.CapturedKey != Key && CaptureAllowed && !Probes.Capture.Active) {
            PlanReflectionProbeCapture(Camera, SlotIndex, Center);
            Slot.CapturedKey = Key;
        }
        if (Slot.CapturedKey == 0) {
            continue;
        }
        Probes.CpuProbes.push_back(
            GpuReflectionProbe{
                .CenterAndBlendDistance = core::Vec4{Center, std::max(Probe.BlendDistanceM, 0.01f)},
                .HalfExtentsAndIntensity = core::Vec4{Probe.HalfExtentsM, InverseIblIntensity},
                .PrefilteredCubeBindless = Slot.PrefilteredBindless,
                .IrradianceCubeBindless = Slot.IrradianceBindless,
            }
        );
    }
    if (Probes.Capture.Active) {
        Probes.FramesSinceCapture = 0;
        ++Probes.CapturesDone;
        UploadReflectionProbeFaceGlobals(RingSlot, Globals);
    } else if (Probes.FramesSinceCapture < ProbeMaxFramesBetweenCaptures) {
        ++Probes.FramesSinceCapture;
    }
    if (Probes.CpuProbes.empty()) {
        return;
    }
    const usize Bytes = Probes.CpuProbes.size() * sizeof(GpuReflectionProbe);
    if (!Probes.ProbeRing.Ensure(RhiDevice, Bytes, "ReflectionProbes")) {
        return;
    }
    Probes.ProbeRing.Upload(RhiDevice, RingSlot, Probes.CpuProbes.data(), Bytes);
    Globals.ReflectionProbeBufferBindless = Probes.ProbeRing.Bindless[RingSlot];
    Globals.ReflectionProbeCount = static_cast<u32>(Probes.CpuProbes.size());
}

void Renderer::ImplState::PlanReflectionProbeCapture(
    const CameraData& Camera,
    u32 SlotIndex,
    const core::Vec3& Center
) {
    constexpr f32 NearPlane = 0.05f;
    const f32 FarPlane = std::max(Camera.FarPlane, 100.0f);
    const f32 TangentHalfFov = 1.0f + (2.0f / static_cast<f32>(Probes.Resolution));
    const core::Mat4 Projection = glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, FarPlane);
    Probes.Capture.Active = true;
    Probes.Capture.SlotIndex = SlotIndex;
    Probes.Capture.Center = Center;
    Probes.Capture.NearFarTangent = core::Vec3{NearPlane, FarPlane, TangentHalfFov};
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        Probes.Capture.FaceViewProj[Face] = Projection * BuildCubeFaceView(Face, Center);
        Probes.Capture.FaceRotationViewProj[Face] = Projection * BuildCubeFaceView(Face, core::Vec3{0.0f, 0.0f, 0.0f});
    }
}

void Renderer::ImplState::UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals) {
    const ReflectionProbeCapturePlan& Capture = Probes.Capture;
    const f32 Dimension = static_cast<f32>(Probes.Resolution);
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        GpuSceneGlobals FaceGlobals = MainGlobals;
        FaceGlobals.CameraRelativeViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.UnjitteredViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.PreviousUnjitteredViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.InverseViewProj = glm::inverse(Capture.FaceRotationViewProj[Face]);
        FaceGlobals.CameraRelativeView = BuildCubeFaceView(Face, Capture.Center);
        FaceGlobals.ViewportSizeAndInverse = core::Vec4{Dimension, Dimension, 1.0f / Dimension, 1.0f / Dimension};
        FaceGlobals.CameraParams =
            core::Vec4{Capture.NearFarTangent.x, Capture.NearFarTangent.y, Capture.NearFarTangent.z, 1.0f};
        FaceGlobals.PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.ToonHairDepthBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.ScreenOcclusionBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.ScreenReflectionBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.VisualizationMode = 0;
        FaceGlobals.ClusterTilesX = 0;
        FaceGlobals.ReflectionProbeBufferBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.ReflectionProbeCount = 0;
        FaceGlobals.FogParamsBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
        FaceGlobals.ShadingEyePosition = core::Vec4{Capture.Center, 0.0f};
        if (Probes.FaceGlobals[Face].Ensure(RhiDevice, sizeof(GpuSceneGlobals), "ReflectionProbeFaceGlobals")) {
            Probes.FaceGlobals[Face].Upload(RhiDevice, RingSlot, &FaceGlobals, sizeof(GpuSceneGlobals));
        }
    }
}

void Renderer::ImplState::AddReflectionProbeCapturePasses(FrameState& F) {
    LastStats.ReflectionProbes = static_cast<u32>(Probes.CpuProbes.size());
    if (!Probes.Capture.Active) {
        return;
    }
    LastStats.ReflectionProbeCaptured = true;
    LastStats.ReflectionProbeCaptures = Probes.CapturesDone;
    F.RenderGraphProbeFaceColor =
        Graph.ImportTexture("ReflectionProbeFaceColor", Probes.FaceColor, Probes.FaceColorState);
    F.RenderGraphProbeFaceVelocity =
        Graph.ImportTexture("ReflectionProbeFaceVelocity", Probes.FaceVelocity, Probes.FaceVelocityState);
    F.RenderGraphProbeFaceDepth =
        Graph.ImportTexture("ReflectionProbeFaceDepth", Probes.FaceDepth, Probes.FaceDepthState);
    F.RenderGraphProbeCaptureCube =
        Graph.ImportTexture("ReflectionProbeCaptureCube", Probes.CaptureCube, Probes.CaptureCubeState, 1u, 6u);

    const u32 RingSlot = F.RingSlot;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        const u32 FaceGlobalsBindless = Probes.FaceGlobals[Face].Bindless[RingSlot];
        Graph.AddPass(
            "ReflectionProbeFacePass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(F.RenderGraphProbeFaceColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
                Builder.WriteColor(F.RenderGraphProbeFaceVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteDepth(F.RenderGraphProbeFaceDepth, true, 1.0f);
                Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(F.RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(F.RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, Face, FaceGlobalsBindless, PbrInstanceCount, IndirectSliceCapacity](
                rhi::CommandList& PassCommand
            ) {
                PassCommand.SetViewportAndScissor(Probes.Resolution, Probes.Resolution, true);
                if (PbrInstanceCount > 0u) {
                    PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                    PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
                    PbrPushConstants PbrPush{};
                    PbrPush.GlobalsBufferBindless = FaceGlobalsBindless;
                    PbrPush.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                    PassCommand.BindGraphicsPipeline(Pipelines.PbrDoubleSidedPipeline);
                    PassCommand.PushConstants(Pipelines.PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u32 Slot = interop::IndirectViewProbeFace0 + Face;
                    const u64 CommandOffset =
                        static_cast<u64>(Slot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        FrameBuffers.IndirectBuffers[RingSlot],
                        CommandOffset,
                        FrameBuffers.DrawCountBuffers[RingSlot],
                        Slot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
                PassCommand.SetViewportAndScissor(Probes.Resolution, Probes.Resolution, false);
                PassCommand.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
                SkyboxPushConstants SkyPush{};
                SkyPush.GlobalsBufferBindless = FaceGlobalsBindless;
                PassCommand.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );

        const core::Mat4 RotationViewProj = Probes.Capture.FaceRotationViewProj[Face];
        Graph.AddPass(
            "ReflectionProbeCopyPass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(F.RenderGraphProbeCaptureCube, 0u, Face, false);
                Builder.ReadTexture(F.RenderGraphProbeFaceColor, rhi::ResourceState::ShaderRead);
            },
            [this, Face, RotationViewProj](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(Probes.Resolution, Probes.Resolution, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                ReflectionProbeCapturePushConstants Push{};
                Push.FaceViewProj = RotationViewProj;
                Push.Mode = 0u;
                Push.FaceIndex = Face;
                Push.SourceBindless = Probes.FaceColorBindless;
                Push.TargetDimension = Probes.Resolution;
                PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
            }
        );
    }
    AddReflectionProbeFilterPasses(F);
}

void Renderer::ImplState::AddReflectionProbeFilterPasses(FrameState& F) {
    ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];
    F.RenderGraphProbeSourceCube =
        Graph
            .ImportTexture("ReflectionProbeSourceCube", Probes.SourceCube, Probes.SourceCubeState, ProbeSourceMips, 6u);
    F.RenderGraphProbeIrradiance =
        Graph.ImportTexture("ReflectionProbeIrradiance", Slot.Irradiance, Slot.IrradianceState, 1u, 6u);
    F.RenderGraphProbePrefiltered = Graph.ImportTexture(
        "ReflectionProbePrefiltered",
        Slot.Prefiltered,
        Slot.PrefilteredState,
        PrefilterCubeMips,
        6u
    );

    const auto AddCubeFacePass = [&](std::string Name,
                                     RenderGraphTextureHandle Target,
                                     RenderGraphTextureHandle Source,
                                     u32 Mip,
                                     u32 Face,
                                     RenderGraphPassExecuteFunction Execute) {
        Graph.AddPass(
            std::move(Name),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(Target, Mip, Face, false);
                Builder.ReadTexture(Source, rhi::ResourceState::ShaderRead);
            },
            std::move(Execute)
        );
    };

    for (u32 Mip = 0; Mip < ProbeSourceMips; ++Mip) {
        const u32 MipDimension = std::max(1u, Probes.Resolution >> Mip);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddCubeFacePass(
                "ReflectionProbeSourcePass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                F.RenderGraphProbeSourceCube,
                F.RenderGraphProbeCaptureCube,
                Mip,
                Face,
                [this, Face, MipDimension](rhi::CommandList& PassCommand) {
                    PassCommand.SetViewportAndScissor(MipDimension, MipDimension, false);
                    PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                    ReflectionProbeCapturePushConstants Push{};
                    Push.Mode = 1u;
                    Push.FaceIndex = Face;
                    Push.SourceBindless = Probes.CaptureCubeBindless;
                    Push.TargetDimension = MipDimension;
                    PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                    PassCommand.Draw(3, 1, 0, 0);
                }
            );
        }
    }

    const u32 SourceBindless = Probes.SourceCubeBindless;
    const auto BakeExecute = [this, SourceBindless](u32 Mode, u32 Face, u32 Dimension, f32 Roughness) {
        return [this, SourceBindless, Mode, Face, Dimension, Roughness](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(Dimension, Dimension, false);
            PassCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            IblBakePushConstants Push{};
            Push.SunDirectionAndRoughness.w = Roughness;
            Push.Mode = Mode;
            Push.FaceIndex = Face;
            Push.SourceCubeBindless = SourceBindless;
            Push.SampleCount = ActiveScene.PostProcess.Advanced.SkyLightSampleCount;
            if (Ibl.BakedSkyTexture != rhi::Device::InvalidBindlessIndex) {
                Push.SampleCount *= 4u;
                Push.PanoramaCubeDimension = Probes.Resolution;
            }
            PassCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
        };
    };
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        AddCubeFacePass(
            "ReflectionProbeIrradiancePass_" + std::to_string(Face),
            F.RenderGraphProbeIrradiance,
            F.RenderGraphProbeSourceCube,
            0u,
            Face,
            BakeExecute(1u, Face, IrradianceCubeDimension, 0.0f)
        );
    }
    for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
        const u32 MipDimension = std::max(1u, (Probes.Resolution / 2u) >> Mip);
        const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddCubeFacePass(
                "ReflectionProbePrefilterPass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                F.RenderGraphProbePrefiltered,
                F.RenderGraphProbeSourceCube,
                Mip,
                Face,
                BakeExecute(2u, Face, MipDimension, Roughness)
            );
        }
    }

    Graph.AddPass(
        "ReflectionProbeFinishPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(F.RenderGraphProbeIrradiance, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphProbePrefiltered, rhi::ResourceState::ShaderRead);
            Builder.MarkSideEffect();
        },
        [](rhi::CommandList&) {}
    );
}

void Renderer::ImplState::StoreReflectionProbeStates(const FrameState& F) {
    const auto Store = [&](RenderGraphTextureHandle Handle, rhi::ResourceState& State) {
        if (Handle.IsValid()) {
            State = Graph.GetFinalTextureState(Handle);
        }
    };
    Store(F.RenderGraphProbeFaceColor, Probes.FaceColorState);
    Store(F.RenderGraphProbeFaceVelocity, Probes.FaceVelocityState);
    Store(F.RenderGraphProbeFaceDepth, Probes.FaceDepthState);
    Store(F.RenderGraphProbeCaptureCube, Probes.CaptureCubeState);
    Store(F.RenderGraphProbeSourceCube, Probes.SourceCubeState);
    if (Probes.Capture.Active) {
        ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];
        Store(F.RenderGraphProbeIrradiance, Slot.IrradianceState);
        Store(F.RenderGraphProbePrefiltered, Slot.PrefilteredState);
    }
}

}  // namespace plana::render
