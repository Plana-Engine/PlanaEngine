#include <algorithm>
#include <format>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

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

rhi::GraphicsPipelineDescription CustomLitDescription(bool Transparent, bool HasDebugViews) {
    rhi::GraphicsPipelineDescription Description{
        .FragmentConstants = PbrFragmentConstants(HasDebugViews),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthWriteEnable = false,
        .AlphaBlendEnable = Transparent,
    };
    Description.ColorAttachmentFormats.push_back(Transparent ? rhi::Format::R8Unorm : rhi::Format::RG16Float);
    return Description;
}

rhi::GraphicsPipelineDescription CustomDepthOnlyDescription() {
    return {.DepthAttachmentFormat = rhi::Format::D32FloatS8Uint, .DepthWriteEnable = true};
}

rhi::GraphicsPipelineDescription CustomNormalRoughnessDescription() {
    return {
        .ColorAttachmentFormats = {PrepassNormalRoughnessFormat},
        .DepthAttachmentFormat = rhi::Format::D32FloatS8Uint,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::Equal,
    };
}

rhi::GraphicsPipelineDescription CustomGlassNormalRoughnessDescription() {
    return {
        .ColorAttachmentFormats = {PrepassNormalRoughnessFormat},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthWriteEnable = true,
    };
}

// 0 stands for a shader that did not load; its set has Failures.
[[nodiscard]] std::vector<u64> HashCodeOf(std::span<const core::Result<LoadedShader>> Loaded) {
    const auto Hash = [](const core::Result<LoadedShader>& Shader) -> u64 {
        if (!Shader) {
            return 0;
        }
        return Shader->HashCode();
    };
    return std::ranges::to<std::vector>(Loaded | std::views::transform(Hash));
}

void Fail(CustomSurfacePipelineSet& Set, const std::string& Failure) {
    PLANA_LOG_ERROR("{}", Failure);
    Set.Failures += Failure + '\n';
}

}  // namespace

