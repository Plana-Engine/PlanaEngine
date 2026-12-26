#include "RendererPipelines.h"

#include <format>
#include <initializer_list>
#include <utility>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"
#include "ShaderLoader.h"
#include "plana/core/Log.h"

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

core::Result<void> PipelineRegistry::LoadShaders(
    rhi::Device& Device,
    ShaderLoader& Loader,
    RendererShaders& OutShaders
) const {
    std::string Failures;
    for (const ShaderRecipe& Recipe : Shaders) {
        if (!Meets(Device.GetProperties(), Recipe.Needs)) {
            OutShaders.*Recipe.Slot = {};
            continue;
        }
        std::string Diagnostics;
        const std::vector<u32> Spirv = Loader.Load(Recipe, Diagnostics);
        if (Spirv.empty()) {
            PLANA_LOG_ERROR("Shader load failed ({}:{}): {}", Recipe.FileName, Recipe.EntryPoint, Diagnostics);
            Failures += std::format("{}:{}: {}\n", Recipe.FileName, Recipe.EntryPoint, Diagnostics);
            OutShaders.*Recipe.Slot = {};
            continue;
        }
        OutShaders.*Recipe.Slot = Device.CreateShader(Spirv, Recipe.Stage, Recipe.EntryPoint, Recipe.DebugName);
        if (!(OutShaders.*Recipe.Slot).IsValid()) {
            Failures +=
                std::format("{}:{}: the GPU shader module was not created\n", Recipe.FileName, Recipe.EntryPoint);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Failures));
    }
    return {};
}

core::Result<void> PipelineRegistry::CreatePipelines(
    rhi::Device& Device,
    const RendererShaders& ShaderSet,
    RendererPipelines& OutPipelines
) const {
    std::string Failures;
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (!Meets(Device.GetProperties(), Recipe.Needs)) {
            continue;
        }
        bool Created = false;
        if (Recipe.GraphicsSlot != nullptr) {
            OutPipelines.*Recipe.GraphicsSlot =
                Device.CreateGraphicsPipeline(Recipe.MakeGraphicsDescription(ShaderSet));
            Created = (OutPipelines.*Recipe.GraphicsSlot).IsValid();
        } else if (Recipe.ComputeSlot != nullptr) {
            OutPipelines.*Recipe.ComputeSlot = Device.CreateComputePipeline(Recipe.MakeComputeDescription(ShaderSet));
            Created = (OutPipelines.*Recipe.ComputeSlot).IsValid();
        }
        if (!Created) {
            PLANA_LOG_ERROR("Pipeline creation failed: {}", Recipe.Name);
            Failures += std::format("pipeline creation failed: {}\n", Recipe.Name);
        }
    }
    if (!Failures.empty()) {
        return core::Fail(core::ErrorCode::DeviceLost, std::move(Failures));
    }
    return {};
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

void PipelineRegistry::DestroyShaders(rhi::Device& Device, RendererShaders& InOutShaders) const {
    for (const ShaderRecipe& Recipe : Shaders) {
        Device.DestroyShader(std::exchange(InOutShaders.*Recipe.Slot, {}));
    }
}

void PipelineRegistry::DestroyPipelines(rhi::Device& Device, RendererPipelines& InOutPipelines) const {
    for (const PipelineRecipe& Recipe : Pipelines) {
        if (Recipe.GraphicsSlot != nullptr) {
            Device.DestroyGraphicsPipeline(std::exchange(InOutPipelines.*Recipe.GraphicsSlot, {}));
        } else {
            Device.DestroyComputePipeline(std::exchange(InOutPipelines.*Recipe.ComputeSlot, {}));
        }
    }
}

}  // namespace plana::render
