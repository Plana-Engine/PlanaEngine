#include <ranges>

#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] std::vector<rhi::VertexAttribute> CustomSurfaceVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
        {.Location = 2, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 24},
        {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
}

}  // namespace

const RendererPipelines& Renderer::ImplState::SelectSurfacePipelines() {
    if (ActiveScene.PostProcess.VisualizationMode == interop::VisualizationModeLit) {
        return Pipelines;
    }
    if (!DebugViewPipelinesReady) {
        PLANA_PROFILE_SCOPE("Renderer::CreateDebugViewPipelines");
        const core::Result<void> Created =
            PipelineRecipes.CreateDebugViewPipelines(RhiDevice, Shaders, DebugViewPipelines);
        if (!Created) {
            PLANA_LOG_ERROR("Debug views show the lit picture: {}", Created.error().Message);
        }
        DebugViewPipelinesReady = Created.has_value();
    }
    return *DebugViewPipelinesReady ? DebugViewPipelines : Pipelines;
}

const CustomSurfacePipelineSet* Renderer::ImplState::ResolveCustomSurfacePipelines(std::string_view CustomShaderPath) {
    if (CustomShaderPath.empty()) {
        return nullptr;
    }
    const bool ShowsDebugView = ActiveScene.PostProcess.VisualizationMode != interop::VisualizationModeLit;
    auto& Variants = CustomSurfacePipelines[ShowsDebugView ? 1u : 0u];
    const std::vector<u32> FragmentConstants = PbrFragmentConstants(ShowsDebugView);
    if (const auto Found = Variants.find(CustomShaderPath); Found != Variants.end()) {
        return Found->second.Failed ? nullptr : &Found->second;
    }

    CustomSurfacePipelineSet Set{};
    std::string OpaqueDiagnostics;
    const std::vector<u32> OpaqueSpirv =
        ShaderFiles.LoadCustomSurface(CustomShaderPath, "FragmentMain", OpaqueDiagnostics);
    std::string TransparentDiagnostics;
    const std::vector<u32> TransparentSpirv =
        ShaderFiles.LoadCustomSurface(CustomShaderPath, "FragmentMainTransparent", TransparentDiagnostics);

    std::string NormalRoughnessDiagnostics;
    const std::vector<u32> NormalRoughnessSpirv =
        ShaderFiles.LoadCustomSurface(CustomShaderPath, "FragmentMainNormalRoughness", NormalRoughnessDiagnostics);
    std::string GlassNormalRoughnessDiagnostics;
    const std::vector<u32> GlassNormalRoughnessSpirv = ShaderFiles.LoadCustomSurface(
        CustomShaderPath,
        "FragmentMainGlassNormalRoughness",
        GlassNormalRoughnessDiagnostics
    );

    if (OpaqueSpirv.empty() || TransparentSpirv.empty() || NormalRoughnessSpirv.empty() ||
        GlassNormalRoughnessSpirv.empty()) {
        PLANA_LOG_ERROR(
            "Custom surface shader '{}' failed to load (opaque: {}, transparent: {}, normal and roughness: {}, glass: "
            "{})",
            CustomShaderPath,
            OpaqueDiagnostics,
            TransparentDiagnostics,
            NormalRoughnessDiagnostics,
            GlassNormalRoughnessDiagnostics
        );
        Set.Failed = true;
        Variants.emplace(std::string(CustomShaderPath), Set);
        return nullptr;
    }

    const std::string OpaqueDebugName = std::format("CustomSurfaceFS({})", CustomShaderPath);
    const std::string TransparentDebugName = std::format("CustomSurfaceTransparentFS({})", CustomShaderPath);
    Set.OpaqueFs = RhiDevice.CreateShader(OpaqueSpirv, rhi::ShaderStage::Fragment, "FragmentMain", OpaqueDebugName);
    Set.TransparentFs = RhiDevice.CreateShader(
        TransparentSpirv,
        rhi::ShaderStage::Fragment,
        "FragmentMainTransparent",
        TransparentDebugName
    );

    Set.NormalRoughnessFs = RhiDevice.CreateShader(
        NormalRoughnessSpirv,
        rhi::ShaderStage::Fragment,
        "FragmentMainNormalRoughness",
        std::format("CustomSurfaceNormalRoughnessFS({})", CustomShaderPath)
    );
    Set.GlassNormalRoughnessFs = RhiDevice.CreateShader(
        GlassNormalRoughnessSpirv,
        rhi::ShaderStage::Fragment,
        "FragmentMainGlassNormalRoughness",
        std::format("CustomSurfaceGlassNormalRoughnessFS({})", CustomShaderPath)
    );

    const std::vector<rhi::VertexAttribute> Attributes = CustomSurfaceVertexAttributes();
    const auto MakeOpaque = [&](rhi::CullMode Cull, std::string_view Suffix) {
        return RhiDevice.CreateGraphicsPipeline(
            rhi::GraphicsPipelineDescription{
                .VertexShader = Shaders.PbrVs,
                .FragmentShader = Set.OpaqueFs,
                .FragmentConstants = FragmentConstants,
                .VertexAttributes = Attributes,
                .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
                .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
                .DepthAttachmentFormat = rhi::Format::D32Float,
                .DepthTestEnable = true,
                .DepthWriteEnable = true,
                .DepthCompare = rhi::CompareOp::LessOrEqual,
                .Cull = Cull,
                .PushConstantBytes = sizeof(PbrPushConstants),
                .DebugName = std::format("CustomOpaque_{}({})", Suffix, CustomShaderPath),
            }
        );
    };
    const auto MakeTransparent = [&](rhi::CullMode Cull, std::string_view Suffix) {
        return RhiDevice.CreateGraphicsPipeline(
            rhi::GraphicsPipelineDescription{
                .VertexShader = Shaders.PbrVs,
                .FragmentShader = Set.TransparentFs,
                .FragmentConstants = FragmentConstants,
                .VertexAttributes = Attributes,
                .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
                .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
                .DepthAttachmentFormat = rhi::Format::D32Float,
                .DepthTestEnable = true,
                .DepthWriteEnable = false,
                .DepthCompare = rhi::CompareOp::LessOrEqual,
                .Cull = Cull,
                .AlphaBlendEnable = true,
                .PushConstantBytes = sizeof(PbrPushConstants),
                .DebugName = std::format("CustomTransparent_{}({})", Suffix, CustomShaderPath),
            }
        );
    };

    const auto MakeNormalRoughness = [&](rhi::CullMode Cull, bool Glass, std::string_view Suffix) {
        return RhiDevice.CreateGraphicsPipeline(
            rhi::GraphicsPipelineDescription{
                .VertexShader = Shaders.PbrVs,
                .FragmentShader = Glass ? Set.GlassNormalRoughnessFs : Set.NormalRoughnessFs,
                .VertexAttributes = Attributes,
                .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
                .ColorAttachmentFormats = {PrepassNormalRoughnessFormat},
                .DepthAttachmentFormat = Glass ? rhi::Format::D32Float : rhi::Format::D32FloatS8Uint,
                .DepthTestEnable = true,
                .DepthWriteEnable = true,
                .DepthCompare = rhi::CompareOp::LessOrEqual,
                .Cull = Cull,
                .PushConstantBytes = sizeof(PbrPushConstants),
                .DebugName = std::format("CustomNormalRoughness_{}({})", Suffix, CustomShaderPath),
            }
        );
    };

    Set.NormalRoughnessSingleSided = MakeNormalRoughness(rhi::CullMode::Back, false, "Single");
    Set.NormalRoughnessDoubleSided = MakeNormalRoughness(rhi::CullMode::None, false, "Double");
    Set.GlassNormalRoughnessSingleSided = MakeNormalRoughness(rhi::CullMode::Back, true, "GlassSingle");
    Set.GlassNormalRoughnessDoubleSided = MakeNormalRoughness(rhi::CullMode::None, true, "GlassDouble");
    Set.OpaqueSingleSided = MakeOpaque(rhi::CullMode::Back, "Single");
    Set.OpaqueDoubleSided = MakeOpaque(rhi::CullMode::None, "Double");
    Set.TransparentSingleSided = MakeTransparent(rhi::CullMode::Back, "Single");
    Set.TransparentDoubleSided = MakeTransparent(rhi::CullMode::None, "Double");
    if (!Set.OpaqueSingleSided.IsValid() || !Set.OpaqueDoubleSided.IsValid() || !Set.TransparentSingleSided.IsValid() ||
        !Set.TransparentDoubleSided.IsValid() || !Set.NormalRoughnessSingleSided.IsValid() ||
        !Set.NormalRoughnessDoubleSided.IsValid() || !Set.GlassNormalRoughnessSingleSided.IsValid() ||
        !Set.GlassNormalRoughnessDoubleSided.IsValid()) {
        PLANA_LOG_ERROR("Custom surface shader '{}' failed to create graphics pipelines", CustomShaderPath);
        Set.Failed = true;
    }

    const CustomSurfacePipelineSet& Added = Variants.emplace(std::string(CustomShaderPath), Set).first->second;
    return Added.Failed ? nullptr : &Added;
}

