#pragma once

#include <functional>
#include <string_view>
#include <vector>

#include "RendererPipelines.h"

namespace plana::render::pipeline_recipes {

using Shaders = RendererShaders;
using Pipes = RendererPipelines;
using rhi::ShaderStage;

[[nodiscard]] ShaderRecipe Stage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    ShaderStage StageKind,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
);

[[nodiscard]] ShaderRecipe RayQueryStage(
    std::string_view ModuleName,
    std::string_view FileName,
    std::string_view EntryPoint,
    ShaderStage StageKind,
    std::string_view DebugName,
    rhi::ShaderHandle Shaders::* Slot
);

[[nodiscard]] std::vector<rhi::VertexAttribute> ShadowVertexAttributes();

[[nodiscard]] rhi::GraphicsPipelineDescription FullscreenDescription(
    rhi::ShaderHandle Vs,
    rhi::ShaderHandle Fs,
    rhi::Format Target,
    u32 PushBytes,
    std::string_view Name
);

[[nodiscard]] PipelineRecipe Graphics(
    std::string_view Name,
    rhi::GraphicsPipelineHandle Pipes::* Slot,
    std::function<rhi::GraphicsPipelineDescription(const Shaders&)> Make
);

[[nodiscard]] PipelineRecipe Compute(
    std::string_view Name,
    rhi::ComputePipelineHandle Pipes::* Slot,
    std::function<rhi::ComputePipelineDescription(const Shaders&)> Make
);

[[nodiscard]] std::vector<ShaderRecipe> SceneShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> ScenePipelineRecipes();

[[nodiscard]] std::vector<ShaderRecipe> SurfacesShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> SurfacesPipelineRecipes();

[[nodiscard]] std::vector<ShaderRecipe> PostProcessShaderRecipes();
[[nodiscard]] std::vector<ShaderRecipe> DisplayShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> PostProcessPipelineRecipes();

[[nodiscard]] std::vector<ShaderRecipe> ParticleShaderRecipes();
[[nodiscard]] std::vector<ShaderRecipe> EffectsShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> EffectsPipelineRecipes();

[[nodiscard]] std::vector<ShaderRecipe> OverlayShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> OverlayPipelineRecipes();

}  // namespace plana::render::pipeline_recipes
