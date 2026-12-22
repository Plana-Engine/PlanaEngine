#include "RendererState.h"

namespace plana::render {

bool Renderer::ImplState::EnsureLocalShadowAtlas(u32 Resolution) {
    if (Shadows.LocalShadowAtlas.IsValid() && Shadows.LocalShadowAtlasResolution == Resolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureLocalShadowAtlas");
    const bool Created = Shadows.LocalShadowAtlas.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .ArrayLayers = 1,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "LocalShadowAtlas",
        },
        ShadowCompareSampler
    );
    Shadows.LocalShadowAtlasResolution = Created ? Resolution : 0u;
    return Created;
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
    if (Shadows.ShadowArray.IsValid() && Shadows.ShadowMapResolution == ClampedResolution) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureShadowMapArray::Recreate");

    const bool Created = Shadows.ShadowArray.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = ClampedResolution,
            .Height = ClampedResolution,
            .MipLevels = 1,
            .ArrayLayers = MaxShadowCascades,
            .Dimension = rhi::TextureDimension::Texture2DArray,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "CsmShadowDepthArray",
        },
        ShadowCompareSampler
    );
    if (Created) {
        Shadows.ShadowMapResolution = ClampedResolution;
    }
    return Created;
}

bool Renderer::ImplState::EnsureCasterMap(CasterMap& Map, u32 Resolution) {
    if (Map.Resolution == Resolution) {
        return true;
    }
    Map.Texture.Destroy(RhiDevice);
    Map.Resolution = 0u;
    if (Resolution == 0u) {
        return true;
    }
    const bool Created = Map.Texture.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = Resolution,
            .Height = Resolution,
            .MipLevels = 1,
            .PixelFormat = CasterMapFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ShadowCasterMap",
        },
        LinearClampSampler
    );
    if (Created) {
        Map.Resolution = Resolution;
    }
    return Created;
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
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;

    const u32 ShadowResolution = Shadows.ShadowMapResolution;
    for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
        const core::Mat4 CascadeMatrix = CascadeMatrices[CascadeIndex];
        GraphTexture& CasterMapTarget = Shadows.CascadeCasterMaps[CascadeIndex].Texture;
        const rhi::GraphicsPipelineHandle Pipeline =
            CasterMapTarget.IsValid() ? Pipelines.CsmShadowWithCasterPipeline : Pipelines.CsmShadowPipeline;
        Graph.AddPass(
            "CsmShadowPass_" + std::to_string(CascadeIndex),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(Shadows.ShadowArray, 0, CascadeIndex, true, 1.0f);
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
        F.LocalShadowAtlas = &Shadows.LocalShadowAtlas;
        LastStats.LocalShadowTiles = static_cast<u32>(FrameLocalShadowViews.size());
        const rhi::GraphicsPipelineHandle Pipeline = Shadows.LocalCasterMap.Texture.IsValid()
            ? Pipelines.LocalShadowWithCasterPipeline
            : Pipelines.LocalShadowPipeline;
        Graph.AddPass(
            "LocalShadowAtlasPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(Shadows.LocalShadowAtlas, 0, 0, true, 1.0f);
                if (Shadows.LocalCasterMap.Texture.IsValid()) {
                    Builder.WriteColor(Shadows.LocalCasterMap.Texture, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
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
    Probes.FaceColor.Destroy(RhiDevice);
    Probes.FaceVelocity.Destroy(RhiDevice);
    Probes.FaceDepth.Destroy(RhiDevice);
    Probes.CaptureCube.Destroy(RhiDevice);
    Probes.SourceCube.Destroy(RhiDevice);
    for (ReflectionProbeSlot& Slot : Probes.Slots) {
        Slot.Irradiance.Destroy(RhiDevice);
        Slot.Prefiltered.Destroy(RhiDevice);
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
    const auto Create =
        [&](GraphTexture& Target, rhi::Format Format, rhi::TextureUsage Usage, bool Cube, u32 Mips, const char* Name) {
            return Target.Create(
                RhiDevice,
                rhi::TextureDescription{
                    .Width = Probes.Resolution,
                    .Height = Probes.Resolution,
                    .MipLevels = Mips,
                    .ArrayLayers = Cube ? 6u : 1u,
                    .Dimension = Cube ? rhi::TextureDimension::TextureCube : rhi::TextureDimension::Texture2D,
                    .PixelFormat = Format,
                    .Usage = Usage,
                    .DebugName = Name,
                },
                LinearClampSampler
            );
        };
    constexpr rhi::Format Hdr = rhi::Format::RGBA16Float;
    constexpr rhi::TextureUsage Color = rhi::TextureUsage::ColorAttachment;
    constexpr rhi::TextureUsage ColorSampled = Color | rhi::TextureUsage::Sampled;
    constexpr rhi::TextureUsage Depth = rhi::TextureUsage::DepthStencilAttachment;
    if (!Create(Probes.FaceColor, Hdr, ColorSampled, false, 1u, "ReflectionProbeFaceColor") ||
        !Create(Probes.FaceVelocity, rhi::Format::RG16Float, Color, false, 1u, "ReflectionProbeFaceVelocity") ||
        !Create(Probes.FaceDepth, rhi::Format::D32Float, Depth, false, 1u, "ReflectionProbeFaceDepth") ||
        !Create(Probes.CaptureCube, Hdr, ColorSampled, true, 1u, "ReflectionProbeCaptureCube") ||
        !Create(Probes.SourceCube, Hdr, ColorSampled, true, ProbeSourceMips, "ReflectionProbeSourceCube")) {
        PLANA_LOG_ERROR("Failed to create the reflection probe capture targets");
        DestroyReflectionProbeTextures();
        return false;
    }
    return true;
}

bool Renderer::ImplState::EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot) {
    if (Slot.Irradiance.IsValid() && Slot.Prefiltered.IsValid()) {
        return true;
    }
    const auto CreateCube = [&](GraphTexture& Target, u32 Dimension, u32 Mips, const char* Name) {
        return Target.Create(
            RhiDevice,
            rhi::TextureDescription{
                .Width = Dimension,
                .Height = Dimension,
                .MipLevels = Mips,
                .ArrayLayers = 6,
                .Dimension = rhi::TextureDimension::TextureCube,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = Name,
            },
            LinearClampSampler
        );
    };
    if (!CreateCube(Slot.Irradiance, IrradianceCubeDimension, 1u, "ReflectionProbeIrradianceCube") ||
        !CreateCube(Slot.Prefiltered, Probes.Resolution / 2u, PrefilterCubeMips, "ReflectionProbePrefilteredCube")) {
        PLANA_LOG_ERROR("Failed to create reflection probe cubemaps");
        return false;
    }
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
                .PrefilteredCubeBindless = Slot.Prefiltered.GetIndexForGpuTable(),
                .IrradianceCubeBindless = Slot.Irradiance.GetIndexForGpuTable(),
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

    const u32 RingSlot = F.RingSlot;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        const u32 FaceGlobalsBindless = Probes.FaceGlobals[Face].Bindless[RingSlot];
        Graph.AddPass(
            "ReflectionProbeFacePass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(Probes.FaceColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
                Builder.WriteColor(Probes.FaceVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteDepth(Probes.FaceDepth, true, 1.0f);
                Builder.ReadTexture(Shadows.ShadowArray);
                if (F.LocalShadowAtlas != nullptr) {
                    Builder.ReadTexture(*F.LocalShadowAtlas);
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

        Graph.AddPass(
            "ReflectionProbeCopyPass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(Probes.CaptureCube, 0u, Face, false);
                ReflectionProbeCapturePushConstants Push{};
                Push.FaceViewProj = Probes.Capture.FaceRotationViewProj[Face];
                Push.Mode = 0u;
                Push.FaceIndex = Face;
                Push.SourceBindless = Builder.ReadTexture(Probes.FaceColor);
                Push.TargetDimension = Probes.Resolution;
                return Push;
            },
            [this](rhi::CommandList& PassCommand, const ReflectionProbeCapturePushConstants& Push) {
                PassCommand.SetViewportAndScissor(Probes.Resolution, Probes.Resolution, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
            }
        );
    }
    AddReflectionProbeFilterPasses();
}

void Renderer::ImplState::AddReflectionProbeFilterPasses() {
    ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];

    for (u32 Mip = 0; Mip < ProbeSourceMips; ++Mip) {
        const u32 MipDimension = std::max(1u, Probes.Resolution >> Mip);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            Graph.AddPass(
                "ReflectionProbeSourcePass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteColorSubresource(Probes.SourceCube, Mip, Face, false);
                    ReflectionProbeCapturePushConstants Push{};
                    Push.Mode = 1u;
                    Push.FaceIndex = Face;
                    Push.SourceBindless = Builder.ReadTexture(Probes.CaptureCube);
                    Push.TargetDimension = MipDimension;
                    return Push;
                },
                [this, MipDimension](rhi::CommandList& PassCommand, const ReflectionProbeCapturePushConstants& Push) {
                    PassCommand.SetViewportAndScissor(MipDimension, MipDimension, false);
                    PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                    PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                    PassCommand.Draw(3, 1, 0, 0);
                }
            );
        }
    }

    const auto AddBakePass = [&](std::string Name,
                                 GraphTexture& Target,
                                 u32 Mip,
                                 u32 Face,
                                 u32 Dimension,
                                 const IblBakePushConstants& Bake) {
        Graph.AddPass(
            std::move(Name),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(Target, Mip, Face, false);
                IblBakePushConstants Push = Bake;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = Builder.ReadTexture(Probes.SourceCube);
                Push.SampleCount = ActiveScene.PostProcess.Advanced.SkyLightSampleCount;
                if (Ibl.BakedSkyTexture != rhi::Device::InvalidBindlessIndex) {
                    Push.SampleCount *= 4u;
                    Push.PanoramaCubeDimension = Probes.Resolution;
                }
                return Push;
            },
            [this, Dimension](rhi::CommandList& PassCommand, const IblBakePushConstants& Push) {
                PassCommand.SetViewportAndScissor(Dimension, Dimension, false);
                PassCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
                PassCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
            }
        );
    };
    IblBakePushConstants IrradianceBake{};
    IrradianceBake.Mode = 1u;
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        AddBakePass(
            "ReflectionProbeIrradiancePass_" + std::to_string(Face),
            Slot.Irradiance,
            0u,
            Face,
            IrradianceCubeDimension,
            IrradianceBake
        );
    }
    for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
        IblBakePushConstants PrefilterBake{};
        PrefilterBake.Mode = 2u;
        PrefilterBake.SunDirectionAndRoughness.w = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddBakePass(
                "ReflectionProbePrefilterPass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                Slot.Prefiltered,
                Mip,
                Face,
                std::max(1u, (Probes.Resolution / 2u) >> Mip),
                PrefilterBake
            );
        }
    }

    Graph.AddPass(
        "ReflectionProbeFinishPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(Slot.Irradiance);
            Builder.ReadTexture(Slot.Prefiltered);
            Builder.MarkSideEffect();
        },
        [](rhi::CommandList&) {}
    );
}

}  // namespace plana::render
