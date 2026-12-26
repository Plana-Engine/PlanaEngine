#include "RendererPipelines.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <iterator>
#include <utility>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"
#include "ShaderLoader.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"

namespace plana::render {

namespace pipeline_recipes {

ShaderRecipe Stage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    ShaderStage StageKind,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
) {
    return ShaderRecipe{
        .ModuleName = ModuleName,
        .FileName = FileName,
        .EntryPoint = EntryPoint,
        .Stage = StageKind,
        .DebugName = DebugName,
        .Slot = Slot,
    };
}

ShaderRecipe RayQueryStage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    ShaderStage StageKind,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
) {
    ShaderRecipe Recipe = Stage(ModuleName, FileName, EntryPoint, StageKind, DebugName, Slot);
    Recipe.Needs = DeviceNeed::RayQuery;
    return Recipe;
}

std::vector<rhi::VertexAttribute> ShadowVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
        {.Location = 2, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
    };
}

rhi::GraphicsPipelineDescription FullscreenDescription(
    rhi::ShaderHandle Vs,
    rhi::ShaderHandle Fs,
    rhi::Format Target,
    u32 PushBytes,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = Vs,
        .FragmentShader = Fs,
        .ColorAttachmentFormats = {Target},
        .Cull = rhi::CullMode::None,
        .PushConstantBytes = PushBytes,
        .DebugName = std::string(Name),
    };
}

PipelineRecipe Graphics(
    std::string_view Name,
    rhi::GraphicsPipelineHandle Pipes::* Slot,
    std::function<rhi::GraphicsPipelineDescription(const Shaders&)> Make
) {
    return PipelineRecipe{
        .Name = Name,
        .MakeGraphicsDescription = std::move(Make),
        .GraphicsSlot = Slot,
    };
}

PipelineRecipe Compute(
    std::string_view Name,
    rhi::ComputePipelineHandle Pipes::* Slot,
    std::function<rhi::ComputePipelineDescription(const Shaders&)> Make
) {
    return PipelineRecipe{
        .Name = Name,
        .MakeComputeDescription = std::move(Make),
        .ComputeSlot = Slot,
    };
}

}  // namespace pipeline_recipes

namespace {

[[nodiscard]] bool Meets(const rhi::DeviceProperties& Device, DeviceNeed Need) {
    switch (Need) {
        case DeviceNeed::Nothing:
            return true;
        case DeviceNeed::RayQuery:
            return Device.SupportsRayQuery;
        case DeviceNeed::Wireframe:
            return Device.SupportsWireframe;
    }
    return false;
}

template <typename Recipe>
[[nodiscard]] std::vector<Recipe> JoinGroups(std::initializer_list<std::vector<Recipe>> Groups) {
    std::vector<Recipe> Out;
    for (const std::vector<Recipe>& Group : Groups) {
        Out.insert(Out.end(), Group.begin(), Group.end());
    }
    return Out;
}

}  // namespace

PipelineRegistry::PipelineRegistry()
    : Shaders(
          JoinGroups<ShaderRecipe>({
              pipeline_recipes::SceneShaderRecipes(),
              pipeline_recipes::SurfacesShaderRecipes(),
              pipeline_recipes::PostProcessShaderRecipes(),
              pipeline_recipes::DisplayShaderRecipes(),
              pipeline_recipes::ParticleShaderRecipes(),
              pipeline_recipes::EffectsShaderRecipes(),
              pipeline_recipes::OverlayShaderRecipes(),
          })
      )
    , Pipelines(
          JoinGroups<PipelineRecipe>({
              pipeline_recipes::ScenePipelineRecipes(),
              pipeline_recipes::SurfacesPipelineRecipes(),
              pipeline_recipes::PostProcessPipelineRecipes(),
              pipeline_recipes::EffectsPipelineRecipes(),
              pipeline_recipes::OverlayPipelineRecipes(),
          })
      ) {}

u64 LoadedShader::HashCode() const {
    return core::HashString64(core::AsText(core::BytesOfArray(Spirv)));
}

core::Result<u32> PipelineRegistry::Update(
    rhi::Device& Device,
    ShaderLoader& Loader,
    RendererShaders& InOutShaders,
    RendererPipelines& InOutPipelines
) const {
    std::vector<ShaderRecipe> Supported;
    std::ranges::copy_if(Shaders, std::back_inserter(Supported), [&Device](const ShaderRecipe& Recipe) {
        return Meets(Device.GetProperties(), Recipe.Needs);
    });
    const std::vector<LoadedShader> Loaded = Loader.Load(Supported);

    RendererShaders FreshShaders = InOutShaders;
    RendererPipelines FreshPipelines = InOutPipelines;
    const core::Result<void> ShadersMade = CreateChangedShaders(Device, Supported, Loaded, FreshShaders);
    core::Result<u32> Made = ShadersMade ? CreateChangedPipelines(Device, InOutShaders, FreshShaders, FreshPipelines)
                                         : core::Fail(ShadersMade.error());
    if (!Made) {
        DestroyReplaced(Device, FreshPipelines, InOutPipelines);
        DestroyReplaced(Device, FreshShaders, InOutShaders);
        return Made;
    }
    DestroyReplaced(Device, InOutPipelines, FreshPipelines);
    DestroyReplaced(Device, InOutShaders, FreshShaders);
    InOutShaders = std::move(FreshShaders);
    InOutPipelines = FreshPipelines;
    return Made;
}

