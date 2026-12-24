#include <ranges>

#include "RendererState.h"

namespace plana::render {

namespace {

std::vector<rhi::VertexAttribute> CustomSurfaceVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
        {.Location = 2, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 24},
        {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
}

rhi::GraphicsPipelineDescription CustomSurfaceDescription(
    rhi::ShaderHandle VertexShader,
    rhi::ShaderHandle FragmentShader,
    bool Transparent,
    bool DoubleSided,
    bool HasDebugViews,
    std::string_view ShaderPath
) {
    rhi::GraphicsPipelineDescription Description{
        .VertexShader = VertexShader,
        .FragmentShader = FragmentShader,
        .FragmentConstants = PbrFragmentConstants(HasDebugViews),
        .VertexAttributes = CustomSurfaceVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = !Transparent,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = DoubleSided ? rhi::CullMode::None : rhi::CullMode::Back,
        .AlphaBlendEnable = Transparent,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::format(
            "Custom{}_{}({})",
            Transparent ? "Transparent" : "Opaque",
            DoubleSided ? "Double" : "Single",
            ShaderPath
        ),
    };
    Description.ColorAttachmentFormats.push_back(Transparent ? rhi::Format::R8Unorm : rhi::Format::RG16Float);
    return Description;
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

const CustomSurfacePipelineSet* Renderer::ImplState::ResolveCustomSurfacePipelines(std::string_view ShaderPath) {
    if (ShaderPath.empty()) {
        return nullptr;
    }
    const bool HasDebugViews = ActiveScene.PostProcess.VisualizationMode != interop::VisualizationModeLit;
    auto& Variants = CustomSurfacePipelines[HasDebugViews ? 1u : 0u];
    auto Found = Variants.find(ShaderPath);
    if (Found == Variants.end()) {
        Found =
            Variants.emplace(std::string(ShaderPath), CreateCustomSurfacePipelines(ShaderPath, HasDebugViews)).first;
    }
    return Found->second.Failed ? nullptr : &Found->second;
}

CustomSurfacePipelineSet Renderer::ImplState::CreateCustomSurfacePipelines(
    std::string_view ShaderPath,
    bool HasDebugViews
) {
    CustomSurfacePipelineSet Set{.Failed = true};
    const auto LoadFragmentShader = [&](const char* EntryPoint) {
        std::string Diagnostics;
        const std::vector<u32> Spirv = ShaderFiles.LoadCustomSurface(ShaderPath, EntryPoint, Diagnostics);
        if (Spirv.empty()) {
            PLANA_LOG_ERROR("Custom surface shader '{}' has no usable {}: {}", ShaderPath, EntryPoint, Diagnostics);
            return rhi::ShaderHandle{};
        }
        return RhiDevice.CreateShader(
            Spirv,
            rhi::ShaderStage::Fragment,
            EntryPoint,
            std::format("CustomSurface{}({})", EntryPoint, ShaderPath)
        );
    };
    Set.OpaqueFs = LoadFragmentShader("FragmentMain");
    Set.TransparentFs = LoadFragmentShader("FragmentMainTransparent");
    if (!Set.OpaqueFs.IsValid() || !Set.TransparentFs.IsValid()) {
        return Set;
    }
    const auto CreatePipeline = [&](rhi::ShaderHandle FragmentShader, bool Transparent, bool DoubleSided) {
        return RhiDevice.CreateGraphicsPipeline(
            CustomSurfaceDescription(Shaders.PbrVs, FragmentShader, Transparent, DoubleSided, HasDebugViews, ShaderPath)
        );
    };
    Set.OpaqueSingleSided = CreatePipeline(Set.OpaqueFs, false, false);
    Set.OpaqueDoubleSided = CreatePipeline(Set.OpaqueFs, false, true);
    Set.TransparentSingleSided = CreatePipeline(Set.TransparentFs, true, false);
    Set.TransparentDoubleSided = CreatePipeline(Set.TransparentFs, true, true);
    Set.Failed = !Set.OpaqueSingleSided.IsValid() || !Set.OpaqueDoubleSided.IsValid() ||
        !Set.TransparentSingleSided.IsValid() || !Set.TransparentDoubleSided.IsValid();
    if (Set.Failed) {
        PLANA_LOG_ERROR("Custom surface shader '{}' failed to create graphics pipelines", ShaderPath);
    }
    return Set;
}

void Renderer::ImplState::DestroySurfaceVariants() {
    PipelineRecipes.DestroyPipelines(RhiDevice, DebugViewPipelines);
    DebugViewPipelinesReady.reset();
    for (const CustomSurfacePipelineSet& Set : CustomSurfacePipelines | std::views::join | std::views::values) {
        for (const rhi::GraphicsPipelineHandle Pipeline :
             {Set.OpaqueSingleSided, Set.OpaqueDoubleSided, Set.TransparentSingleSided, Set.TransparentDoubleSided}) {
            RhiDevice.DestroyGraphicsPipeline(Pipeline);
        }
        RhiDevice.DestroyShader(Set.OpaqueFs);
        RhiDevice.DestroyShader(Set.TransparentFs);
    }
    CustomSurfacePipelines = {};
}

rhi::GraphicsPipelineHandle Renderer::ImplState::OpaquePipelineOf(const FrameState& F, const ExplicitDraw& Draw) {
    const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
    if (Custom != nullptr) {
        return Draw.DoubleSided ? Custom->OpaqueDoubleSided : Custom->OpaqueSingleSided;
    }
    return Draw.DoubleSided ? F.SurfacePipelines->PbrDoubleSidedPipeline : F.SurfacePipelines->PbrSingleSidedPipeline;
}

rhi::GraphicsPipelineHandle Renderer::ImplState::TransparentPipelineOf(const FrameState& F, const ExplicitDraw& Draw) {
    const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
    if (Custom != nullptr) {
        return Draw.DoubleSided ? Custom->TransparentDoubleSided : Custom->TransparentSingleSided;
    }
    return Draw.DoubleSided ? F.SurfacePipelines->PbrTransparentDoubleSidedPipeline
                            : F.SurfacePipelines->PbrTransparentSingleSidedPipeline;
}

void Renderer::ImplState::DrawExplicitInstance(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    rhi::GraphicsPipelineHandle Pipeline,
    PbrPushConstants Push,
    u32 InstanceIndex
) {
    Push.UseExplicitInstance = 1u;
    Push.ExplicitInstanceIndex = InstanceIndex;
    PassCommand.BindGraphicsPipeline(Pipeline);
    PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
    DrawInstance(PassCommand, F.CpuInstances[InstanceIndex]);
    ++LastStats.DrawCalls;
}

void Renderer::ImplState::ReadShadowMaps(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadTexture(Shadows.ShadowArray);
    if (F.LocalShadowAtlas != nullptr) {
        Builder.ReadTexture(*F.LocalShadowAtlas);
    }
}

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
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
            if (F.RunScreenReflections) {
                Builder.ReadTexture(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)]);
            }
            ReadShadowMaps(F, Builder);
            if (Probes.Capture.Active) {
                ReflectionProbeSlot& Captured = Probes.Slots[Probes.Capture.SlotIndex];
                Builder.ReadTexture(Captured.Irradiance);
                Builder.ReadTexture(Captured.Prefiltered);
            }
            ReadIndirectDraws(F, Builder);
            return ReadPbrGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            DrawOpaqueViews(PassCommand, F, Push);
            for (const ExplicitDraw& Draw : F.CustomOpaqueDraws) {
                DrawExplicitInstance(PassCommand, F, OpaquePipelineOf(F, Draw), Push, Draw.InstanceIndex);
            }
            SkyboxPushConstants SkyPush{};
            SkyPush.GlobalsBufferBindless = Push.GlobalsBufferBindless;
            DrawFullscreen(PassCommand, Pipelines.SkyboxPipeline, F.ViewW, F.ViewH, SkyPush);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::DrawOpaqueViews(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const PbrPushConstants& Push
) {
    const std::array<rhi::GraphicsPipelineHandle, interop::MainViewCount> MainViewPipelines{
        F.SurfacePipelines->PbrWithoutToonSingleSidedPipeline,
        F.SurfacePipelines->PbrWithoutToonDoubleSidedPipeline,
        F.SurfacePipelines->PbrSingleSidedPipeline,
        F.SurfacePipelines->PbrDoubleSidedPipeline,
    };
    const auto ForEachMainView = [&F](const auto& Draw) {
        for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
            if (F.MainViewHasInstances[MainView]) {
                Draw(MainView, interop::IndirectViewMain0 + MainView);
                if (F.RunOcclusionCulling) {
                    Draw(MainView, interop::IndirectViewMainLate0 + MainView);
                }
            }
        }
    };
    ForEachMainView([&](u32 MainView, u32 ViewSlot) {
        DrawIndirectView(PassCommand, F, MainViewPipelines[MainView], Push, ViewSlot);
    });
    if (ActiveScene.PostProcess.VisualizationMode == interop::VisualizationModeWireframe &&
        F.SurfacePipelines->PbrWireframePipeline.IsValid()) {
        PbrPushConstants WireframePush = Push;
        WireframePush.PassFlags = interop::PassFlagWireframe;
        ForEachMainView([&](u32, u32 ViewSlot) {
            DrawIndirectView(PassCommand, F, F.SurfacePipelines->PbrWireframePipeline, WireframePush, ViewSlot);
        });
    }
}