void Renderer::ImplState::DestroySurfaceVariants() {
    PipelineRecipes.DestroyPipelines(RhiDevice, DebugViewPipelines);
    DebugViewPipelinesReady.reset();
    for (auto& Variants : CustomSurfacePipelines) {
        for (CustomSurfacePipelineSet& Set : std::views::values(Variants)) {
            for (const rhi::GraphicsPipelineHandle Pipeline :
                 {Set.OpaqueSingleSided,
                  Set.OpaqueDoubleSided,
                  Set.TransparentSingleSided,
                  Set.TransparentDoubleSided,
                  Set.NormalRoughnessSingleSided,
                  Set.NormalRoughnessDoubleSided,
                  Set.GlassNormalRoughnessSingleSided,
                  Set.GlassNormalRoughnessDoubleSided}) {
                if (Pipeline.IsValid()) {
                    RhiDevice.DestroyGraphicsPipeline(Pipeline);
                }
            }
            for (const rhi::ShaderHandle Shader :
                 {Set.OpaqueFs, Set.TransparentFs, Set.NormalRoughnessFs, Set.GlassNormalRoughnessFs}) {
                if (Shader.IsValid()) {
                    RhiDevice.DestroyShader(Shader);
                }
            }
        }
        Variants.clear();
    }
}

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    const std::array<bool, interop::MainViewCount> MainViewHasInstances = F.MainViewHasInstances;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    const bool DrawWireframe = ActiveScene.PostProcess.VisualizationMode == interop::VisualizationModeWireframe &&
        F.SurfacePipelines->PbrWireframePipeline.IsValid();
    const std::vector<CustomOpaqueDrawItem> CustomOpaqueDraws = F.CustomOpaqueDraws;

    Graph.AddPass(
        "HdrPbrAndSkyboxPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedColor(Targets.HdrSceneColor, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
            Builder.WriteClearedColor(Targets.Velocity, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteClearedDepth(*F.ViewportDepth);
            if (F.PrepassDepth != nullptr) {
                Builder.ReadTexture(*F.PrepassDepth);
            }
            if (F.RunHairDepth) {
                Builder.ReadTexture(Targets.ToonHairDepth);
            }
            if (F.RunScreenOcclusion) {
                Builder.ReadTexture(Targets.ScreenOcclusion[1]);
            }
            if (F.RunGiLookup) {
                Builder.ReadTexture(Targets.GiLookup);
            }
            if (F.RunScreenReflections) {
                Builder.ReadTexture(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)]);
            }
            if (F.ReflectionDepth != nullptr) {
                Builder.ReadTexture(*F.ReflectionDepth);
            }
            if (F.RunSunVisibility) {
                Builder.ReadTexture(Targets.SunVisibility);
            }
            if (F.RunPanelVisibility) {
                Builder.ReadTexture(Targets.PanelVisibility[0]);
                Builder.ReadTexture(Targets.PanelVisibility[1]);
            }
            Builder.ReadTexture(Shadows.ShadowArray);
            if (F.LocalShadowAtlas != nullptr) {
                Builder.ReadTexture(*F.LocalShadowAtlas);
            }
            if (Probes.Capture.Active) {
                ReflectionProbeSlot& Captured = Probes.Slots[Probes.Capture.SlotIndex];
                Builder.ReadTexture(Captured.Irradiance);
                Builder.ReadTexture(Captured.Prefiltered);
            }
            ReadIndirectDraws(F, Builder);
            return ReadPbrGeometry(F, Builder);
        },
        [this,
         &F,
         RingSlot,
         ViewW,
         ViewH,
         PbrInstanceCount,
         IndirectSliceCapacity,
         MainViewHasInstances,
         RunOcclusionCulling,
         DrawWireframe,
         CustomOpaqueDraws](rhi::CommandList& PassCommand, const PbrPushConstants& PbrPush) {
            PassCommand.SetSceneViewport(ViewW, ViewH);

            if (PbrInstanceCount > 0u) {
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

                const IndirectViewDraws Draws{
                    .RingSlot = RingSlot,
                    .InstanceCount = PbrInstanceCount,
                    .SliceCapacity = IndirectSliceCapacity,
                };
                const std::array<rhi::GraphicsPipelineHandle, interop::MainViewCount> MainViewPipelines{
                    F.SurfacePipelines->PbrWithoutToonSingleSidedPipeline,
                    F.SurfacePipelines->PbrWithoutToonDoubleSidedPipeline,
                    F.SurfacePipelines->PbrSingleSidedPipeline,
                    F.SurfacePipelines->PbrDoubleSidedPipeline,
                };
                std::vector<u32> FirstViews{interop::IndirectViewMain0};
                if (RunOcclusionCulling) {
                    FirstViews.push_back(interop::IndirectViewMainLate0);
                }
                for (const u32 FirstView : FirstViews) {
                    for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
                        if (MainViewHasInstances[MainView]) {
                            DrawIndirectView(
                                PassCommand,
                                Draws,
                                MainViewPipelines[MainView],
                                PbrPush,
                                FirstView + MainView
                            );
                        }
                    }
                }
                if (DrawWireframe) {
                    PbrPushConstants WireframePush = PbrPush;
                    WireframePush.PassFlags = interop::PassFlagWireframe;
                    for (const u32 FirstView : FirstViews) {
                        for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
                            if (MainViewHasInstances[MainView]) {
                                DrawIndirectView(
                                    PassCommand,
                                    Draws,
                                    F.SurfacePipelines->PbrWireframePipeline,
                                    WireframePush,
                                    FirstView + MainView
                                );
                            }
                        }
                    }
                }
                if (!CustomOpaqueDraws.empty()) {
                    PbrPushConstants CustomPush = PbrPush;
                    CustomPush.UseExplicitInstance = 1u;
                    rhi::GraphicsPipelineHandle BoundPipe{};
                    for (const CustomOpaqueDrawItem& Item : CustomOpaqueDraws) {
                        const CustomSurfacePipelineSet* CustomSet =
                            ResolveCustomSurfacePipelines(Item.CustomShaderPath);
                        const rhi::GraphicsPipelineHandle DesiredPipe = (CustomSet != nullptr)
                            ? (Item.DoubleSided ? CustomSet->OpaqueDoubleSided : CustomSet->OpaqueSingleSided)
                            : (Item.DoubleSided ? F.SurfacePipelines->PbrDoubleSidedPipeline
                                                : F.SurfacePipelines->PbrSingleSidedPipeline);
                        if (BoundPipe.Index != DesiredPipe.Index || BoundPipe.Generation != DesiredPipe.Generation) {
                            PassCommand.BindGraphicsPipeline(DesiredPipe);
                            BoundPipe = DesiredPipe;
                        }
                        CustomPush.ExplicitInstanceIndex = Item.InstanceIndex;
                        PassCommand.PushConstants(DesiredPipe, &CustomPush, sizeof(CustomPush), 0);
                        DrawInstance(PassCommand, F.CpuInstances[Item.InstanceIndex]);
                        ++LastStats.DrawCalls;
                    }
                }
            }

            PassCommand.SetFullscreenViewport(ViewW, ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
            SkyboxPushConstants SkyPush{};
            SkyPush.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            PassCommand.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddOutlineAndSeeThroughPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    if (OutlineInstanceCount > 0u) {
        LastStats.OutlineInstances = OutlineInstanceCount;
        Graph.AddPass(
            "CharacterOutlinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverColor(Targets.HdrSceneColor);
                Builder.WriteOverColor(Targets.Velocity);
                Builder.WriteOverDepth(*F.ViewportDepth);
                ReadIndirectDraws(F, Builder);
                PbrPushConstants Push = ReadPbrGeometry(F, Builder);
                Push.PassFlags = interop::PassFlagNoSceneDepth;
                return Push;
            },
            [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity](
                rhi::CommandList& PassCommand,
                const PbrPushConstants& Push
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetSceneViewport(ViewW, ViewH);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

                PassCommand.BindGraphicsPipeline(Pipelines.CharacterOutlinePipeline);
                PassCommand.PushConstants(Pipelines.CharacterOutlinePipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexedIndirectCount(
                    FrameBuffers.IndirectBuffers[RingSlot].GetHandle(),
                    static_cast<u64>(interop::IndirectViewOutline) * IndirectSliceCapacity *
                        sizeof(rhi::DrawIndexedIndirectCommand),
                    FrameBuffers.DrawCountBuffers[RingSlot].GetHandle(),
                    interop::IndirectViewOutline * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    if (RunSeeThrough) {
        LastStats.SeeThroughDraws = static_cast<u32>(SeeThroughDraws.size());
        const f32 SeeThroughOpacity = std::clamp(ToonConfig.Shading.SeeThroughOpacity, 0.0f, 1.0f);
        Graph.AddPass(
            "ToonSeeThroughPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverColor(Targets.HdrSceneColor);
                Builder.WriteOverDepth(*F.PrepassDepth);
                if (F.RunHairDepth) {
                    Builder.ReadTexture(Targets.ToonHairDepth);
                }
                Builder.ReadTexture(Shadows.ShadowArray);
                if (F.LocalShadowAtlas != nullptr) {
                    Builder.ReadTexture(*F.LocalShadowAtlas);
                }
                PbrPushConstants Push = ReadPbrGeometry(F, Builder);
                Push.UseExplicitInstance = 1u;
                Push.PassFlags = interop::PassFlagSeeThrough | interop::PassFlagNoSceneDepth |
                    interop::PassFlagNoScreenSpaceTextures;
                Push.PassAlphaScale = SeeThroughOpacity;
                return Push;
            },
            [this, &F, ViewW, ViewH, SeeThroughDraws](rhi::CommandList& PassCommand, PbrPushConstants Push) {
                PassCommand.SetSceneViewport(ViewW, ViewH);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

                bool BoundDoubleSided = false;
                bool HasBoundPipeline = false;
                for (const TransparentDrawItem& Item : SeeThroughDraws) {
                    const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                        ? F.SurfacePipelines->SeeThroughDoubleSidedPipeline
                        : F.SurfacePipelines->SeeThroughSingleSidedPipeline;
                    if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                        PassCommand.BindGraphicsPipeline(DesiredPipe);
                        HasBoundPipeline = true;
                        BoundDoubleSided = Item.DoubleSided;
                    }
                    Push.ExplicitInstanceIndex = Item.InstanceIndex;
                    PassCommand.PushConstants(DesiredPipe, &Push, sizeof(Push), 0);
                    DrawInstance(PassCommand, F.CpuInstances[Item.InstanceIndex]);
                    ++LastStats.DrawCalls;
                }
            }
        );
    }
}

void Renderer::ImplState::OrderTransparentRuns(FrameState& F) {
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    std::vector<TransparentOrderItem> Items;
    Items.reserve(F.TransparentDraws.size() + Emitters.size());
    for (usize Index = 0; Index < F.TransparentDraws.size(); ++Index) {
        const TransparentDrawItem& Draw = F.TransparentDraws[Index];
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = 0,
                .CameraDistanceSquared = Draw.CameraDepthSquared,
                .TieKey = Draw.TieKey,
                .ParticleEmitter = false,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    for (usize Index = 0; Index < Emitters.size(); ++Index) {
        const core::Vec3 Offset = Emitters[Index].Origin.ToCameraRelative(F.Camera.WorldOrigin);
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = Emitters[Index].SortPriority,
                .CameraDistanceSquared = glm::dot(Offset, Offset),
                .TieKey = Emitters[Index].Key,
                .ParticleEmitter = true,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    F.TransparentRuns = render::OrderTransparentRuns(Items);
    ParticleGpuState& State = Particles;
    State.EmitterRuns.assign(Emitters.size(), 0u);
    u32 Run = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (!Step.ParticleEmitters) {
            continue;
        }
        for (const u32 Emitter : Step.Indices) {
            State.EmitterRuns[Emitter] = Run;
        }
        ++Run;
    }
    State.RunSlotCounts.assign(Run, 0u);
}

void Renderer::ImplState::AddTransparentAndParticlePasses(FrameState& F) {
    LastStats.Particles = 0;
    LastStats.ParticleEmitters = 0;
    ParticleGpuState& State = Particles;
    const bool DrawParticles = State.FrameEmitterCount > 0u;
    if (State.FrameEmitterCount > 0u) {
        AddParticleSimulatePass(F);
        LastStats.Particles = State.FrameSlotCount;
        LastStats.ParticleEmitters = State.FrameEmitterCount;
    }

    u32 ParticleRun = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (Step.ParticleEmitters) {
            if (DrawParticles) {
                AddParticleDrawPass(F, ParticleRun, ParticleRun == 0u);
            }
            ++ParticleRun;
            continue;
        }
        std::vector<TransparentDrawItem> Draws;
        Draws.reserve(Step.Indices.size());
        for (const u32 Index : Step.Indices) {
            Draws.push_back(F.TransparentDraws[Index]);
        }
        AddTransparentSurfacePass(F, Draws);
    }
    if (DrawParticles && State.FrameHasRefraction) {
        AddParticleRefractionPass(F);
    }
}

void Renderer::ImplState::AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws) {
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    Graph.AddPass(
        "HdrTransparentPbrPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverColor(Targets.HdrSceneColor);
            Builder.WriteOverDepth(*F.ViewportDepth);
            if (F.ReflectionDepth != nullptr) {
                Builder.ReadTexture(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)]);
                Builder.ReadTexture(*F.ReflectionDepth);
            }
            if (F.PrepassDepth != nullptr) {
                Builder.ReadTexture(*F.PrepassDepth);
            }
            if (F.RunHairDepth) {
                Builder.ReadTexture(Targets.ToonHairDepth);
            }
            Builder.ReadTexture(Shadows.ShadowArray);
            if (F.LocalShadowAtlas != nullptr) {
                Builder.ReadTexture(*F.LocalShadowAtlas);
            }
            if (VolumetricFog.FogActive) {
                Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            PbrPushConstants PbrPush = ReadPbrGeometry(F, Builder);
            PbrPush.UseExplicitInstance = 1u;
            PbrPush.PassFlags = interop::PassFlagNoScreenSpaceTextures | interop::PassFlagApplyFog;
            return PbrPush;
        },
        [this, &F, ViewW, ViewH, Draws](rhi::CommandList& PassCommand, PbrPushConstants PbrPush) {
            PassCommand.SetSceneViewport(ViewW, ViewH);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

            rhi::GraphicsPipelineHandle BoundPipe{};

            for (const TransparentDrawItem& Item : Draws) {
                const CustomSurfacePipelineSet* CustomSet = ResolveCustomSurfacePipelines(Item.CustomShaderPath);
                const rhi::GraphicsPipelineHandle DesiredPipe = (CustomSet != nullptr)
                    ? (Item.DoubleSided ? CustomSet->TransparentDoubleSided : CustomSet->TransparentSingleSided)
                    : (Item.DoubleSided ? F.SurfacePipelines->PbrTransparentDoubleSidedPipeline
                                        : F.SurfacePipelines->PbrTransparentSingleSidedPipeline);
                if (BoundPipe.Index != DesiredPipe.Index || BoundPipe.Generation != DesiredPipe.Generation) {
                    PassCommand.BindGraphicsPipeline(DesiredPipe);
                    BoundPipe = DesiredPipe;
                }
                PbrPush.ExplicitInstanceIndex = Item.InstanceIndex;
                PassCommand.PushConstants(DesiredPipe, &PbrPush, sizeof(PbrPush), 0);
                DrawInstance(PassCommand, F.CpuInstances[Item.InstanceIndex]);
                ++LastStats.DrawCalls;
            }
        }
    );
}

}  // namespace plana::render
