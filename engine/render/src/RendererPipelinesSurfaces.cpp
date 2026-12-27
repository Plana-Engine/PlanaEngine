#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelineRecipes.h"
#include "plana/asset/AssetFormat.h"

namespace plana::render::pipeline_recipes {

namespace {

[[nodiscard]] std::vector<rhi::VertexAttribute> PbrVertexAttributes() {
    return {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
        {.Location = 2, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 24},
        {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
}

// The lit pass starts from the depth of the prepass. Writing the same depth again would slow it down by a third.
[[nodiscard]] rhi::GraphicsPipelineDescription PbrOpaqueDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.PbrVs,
        .FragmentShader = S.PbrFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
}

[[nodiscard]] rhi::GraphicsPipelineDescription PbrWithoutToonDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    rhi::GraphicsPipelineDescription Description = PbrOpaqueDescription(S, Cull, Name);
    Description.FragmentShader = S.PbrWithoutToonFs;
    return Description;
}

[[nodiscard]] rhi::GraphicsPipelineDescription PbrTransparentDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    return rhi::GraphicsPipelineDescription{
        .VertexShader = S.PbrVs,
        .FragmentShader = S.PbrTransparentFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::R8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .AlphaBlendEnable = true,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
}

[[nodiscard]] rhi::GraphicsPipelineDescription PrepassDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    bool WriteHairStencil,
    bool WriteNormalRoughness,
    std::string_view Name
) {
    rhi::GraphicsPipelineDescription Description{
        .VertexShader = S.PbrVs,
        .FragmentShader = WriteNormalRoughness ? S.PbrNormalRoughnessFs : S.PbrDepthOnlyFs,
        .VertexAttributes = PbrVertexAttributes(),
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {},
        .DepthAttachmentFormat = rhi::Format::D32FloatS8Uint,
        .DepthTestEnable = true,
        .DepthWriteEnable = true,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = Cull,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = std::string(Name),
    };
    if (WriteNormalRoughness) {
        Description.ColorAttachmentFormats = {PrepassNormalRoughnessFormat};
    }
    if (WriteHairStencil) {
        Description.Stencil = rhi::StencilState{
            .Enable = true,
            .Compare = rhi::CompareOp::Always,
            .PassOp = rhi::StencilOp::Replace,
            .Reference = StencilRefHair,
        };
    }
    return Description;
}

[[nodiscard]] rhi::GraphicsPipelineDescription SeeThroughDescription(
    const Shaders& S,
    rhi::CullMode Cull,
    std::string_view Name
) {
    rhi::GraphicsPipelineDescription Description = PbrTransparentDescription(S, Cull, Name);
    Description.DepthAttachmentFormat = rhi::Format::D32FloatS8Uint;
    Description.DepthTestEnable = false;
    Description.DepthWriteEnable = false;
    Description.Stencil = rhi::StencilState{
        .Enable = true,
        .Compare = rhi::CompareOp::Equal,
        .WriteMask = 0u,
        .Reference = StencilRefHair,
    };
    return Description;
}

}  // namespace

std::vector<ShaderRecipe> SurfacesShaderRecipes() {
    return {
        Stage("PbrLit", "PbrLit.slang", "VertexMain", ShaderStage::Vertex, "PbrLitVS", &Shaders::PbrVs),
        Stage("PbrLit", "PbrLit.slang", "FragmentMain", ShaderStage::Fragment, "PbrLitFS", &Shaders::PbrFs),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainWithoutToon",
            ShaderStage::Fragment,
            "PbrWithoutToonFS",
            &Shaders::PbrWithoutToonFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainTransparent",
            ShaderStage::Fragment,
            "PbrTransparentFS",
            &Shaders::PbrTransparentFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainDepthOnly",
            ShaderStage::Fragment,
            "PbrDepthOnlyFS",
            &Shaders::PbrDepthOnlyFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainNormalRoughness",
            ShaderStage::Fragment,
            "PbrNormalRoughnessFS",
            &Shaders::PbrNormalRoughnessFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "FragmentMainGlassNormalRoughness",
            ShaderStage::Fragment,
            "PbrGlassNormalRoughnessFS",
            &Shaders::PbrGlassNormalRoughnessFs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "OutlineVertexMain",
            ShaderStage::Vertex,
            "CharacterOutlineVS",
            &Shaders::OutlineVs
        ),
        Stage(
            "PbrLit",
            "PbrLit.slang",
            "OutlineFragmentMain",
            ShaderStage::Fragment,
            "CharacterOutlineFS",
            &Shaders::OutlineFs
        ),
    };
}