void Renderer::ImplState::AddCharacterOutlinePass(FrameState& F) {
    if (F.OutlineInstanceCount == 0u) {
        return;
    }
    LastStats.OutlineInstances = F.OutlineInstanceCount;
    Graph.AddPass(
        "CharacterOutlinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverColor(Targets.HdrSceneColor);
            Builder.WriteOverColor(Targets.Velocity);
            Builder.WriteOverDepth(*F.ViewportDepth);
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            DrawIndirectView(PassCommand, F, Pipelines.CharacterOutlinePipeline, Push, interop::IndirectViewOutline);
        }
    );
}

void Renderer::ImplState::AddToonSeeThroughPass(FrameState& F) {
    if (!F.RunSeeThrough) {
        return;
    }
    LastStats.SeeThroughDraws = static_cast<u32>(F.SeeThroughDraws.size());
    Graph.AddPass(
        "ToonSeeThroughPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverColor(Targets.HdrSceneColor);
            WriteReactive(F, Builder);
            Builder.WriteOverDepth(*F.PrepassDepth);
            if (F.RunHairDepth) {
                Builder.ReadTexture(Targets.ToonHairDepth);
            }
            ReadShadowMaps(F, Builder);
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags =
                interop::PassFlagSeeThrough | interop::PassFlagNoSceneDepth | interop::PassFlagNoScreenSpaceTextures;
            Push.PassAlphaScale = std::clamp(F.ToonConfig.Shading.SeeThroughOpacity, 0.0f, 1.0f);
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            for (const ExplicitDraw& Draw : F.SeeThroughDraws) {
                const rhi::GraphicsPipelineHandle Pipeline = Draw.DoubleSided
                    ? F.SurfacePipelines->SeeThroughDoubleSidedPipeline
                    : F.SurfacePipelines->SeeThroughSingleSidedPipeline;
                DrawExplicitInstance(PassCommand, F, Pipeline, Push, Draw.InstanceIndex);
            }
        }
    );
}

