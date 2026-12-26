#include <string>
#include <string_view>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/UiDrawList.h"

namespace plana::render::pipeline_recipes {

namespace {

[[nodiscard]] rhi::GraphicsPipelineDescription DebugLineDescription(
    const Shaders& S,
    bool DepthTest,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.DebugLineVs,
        .FragmentShader = S.DebugLineFs,
        .VertexAttributes =
            {
                {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                {.Location = 1, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 12},
            },
        .VertexStrideBytes = sizeof(DebugLineGpuVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = DepthTest,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::None,
        .Topology = rhi::PrimitiveTopology::LineList,
        .PushConstantBytes = sizeof(LinePushConstants),
        .DebugName = std::string(Name),
    };
}

}  // namespace

std::vector<ShaderRecipe> OverlayShaderRecipes() {
    return {
        Stage("DebugLine", "DebugLine.slang", "VertexMain", ShaderStage::Vertex, "DebugLineVS", &Shaders::DebugLineVs),
        Stage(
            "DebugLine",
            "DebugLine.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "DebugLineFS",
            &Shaders::DebugLineFs
        ),
        Stage("Overlay2D", "Overlay2D.slang", "VertexMain", ShaderStage::Vertex, "Overlay2DVS", &Shaders::OverlayVs),
        Stage(
            "Overlay2D",
            "Overlay2D.slang",
            "FragmentMain",
            ShaderStage::Fragment,
            "Overlay2DFS",
            &Shaders::OverlayFs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "MaskVertexMain",
            ShaderStage::Vertex,
            "SelectionMaskVS",
            &Shaders::SelectionMaskVs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "MaskFragmentMain",
            ShaderStage::Fragment,
            "SelectionMaskFS",
            &Shaders::SelectionMaskFs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "OutlineVertexMain",
            ShaderStage::Vertex,
            "SelectionOutlineVS",
            &Shaders::SelectionOutlineVs
        ),
        Stage(
            "SelectionOutline",
            "SelectionOutline.slang",
            "OutlineFragmentMain",
            ShaderStage::Fragment,
            "SelectionOutlineFS",
            &Shaders::SelectionOutlineFs
        ),
    };
}

std::vector<PipelineRecipe> OverlayPipelineRecipes() {
    using rhi::CullMode;
    std::vector<PipelineRecipe> Out;

    Out.push_back(Graphics("DebugLineDepthPipeline", &Pipes::DebugLineDepthPipeline, [](const Shaders& S) {
        return DebugLineDescription(S, true, "DebugLineDepthPipeline");
    }));
    Out.push_back(Graphics("DebugLineOverlayPipeline", &Pipes::DebugLineOverlayPipeline, [](const Shaders& S) {
        return DebugLineDescription(S, false, "DebugLineOverlayPipeline");
    }));
    Out.push_back(Graphics("Overlay2DPipeline", &Pipes::OverlayPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.OverlayVs,
            .FragmentShader = S.OverlayFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 8},
                    {.Location = 2, .AttributeFormat = rhi::Format::RGBA8Unorm, .OffsetBytes = 16},
                },
            .VertexStrideBytes = sizeof(core::UiVertex),
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(OverlayPushConstants),
            .DebugName = "Overlay2DPipeline",
        };
    }));
    Out.push_back(Graphics("SelectionMaskPipeline", &Pipes::SelectionMaskPipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SelectionMaskVs,
            .FragmentShader = S.SelectionMaskFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
                },
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .ColorAttachmentFormats = {rhi::Format::R8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionMaskPipeline",
        };
    }));
    Out.push_back(Graphics("SelectionOutlinePipeline", &Pipes::SelectionOutlinePipeline, [](const Shaders& S) {
        return rhi::GraphicsPipelineDescription{
            .VertexShader = S.SelectionOutlineVs,
            .FragmentShader = S.SelectionOutlineFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionOutlinePipeline",
        };
    }));
    return Out;
}

}  // namespace plana::render::pipeline_recipes