std::vector<PipelineRecipe> SurfacesPipelineRecipes() {
    using rhi::CullMode;
    std::vector<PipelineRecipe> Out;

    Out.push_back(Graphics("PbrSingleSidedPipeline", &Pipes::PbrSingleSidedPipeline, [](const Shaders& S) {
        return PbrOpaqueDescription(S, CullMode::Back, "PbrSingleSidedPipeline");
    }));
    Out.push_back(Graphics("PbrDoubleSidedPipeline", &Pipes::PbrDoubleSidedPipeline, [](const Shaders& S) {
        return PbrOpaqueDescription(S, CullMode::None, "PbrDoubleSidedPipeline");
    }));
    // The faces of a reflection probe have no prepass.
    Out.push_back(Graphics("ReflectionProbeFacePipeline", &Pipes::ReflectionProbeFacePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description =
            PbrOpaqueDescription(S, CullMode::None, "ReflectionProbeFacePipeline");
        Description.DepthWriteEnable = true;
        return Description;
    }));
    Out.push_back(
        Graphics("PbrWithoutToonSingleSidedPipeline", &Pipes::PbrWithoutToonSingleSidedPipeline, [](const Shaders& S) {
            return PbrWithoutToonDescription(S, CullMode::Back, "PbrWithoutToonSingleSidedPipeline");
        })
    );
    Out.push_back(
        Graphics("PbrWithoutToonDoubleSidedPipeline", &Pipes::PbrWithoutToonDoubleSidedPipeline, [](const Shaders& S) {
            return PbrWithoutToonDescription(S, CullMode::None, "PbrWithoutToonDoubleSidedPipeline");
        })
    );
    Out.push_back(Graphics("PbrWireframePipeline", &Pipes::PbrWireframePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description = PbrOpaqueDescription(S, CullMode::None, "PbrWireframePipeline");
        Description.Wireframe = true;
        Description.DepthBiasEnable = true;
        Description.DepthBiasConstantFactor = -4.0f;
        Description.DepthBiasSlopeFactor = -1.5f;
        return Description;
    }));
    Out.back().Needs = DeviceNeed::Wireframe;
    Out.push_back(
        Graphics("PbrTransparentSingleSidedPipeline", &Pipes::PbrTransparentSingleSidedPipeline, [](const Shaders& S) {
            return PbrTransparentDescription(S, CullMode::Back, "PbrTransparentSingleSidedPipeline");
        })
    );
    Out.push_back(
        Graphics("PbrTransparentDoubleSidedPipeline", &Pipes::PbrTransparentDoubleSidedPipeline, [](const Shaders& S) {
            return PbrTransparentDescription(S, CullMode::None, "PbrTransparentDoubleSidedPipeline");
        })
    );
    const auto SolidPrepass = [](const Shaders& S, CullMode Cull, std::string_view Name) {
        rhi::GraphicsPipelineDescription Description = PrepassDescription(S, Cull, false, false, Name);
        Description.FragmentShader = {};
        return Description;
    };
    Out.push_back(Graphics(
        "PrepassSolidSingleSidedPipeline",
        &Pipes::PrepassSolidSingleSidedPipeline,
        [SolidPrepass](const Shaders& S) {
            return SolidPrepass(S, CullMode::Back, "PrepassSolidSingleSidedPipeline");
        }
    ));
    Out.push_back(Graphics(
        "PrepassSolidDoubleSidedPipeline",
        &Pipes::PrepassSolidDoubleSidedPipeline,
        [SolidPrepass](const Shaders& S) {
            return SolidPrepass(S, CullMode::None, "PrepassSolidDoubleSidedPipeline");
        }
    ));
    Out.push_back(Graphics("PrepassSingleSidedPipeline", &Pipes::PrepassSingleSidedPipeline, [](const Shaders& S) {
        return PrepassDescription(S, CullMode::Back, false, false, "PrepassSingleSidedPipeline");
    }));
    Out.push_back(Graphics("PrepassDoubleSidedPipeline", &Pipes::PrepassDoubleSidedPipeline, [](const Shaders& S) {
        return PrepassDescription(S, CullMode::None, false, false, "PrepassDoubleSidedPipeline");
    }));
    Out.push_back(Graphics("PrepassHairStencilPipeline", &Pipes::PrepassHairStencilPipeline, [](const Shaders& S) {
        return PrepassDescription(S, CullMode::None, true, false, "PrepassHairStencilPipeline");
    }));
    Out.push_back(Graphics("ToonHairDepthOnlyPipeline", &Pipes::HairDepthOnlyPipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description =
            PrepassDescription(S, CullMode::None, false, false, "ToonHairDepthOnlyPipeline");
        Description.DepthAttachmentFormat = rhi::Format::D32Float;
        return Description;
    }));
    struct NormalRoughnessPrepass {
        std::string_view Name;
        rhi::GraphicsPipelineHandle Pipes::* Slot;
        CullMode Cull;
        bool WriteHairStencil;
    };
    constexpr std::array<NormalRoughnessPrepass, 3> NormalRoughnessPrepasses{{
        {.Name = "PrepassNormalRoughnessSingleSidedPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessSingleSidedPipeline,
         .Cull = CullMode::Back,
         .WriteHairStencil = false},
        {.Name = "PrepassNormalRoughnessDoubleSidedPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessDoubleSidedPipeline,
         .Cull = CullMode::None,
         .WriteHairStencil = false},
        {.Name = "PrepassNormalRoughnessHairStencilPipeline",
         .Slot = &Pipes::PrepassNormalRoughnessHairStencilPipeline,
         .Cull = CullMode::None,
         .WriteHairStencil = true},
    }};
    for (const NormalRoughnessPrepass& Prepass : NormalRoughnessPrepasses) {
        Out.push_back(Graphics(Prepass.Name, Prepass.Slot, [Prepass](const Shaders& S) {
            rhi::GraphicsPipelineDescription Description =
                PrepassDescription(S, Prepass.Cull, Prepass.WriteHairStencil, true, Prepass.Name);
            Description.DepthWriteEnable = false;
            Description.DepthCompare = rhi::CompareOp::Equal;
            return Description;
        }));
    }
    const auto GlassNormalRoughness = [](const Shaders& S, CullMode Cull, std::string_view Name) {
        rhi::GraphicsPipelineDescription Description = PrepassDescription(S, Cull, false, true, Name);
        Description.FragmentShader = S.PbrGlassNormalRoughnessFs;
        Description.DepthAttachmentFormat = rhi::Format::D32Float;
        return Description;
    };
    Out.push_back(Graphics(
        "GlassNormalRoughnessSingleSidedPipeline",
        &Pipes::GlassNormalRoughnessSingleSidedPipeline,
        [GlassNormalRoughness](const Shaders& S) {
            return GlassNormalRoughness(S, CullMode::Back, "GlassNormalRoughnessSingleSidedPipeline");
        }
    ));
    Out.push_back(Graphics(
        "GlassNormalRoughnessDoubleSidedPipeline",
        &Pipes::GlassNormalRoughnessDoubleSidedPipeline,
        [GlassNormalRoughness](const Shaders& S) {
            return GlassNormalRoughness(S, CullMode::None, "GlassNormalRoughnessDoubleSidedPipeline");
        }
    ));
    Out.push_back(Graphics("CharacterOutlinePipeline", &Pipes::CharacterOutlinePipeline, [](const Shaders& S) {
        rhi::GraphicsPipelineDescription Description =
            PbrOpaqueDescription(S, CullMode::Front, "CharacterOutlinePipeline");
        Description.VertexShader = S.OutlineVs;
        Description.FragmentShader = S.OutlineFs;
        Description.DepthWriteEnable = true;
        return Description;
    }));
    Out.push_back(
        Graphics("ToonSeeThroughSingleSidedPipeline", &Pipes::SeeThroughSingleSidedPipeline, [](const Shaders& S) {
            return SeeThroughDescription(S, CullMode::Back, "ToonSeeThroughSingleSidedPipeline");
        })
    );
    Out.push_back(
        Graphics("ToonSeeThroughDoubleSidedPipeline", &Pipes::SeeThroughDoubleSidedPipeline, [](const Shaders& S) {
            return SeeThroughDescription(S, CullMode::None, "ToonSeeThroughDoubleSidedPipeline");
        })
    );

    constexpr std::array<rhi::GraphicsPipelineHandle Pipes::*, 9> DebugViewSlots{
        &Pipes::PbrSingleSidedPipeline,
        &Pipes::PbrDoubleSidedPipeline,
        &Pipes::PbrWithoutToonSingleSidedPipeline,
        &Pipes::PbrWithoutToonDoubleSidedPipeline,
        &Pipes::PbrWireframePipeline,
        &Pipes::PbrTransparentSingleSidedPipeline,
        &Pipes::PbrTransparentDoubleSidedPipeline,
        &Pipes::SeeThroughSingleSidedPipeline,
        &Pipes::SeeThroughDoubleSidedPipeline,
    };
    for (PipelineRecipe& Recipe : Out) {
        Recipe.ShowsDebugViews = std::ranges::contains(DebugViewSlots, Recipe.GraphicsSlot);
    }
    return Out;
}

}  // namespace plana::render::pipeline_recipes