void Renderer::ImplState::OrderTransparentRuns(FrameState& F) {
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    std::vector<TransparentOrderItem> Items;
    Items.reserve(F.TransparentDraws.size() + Emitters.size());
    for (usize Index = 0; Index < F.TransparentDraws.size(); ++Index) {
        const ExplicitDraw& Draw = F.TransparentDraws[Index];
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = 0,
                .CameraDistanceSquared = Draw.CameraDistanceSquared,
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
    LastStats.ParticleSlots = 0;
    LastStats.ParticleEmitters = 0;
    ParticleGpuState& State = Particles;
    const bool DrawParticles = State.FrameEmitterCount > 0u;
    if (DrawParticles) {
        AddParticleSimulatePass(F);
        LastStats.ParticleSlots = State.FrameSlotCount;
        LastStats.ParticleEmitters = State.FrameEmitterCount;
    }

    if (F.RunSceneBehindCopy) {
        AddSceneBehindCopyPass(F);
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
        std::vector<ExplicitDraw> Draws;
        Draws.reserve(Step.Indices.size());
        for (const u32 Index : Step.Indices) {
            Draws.push_back(F.TransparentDraws[Index]);
        }
        AddTransparentSurfacePass(F, std::move(Draws));
    }
    if (DrawParticles && State.FrameHasRefraction) {
        AddParticleRefractionPass(F);
    }
}

void Renderer::ImplState::WriteReactive(FrameState& F, RenderGraph::PassBuilder& Builder) {
    if (F.ParticleReactive != nullptr) {
        Builder.WriteOverColor(*F.ParticleReactive);
        return;
    }
    F.ParticleReactive = &Targets.ParticleReactive;
    Builder.WriteClearedColor(*F.ParticleReactive, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
}

void Renderer::ImplState::AddSceneBehindCopyPass(FrameState& F) {
    AddFullscreenPass(
        "SceneBehindCopyPass",
        Pipelines.ParticleRefractionPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleRefractionPushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(Targets.HdrSceneColor);
            Push.ShiftTextureBindless = Push.HdrTextureBindless;
            Push.AspectScale = core::Vec2{0.0f, 0.0f};
            Builder.WriteOverColor(Targets.RefractedHdrColor);
            return Push;
        }
    );
}

void Renderer::ImplState::AddTransparentSurfacePass(FrameState& F, std::vector<ExplicitDraw> Draws) {
    Graph.AddPass(
        "HdrTransparentPbrPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverColor(Targets.HdrSceneColor);
            WriteReactive(F, Builder);
            Builder.WriteOverDepth(*F.ViewportDepth);
            if (F.PrepassDepth != nullptr) {
                Builder.ReadTexture(*F.PrepassDepth);
            }
            if (F.RunSceneBehindCopy) {
                Builder.ReadTexture(Targets.RefractedHdrColor);
            }
            if (F.RunHairDepth) {
                Builder.ReadTexture(Targets.ToonHairDepth);
            }
            ReadShadowMaps(F, Builder);
            if (VolumetricFog.FogActive) {
                Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags = interop::PassFlagNoScreenSpaceTextures | interop::PassFlagApplyFog;
            return Push;
        },
        [this, &F, Draws = std::move(Draws)](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            for (const ExplicitDraw& Draw : Draws) {
                DrawExplicitInstance(PassCommand, F, TransparentPipelineOf(F, Draw), Push, Draw.InstanceIndex);
            }
        }
    );
}

}  // namespace plana::render