core::Result<void> PipelineRegistry::CreateChangedShaders(
    rhi::Device& Device,
    std::span<const ShaderRecipe> Recipes,
    std::span<const LoadedShader> Loaded,
    RendererShaders& InOutShaders
) const {
    std::string Failures;
    InOutShaders.CodeHashes.resize(Recipes.size());
    for (usize Index = 0; Index < Recipes.size(); ++Index) {
        const ShaderRecipe& Recipe = Recipes[Index];
        const LoadedShader& Shader = Loaded[Index];
        if (Shader.Spirv.empty()) {
            PLANA_LOG_ERROR("Shader load failed ({}:{}): {}", Recipe.FileName, Recipe.EntryPoint, Shader.Diagnostics);
            Failures += std::format("{}:{}: {}\n", Recipe.FileName, Recipe.EntryPoint, Shader.Diagnostics);
            continue;
        }
        const u64 CodeHash = Shader.HashCode();
        rhi::ShaderHandle& Slot = InOutShaders.*Recipe.Slot;
        if (Slot.IsValid() && CodeHash == InOutShaders.CodeHashes[Index]) {
            continue;
        }
        InOutShaders.CodeHashes[Index] = CodeHash;
        Slot = Device.CreateShader(Shader.Spirv, Recipe.Stage, Recipe.EntryPoint, Recipe.DebugName);
        if (!Slot.IsValid()) {
            Failures +=
                std::format("{}:{}: the GPU shader module was not created\n", Recipe.FileName, Recipe.EntryPoint);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Failures));
    }
    return {};
}

core::Result<u32> PipelineRegistry::CreateChangedPipelines(
    rhi::Device& Device,
    const RendererShaders& Previous,
    const RendererShaders& ShaderSet,
    RendererPipelines& InOutPipelines
) const {
    u32 MadeCount = 0;
    std::string Failures;
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (!Meets(Device.GetProperties(), Recipe.Needs)) {
            continue;
        }
        bool IsMade = false;
        if (Recipe.GraphicsSlot != nullptr) {
            rhi::GraphicsPipelineHandle& Slot = InOutPipelines.*Recipe.GraphicsSlot;
            const rhi::GraphicsPipelineDescription Old = Recipe.MakeGraphicsDescription(Previous);
            const rhi::GraphicsPipelineDescription New = Recipe.MakeGraphicsDescription(ShaderSet);
            if (!Slot.IsValid() || Old.VertexShader != New.VertexShader || Old.FragmentShader != New.FragmentShader) {
                Slot = Device.CreateGraphicsPipeline(New);
                ++MadeCount;
            }
            IsMade = Slot.IsValid();
        } else if (Recipe.ComputeSlot != nullptr) {
            rhi::ComputePipelineHandle& Slot = InOutPipelines.*Recipe.ComputeSlot;
            const rhi::ComputePipelineDescription New = Recipe.MakeComputeDescription(ShaderSet);
            if (!Slot.IsValid() || Recipe.MakeComputeDescription(Previous).ComputeShader != New.ComputeShader) {
                Slot = Device.CreateComputePipeline(New);
                ++MadeCount;
            }
            IsMade = Slot.IsValid();
        }
        if (!IsMade) {
            PLANA_LOG_ERROR("Pipeline creation failed: {}", Recipe.Name);
            Failures += std::format("pipeline creation failed: {}\n", Recipe.Name);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::DeviceLost, std::move(Failures));
    }
    return MadeCount;
}

core::Result<void> PipelineRegistry::CreateDebugViewPipelines(
    rhi::Device& Device,
    const RendererShaders& ShaderSet,
    RendererPipelines& OutPipelines
) const {
    std::string Failures;
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (!Recipe.ShowsDebugViews || !Meets(Device.GetProperties(), Recipe.Needs)) {
            continue;
        }
        rhi::GraphicsPipelineDescription Description = Recipe.MakeGraphicsDescription(ShaderSet);
        Description.FragmentConstants = PbrFragmentConstants(true);
        Description.DebugName += "WithDebugViews";
        OutPipelines.*Recipe.GraphicsSlot = Device.CreateGraphicsPipeline(Description);
        if (!(OutPipelines.*Recipe.GraphicsSlot).IsValid()) {
            Failures += std::format("debug view pipeline creation failed: {}\n", Recipe.Name);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::DeviceLost, std::move(Failures));
    }
    return {};
}

void PipelineRegistry::DestroyReplaced(
    rhi::Device& Device,
    const RendererShaders& Previous,
    const RendererShaders& Current
) const {
    for (const ShaderRecipe& Recipe : Shaders) {
        if (Previous.*Recipe.Slot != Current.*Recipe.Slot) {
            Device.DestroyShader(Previous.*Recipe.Slot);
        }
    }
}

void PipelineRegistry::DestroyReplaced(
    rhi::Device& Device,
    const RendererPipelines& Previous,
    const RendererPipelines& Current
) const {
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (Recipe.GraphicsSlot != nullptr) {
            if (Previous.*Recipe.GraphicsSlot != Current.*Recipe.GraphicsSlot) {
                Device.DestroyGraphicsPipeline(Previous.*Recipe.GraphicsSlot);
            }
        } else if (Previous.*Recipe.ComputeSlot != Current.*Recipe.ComputeSlot) {
            Device.DestroyComputePipeline(Previous.*Recipe.ComputeSlot);
        }
    }
}

void PipelineRegistry::DestroyPipelines(rhi::Device& Device, RendererPipelines& InOutPipelines) const {
    DestroyReplaced(Device, std::exchange(InOutPipelines, {}), {});
}

}  // namespace plana::render