const RendererPipelines& Renderer::ImplState::SelectSurfacePipelines() {
    if (ActiveScene.PostProcess.VisualizationMode == VisualizationMode::Lit) {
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

bool Renderer::ImplState::ShowsDebugViews() const noexcept {
    return ActiveScene.PostProcess.VisualizationMode != VisualizationMode::Lit;
}

const CustomSurfacePipelineSet* Renderer::ImplState::ResolveCustomSurfacePipelines(std::string_view ShaderPath) {
    if (ShaderPath.empty()) {
        return nullptr;
    }
    const CustomSurfacePipelineSets& Sets = CustomSurfacePipelines[ShowsDebugViews() ? 1u : 0u];
    auto Found = Sets.find(ShaderPath);
    if (Found == Sets.end()) {
        FinishCustomSurfaces();
        StartCustomSurfaces(std::vector{std::string(ShaderPath)});
        FinishCustomSurfaces();
        Found = Sets.find(ShaderPath);
    }
    return Found->second.Failures.empty() ? &Found->second : nullptr;
}

void Renderer::ImplState::StartCustomSurfaces(std::span<const std::string> ShaderPaths) {
    const bool HasDebugViews = ShowsDebugViews();
    std::vector<std::string> Missing;
    std::ranges::copy_if(ShaderPaths, std::back_inserter(Missing), [&](const std::string& Path) {
        return !CustomSurfacePipelines[HasDebugViews ? 1u : 0u].contains(Path);
    });
    if (Missing.empty()) {
        return;
    }
    CustomSurfacesInWork = std::make_unique<CustomSurfaceLoad>();
    CustomSurfaceLoad& Load = *CustomSurfacesInWork;
    Load.HasDebugViews = HasDebugViews;
    Load.ShaderPaths = std::move(Missing);
    Load.Loading = CustomSurfaceLoader.Dispatch([this, &Load] {
        Load.Loaded = ShaderFiles.LoadCustomSurfaces(Load.ShaderPaths);
    });
}

bool Renderer::ImplState::AdvanceCustomSurfaces() {
    if (CustomSurfacesInWork == nullptr) {
        return true;
    }
    if (!CustomSurfacesInWork->Loading.IsComplete() || !PipelineBuildOf(*CustomSurfacesInWork).Pipelines.IsDone()) {
        return false;
    }
    FinishCustomSurfaces();
    return true;
}

void Renderer::ImplState::FinishCustomSurfaces() {
    if (CustomSurfacesInWork == nullptr) {
        return;
    }
    CustomSurfaceLoad& Load = *CustomSurfacesInWork;
    CustomSurfaceLoader.Wait(Load.Loading);
    CustomSurfacePipelines[Load.HasDebugViews ? 1u : 0u].merge(
        FinishCustomSurfacePipelines(std::move(PipelineBuildOf(Load)))
    );
    CustomSurfacesInWork.reset();
}

CustomSurfacePipelineBuild& Renderer::ImplState::PipelineBuildOf(CustomSurfaceLoad& Load) {
    if (Load.Build) {
        return *Load.Build;
    }
    CustomSurfacePipelineRequest Request;
    for (const auto& [Path, Loaded] : Load.Loaded) {
        AddCustomSurface(Request, Path, Load.HasDebugViews, Loaded);
    }
    return Load.Build.emplace(StartCustomSurfacePipelines(std::move(Request)));
}

void Renderer::ImplState::AddCustomSurface(
    CustomSurfacePipelineRequest& Request,
    const std::string& ShaderPath,
    bool HasDebugViews,
    std::span<const core::Result<LoadedShader>> Loaded
) {
    CustomSurfacePipelineSet& Set = Request.Sets[ShaderPath];
    Set.CodeHashes = HashCodeOf(Loaded);
    Set.VertexShader = Shaders.PbrVs;
    const auto AddPass = [&](CustomSurfacePassPipelines& Pass,
                             std::string_view EntryPoint,
                             rhi::GraphicsPipelineDescription Description) {
        const auto Index = static_cast<usize>(
            std::ranges::find(CustomSurfaceEntryPoints, EntryPoint) - CustomSurfaceEntryPoints.begin()
        );
        const core::Result<LoadedShader>& Shader = Loaded[Index];
        if (!Shader) {
            Fail(
                Set,
                std::format(
                    "Custom surface shader '{}' has no usable {}: {}",
                    ShaderPath,
                    EntryPoint,
                    Shader.error().Message
                )
            );
            return;
        }
        Pass.FragmentShader = RhiDevice.CreateShader(
            Shader->Spirv,
            rhi::ShaderStage::Fragment,
            EntryPoint,
            std::format("CustomSurface{}({})", EntryPoint, ShaderPath)
        );
        Description.VertexShader = Shaders.PbrVs;
        Description.FragmentShader = Pass.FragmentShader;
        Description.VertexAttributes = CustomSurfaceVertexAttributes();
        Description.VertexStrideBytes = sizeof(asset::PbrStaticVertex);
        Description.DepthTestEnable = true;
        Description.PushConstantBytes = sizeof(PbrPushConstants);
        Description.Cull = rhi::CullMode::Back;
        Description.DebugName = std::format("CustomSurface{}Single({})", EntryPoint, ShaderPath);
        Request.Descriptions.push_back(Description);
        Request.Slots.push_back({.Set = &Set, .Pipeline = &Pass.SingleSided});
        Description.Cull = rhi::CullMode::None;
        Description.DebugName = std::format("CustomSurface{}Double({})", EntryPoint, ShaderPath);
        Request.Descriptions.push_back(std::move(Description));
        Request.Slots.push_back({.Set = &Set, .Pipeline = &Pass.DoubleSided});
    };
    AddPass(Set.Opaque, "FragmentMain", CustomLitDescription(false, HasDebugViews));
    AddPass(Set.OpaqueWithoutToon, "FragmentMainWithoutToon", CustomLitDescription(false, HasDebugViews));
    AddPass(Set.Transparent, "FragmentMainTransparent", CustomLitDescription(true, HasDebugViews));
    AddPass(Set.DepthOnly, "FragmentMainDepthOnly", CustomDepthOnlyDescription());
    AddPass(Set.NormalRoughness, "FragmentMainNormalRoughness", CustomNormalRoughnessDescription());
    AddPass(Set.GlassNormalRoughness, "FragmentMainGlassNormalRoughness", CustomGlassNormalRoughnessDescription());
}

CustomSurfacePipelineBuild Renderer::ImplState::StartCustomSurfacePipelines(CustomSurfacePipelineRequest Request) {
    rhi::PipelineBuild Started = RhiDevice.StartPipelines(Request.Descriptions, {});
    return {.Request = std::move(Request), .Pipelines = std::move(Started)};
}

CustomSurfacePipelineSets Renderer::ImplState::FinishCustomSurfacePipelines(CustomSurfacePipelineBuild Build) {
    const rhi::PipelineHandles Made = RhiDevice.FinishPipelines(std::move(Build.Pipelines));
    CustomSurfacePipelineRequest& Request = Build.Request;
    for (usize Index = 0; Index < Request.Slots.size(); ++Index) {
        const CustomSurfacePipelineRequest::Slot& Slot = Request.Slots[Index];
        *Slot.Pipeline = Made.Graphics[Index];
        if (!Made.Graphics[Index].IsValid()) {
            Fail(*Slot.Set, std::format("Custom surface pipeline {} failed", Request.Descriptions[Index].DebugName));
        }
    }
    return std::move(Request.Sets);
}

core::Result<void> Renderer::ImplState::ReloadCustomSurfacePipelines() {
    std::vector<std::string> Paths;
    for (const CustomSurfacePipelineSets& Sets : CustomSurfacePipelines) {
        std::ranges::copy(Sets | std::views::keys, std::back_inserter(Paths));
    }
    std::ranges::sort(Paths);
    Paths.erase(std::ranges::unique(Paths).begin(), Paths.end());
    const LoadedCustomSurfaces Loaded = ShaderFiles.LoadCustomSurfaces(Paths);

    std::string Failures;
    for (const bool HasDebugViews : {false, true}) {
        CustomSurfacePipelineSets& Sets = CustomSurfacePipelines[HasDebugViews ? 1u : 0u];
        CustomSurfacePipelineRequest Request;
        for (const auto& [Path, Set] : Sets) {
            const std::vector<core::Result<LoadedShader>>& Fresh = Loaded.at(Path);
            if (!Set.Failures.empty() || Set.CodeHashes != HashCodeOf(Fresh) || Set.VertexShader != Shaders.PbrVs) {
                AddCustomSurface(Request, Path, HasDebugViews, Fresh);
            }
        }
        CustomSurfacePipelineBuild Build = StartCustomSurfacePipelines(std::move(Request));
        for (auto& [Path, Fresh] : FinishCustomSurfacePipelines(std::move(Build))) {
            Failures += Fresh.Failures;
            if (Fresh.Failures.empty()) {
                std::swap(Sets[Path], Fresh);
            }
            DestroyCustomSurfacePipelines(Fresh);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Failures));
    }
    return {};
}

void Renderer::ImplState::DestroyCustomSurfacePipelines(const CustomSurfacePipelineSet& Set) {
    for (const CustomSurfacePassPipelines& Pass :
         {Set.Opaque,
          Set.OpaqueWithoutToon,
          Set.Transparent,
          Set.DepthOnly,
          Set.NormalRoughness,
          Set.GlassNormalRoughness}) {
        RhiDevice.DestroyGraphicsPipeline(Pass.SingleSided);
        RhiDevice.DestroyGraphicsPipeline(Pass.DoubleSided);
        RhiDevice.DestroyShader(Pass.FragmentShader);
    }
}

rhi::GraphicsPipelineHandle Renderer::ImplState::OpaquePipelineOf(const FrameState& F, const ExplicitDraw& Draw) {
    const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
    if (Custom != nullptr) {
        return (Draw.Toon ? Custom->Opaque : Custom->OpaqueWithoutToon).For(Draw);
    }
    return Draw.DoubleSided ? F.SurfacePipelines->PbrDoubleSidedPipeline : F.SurfacePipelines->PbrSingleSidedPipeline;
}

rhi::GraphicsPipelineHandle Renderer::ImplState::TransparentPipelineOf(const FrameState& F, const ExplicitDraw& Draw) {
    const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
    if (Custom != nullptr) {
        return Custom->Transparent.For(Draw);
    }
    return Draw.DoubleSided ? F.SurfacePipelines->PbrTransparentDoubleSidedPipeline
                            : F.SurfacePipelines->PbrTransparentSingleSidedPipeline;
}

rhi::GraphicsPipelineHandle Renderer::ImplState::GlassNormalRoughnessPipelineOf(const ExplicitDraw& Draw) {
    const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
    if (Custom != nullptr) {
        return Custom->GlassNormalRoughness.For(Draw);
    }
    return Draw.DoubleSided ? Pipelines.GlassNormalRoughnessDoubleSidedPipeline
                            : Pipelines.GlassNormalRoughnessSingleSidedPipeline;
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

// A custom surface whose shader failed to compile is drawn with the default one.
void Renderer::ImplState::DrawPrepassCustomSurfaces(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const PbrPushConstants& Push,
    CustomSurfacePassPipelines CustomSurfacePipelineSet::* Pass,
    const PrepassPipelineSet& Default
) {
    if (F.CustomOpaqueDraws.empty()) {
        return;
    }
    BindMeshBuffers(PassCommand);
    for (const ExplicitDraw& Draw : F.CustomOpaqueDraws) {
        const CustomSurfacePipelineSet* Custom = ResolveCustomSurfacePipelines(Draw.CustomShaderPath);
        const rhi::GraphicsPipelineHandle Pipeline = Custom != nullptr ? (Custom->*Pass).For(Draw) : Default.For(Draw);
        DrawExplicitInstance(PassCommand, F, Pipeline, Push, Draw.InstanceIndex);
    }
}

void Renderer::ImplState::AddDepthCopyPass(
    const FrameState& F,
    std::string Name,
    GraphTexture& Source,
    GraphTexture& Target
) {
    AddFullscreenPass(
        std::move(Name),
        Pipelines.DepthCopyPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenReflectionPushConstants Push{};
            Push.DepthBindless = Builder.ReadTexture(Source);
            Builder.WriteClearedDepth(Target);
            return Push;
        }
    );
}

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
    // With the depth known, only the surface seen in a pixel is lit, whatever the draw order.
    AddDepthCopyPass(F, "SceneDepthCopyPass", Targets.PrepassDepth, *F.ViewportDepth);
    Graph.AddPass(
        "HdrPbrAndSkyboxPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedColor(Targets.HdrSceneColor, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
            Builder.WriteClearedColor(Targets.Velocity, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteOverDepth(*F.ViewportDepth);
            Builder.ReadTexture(Targets.PrepassDepth);
            if (F.RunLidDepth) {
                Builder.ReadTexture(Targets.ToonLidDepth);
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
            if (F.ReflectionDepth != nullptr) {
                Builder.ReadTexture(*F.ReflectionDepth);
            }
            if (F.RunSunVisibility) {
                Builder.ReadTexture(Targets.SunVisibility);
            }
            if (F.RunRectLightVisibility) {
                for (GraphTexture& Filtered : Targets.RectLightVisibility) {
                    Builder.ReadTexture(Filtered);
                }
            }
            if (F.RunGiLookup) {
                Builder.ReadTexture(Targets.GiLookup);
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
            SkyPush.ShowsSunDisc = 1u;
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
    const std::array<rhi::GraphicsPipelineHandle, 4> MainBucketPipelines{
        F.SurfacePipelines->PbrWithoutToonSingleSidedPipeline,
        F.SurfacePipelines->PbrWithoutToonDoubleSidedPipeline,
        F.SurfacePipelines->PbrSingleSidedPipeline,
        F.SurfacePipelines->PbrDoubleSidedPipeline,
    };
    constexpr u32 LitPipelineBits = MainBucketDoubleSidedBit | MainBucketToonBit;
    const auto ForEachMainBucket = [&F](const auto& Draw) {
        for (u32 MainBucket = 0; MainBucket < MainBucketCount; ++MainBucket) {
            if (F.MainBucketHasInstances[MainBucket]) {
                Draw(MainBucket, IndirectBucketMain0 + MainBucket);
                if (F.RunOcclusionCulling) {
                    Draw(MainBucket, IndirectBucketMainLate0 + MainBucket);
                }
            }
        }
    };
    ForEachMainBucket([&](u32 MainBucket, u32 BucketIndex) {
        DrawIndirectBucket(PassCommand, F, MainBucketPipelines[MainBucket & LitPipelineBits], Push, BucketIndex);
    });
    if (ActiveScene.PostProcess.VisualizationMode == VisualizationMode::Wireframe &&
        F.SurfacePipelines->PbrWireframePipeline.IsValid()) {
        PbrPushConstants WireframePush = Push;
        WireframePush.PassFlags = PassFlagWireframe;
        ForEachMainBucket([&](u32, u32 BucketIndex) {
            DrawIndirectBucket(PassCommand, F, F.SurfacePipelines->PbrWireframePipeline, WireframePush, BucketIndex);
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
            DrawIndirectBucket(PassCommand, F, Pipelines.CharacterOutlinePipeline, Push, IndirectBucketOutline);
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
            Builder.WriteOverDepth(Targets.PrepassDepth);
            if (F.RunFaceDepth) {
                Builder.ReadTexture(Targets.ToonFaceDepth);
            }
            if (F.RunLidDepth) {
                Builder.ReadTexture(Targets.ToonLidDepth);
            }
            if (F.RunHairDepth) {
                Builder.ReadTexture(Targets.ToonHairDepth);
            }
            ReadShadowMaps(F, Builder);
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags = PassFlagSeeThrough | PassFlagNoSceneDepth | PassFlagNoScreenSpaceTextures;
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            for (const ExplicitDraw& Draw : F.SeeThroughDraws) {
                PbrPushConstants DrawPush = Push;
                DrawPush.PassAlphaScale = std::clamp(Draw.SeeThroughOpacity, 0.0f, 1.0f);
                const rhi::GraphicsPipelineHandle Pipeline = Draw.DoubleSided
                    ? F.SurfacePipelines->SeeThroughDoubleSidedPipeline
                    : F.SurfacePipelines->SeeThroughSingleSidedPipeline;
                DrawExplicitInstance(PassCommand, F, Pipeline, DrawPush, Draw.InstanceIndex);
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
            if (F.ReflectionDepth != nullptr) {
                Builder.ReadTexture(Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)]);
                Builder.ReadTexture(*F.ReflectionDepth);
            }
            Builder.ReadTexture(Targets.PrepassDepth);
            if (F.RunLidDepth) {
                Builder.ReadTexture(Targets.ToonLidDepth);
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
            Push.PassFlags = PassFlagNoScreenSpaceTextures | PassFlagApplyFog;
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
