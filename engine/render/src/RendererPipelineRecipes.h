#pragma once

// Building blocks of the renderer's shader and pipeline recipes (RendererPipelines.h). Each pass group lists its
// recipes in a file of its own, RendererPipelines<Group>.cpp; PipelineRegistry joins the groups.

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
    std::function<rhi::GraphicsPipelineDescription(const Shaders&)> Make,
    bool RequiredForInitialize = true
);

[[nodiscard]] PipelineRecipe Compute(
    std::string_view Name,
    rhi::ComputePipelineHandle Pipes::* Slot,
    std::function<rhi::ComputePipelineDescription(const Shaders&)> Make
);

// Culling, the depth pyramid, shadow maps, image-based lighting bakes, reflection probe capture and the skybox.
[[nodiscard]] std::vector<ShaderRecipe> SceneShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> ScenePipelineRecipes();

// The PBR and toon surfaces: opaque, transparent, depth prepasses, character outlines and see-through.
[[nodiscard]] std::vector<ShaderRecipe> SurfacesShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> SurfacesPipelineRecipes();

// Screen-space occlusion and reflections, depth of field, motion blur, bloom, exposure, TAA, tone mapping and FXAA.
[[nodiscard]] std::vector<ShaderRecipe> PostProcessShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> PostProcessPipelineRecipes();

// Volumetric fog, particles and probe GI.
[[nodiscard]] std::vector<ShaderRecipe> EffectsShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> EffectsPipelineRecipes();

// Debug lines, the 2D overlay and the selection outline.
[[nodiscard]] std::vector<ShaderRecipe> OverlayShaderRecipes();
[[nodiscard]] std::vector<PipelineRecipe> OverlayPipelineRecipes();

}  // namespace plana::render::pipeline_recipes
