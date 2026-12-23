#include <array>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

[[nodiscard]] VkPipelineLayout CreateBindlessPipelineLayout(
    const DeviceImplState& State,
    VkShaderStageFlags Stages,
    u32 PushConstantBytes
) {
    VkPushConstantRange PushRange{};
    PushRange.stageFlags = Stages;
    PushRange.offset = 0;
    PushRange.size = PushConstantBytes;

    VkPipelineLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    LayoutInfo.setLayoutCount = 1;
    LayoutInfo.pSetLayouts = &State.BindlessLayout;
    if (PushConstantBytes > 0) {
        LayoutInfo.pushConstantRangeCount = 1;
        LayoutInfo.pPushConstantRanges = &PushRange;
    }

    VkPipelineLayout Layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(State.LogicalDevice, &LayoutInfo, nullptr, &Layout) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return Layout;
}

[[nodiscard]] VkPipelineRasterizationStateCreateInfo MakeRasterizationState(
    const GraphicsPipelineDescription& Description,
    bool SupportsDepthClamp
) {
    VkPipelineRasterizationStateCreateInfo Raster{};
    Raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    Raster.depthClampEnable = (Description.DepthClampEnable && SupportsDepthClamp) ? VK_TRUE : VK_FALSE;
    Raster.rasterizerDiscardEnable = VK_FALSE;
    Raster.polygonMode = Description.Wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    Raster.cullMode = ToVkCullMode(Description.Cull);
    Raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    Raster.depthBiasEnable = Description.DepthBiasEnable ? VK_TRUE : VK_FALSE;
    Raster.depthBiasConstantFactor = Description.DepthBiasConstantFactor;
    Raster.depthBiasSlopeFactor = Description.DepthBiasSlopeFactor;
    Raster.lineWidth = 1.0f;
    return Raster;
}

[[nodiscard]] VkPipelineDepthStencilStateCreateInfo MakeDepthStencilState(
    const GraphicsPipelineDescription& Description
) {
    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    DepthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    DepthStencil.depthTestEnable = Description.DepthTestEnable ? VK_TRUE : VK_FALSE;
    DepthStencil.depthWriteEnable = Description.DepthWriteEnable ? VK_TRUE : VK_FALSE;
    DepthStencil.depthCompareOp = ToVkCompareOp(Description.DepthCompare);
    if (Description.Stencil.Enable) {
        const VkStencilOpState StencilFace{
            .failOp = ToVkStencilOp(Description.Stencil.FailOp),
            .passOp = ToVkStencilOp(Description.Stencil.PassOp),
            .depthFailOp = ToVkStencilOp(Description.Stencil.DepthFailOp),
            .compareOp = ToVkCompareOp(Description.Stencil.Compare),
            .compareMask = Description.Stencil.ReadMask,
            .writeMask = Description.Stencil.WriteMask,
            .reference = Description.Stencil.Reference,
        };
        DepthStencil.stencilTestEnable = VK_TRUE;
        DepthStencil.front = StencilFace;
        DepthStencil.back = StencilFace;
    }
    return DepthStencil;
}

[[nodiscard]] VkPipelineColorBlendAttachmentState MakeBlendAttachment(const GraphicsPipelineDescription& Description) {
    VkPipelineColorBlendAttachmentState BlendAttachment{};
    BlendAttachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (Description.AlphaBlendEnable) {
        BlendAttachment.blendEnable = VK_TRUE;
        BlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        BlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        BlendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        BlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        BlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        BlendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    } else if (Description.TransmittanceBlendEnable) {
        BlendAttachment.blendEnable = VK_TRUE;
        BlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        BlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        BlendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        BlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        BlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        BlendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        BlendAttachment.blendEnable = VK_FALSE;
    }
    return BlendAttachment;
}

}  // namespace

GraphicsPipelineHandle Device::CreateGraphicsPipeline(const GraphicsPipelineDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }
    if (Description.Wireframe && !Impl->Properties.SupportsWireframe) {
        PLANA_LOG_WARN("Pipeline '{}' needs wireframe rasterization (fillModeNonSolid)", Description.DebugName);
        return {};
    }

    const ShaderSlot* Vs = Impl->FindShader(Description.VertexShader);
    const ShaderSlot* Fs =
        Description.FragmentShader.IsValid() ? Impl->FindShader(Description.FragmentShader) : nullptr;
    if (Vs == nullptr || (Description.FragmentShader.IsValid() && Fs == nullptr)) {
        PLANA_LOG_ERROR("CreateGraphicsPipeline requires valid shader handles");
        return {};
    }

    VkPipelineLayout Layout = CreateBindlessPipelineLayout(
        *Impl,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        Description.PushConstantBytes
    );
    if (Layout == VK_NULL_HANDLE) {
        return {};
    }

    std::vector<VkSpecializationMapEntry> ConstantEntries;
    ConstantEntries.reserve(Description.FragmentConstants.size());
    for (u32 Id = 0; Id < Description.FragmentConstants.size(); ++Id) {
        ConstantEntries.push_back(
            VkSpecializationMapEntry{
                .constantID = Id,
                .offset = Id * static_cast<u32>(sizeof(u32)),
                .size = sizeof(u32),
            }
        );
    }
    const VkSpecializationInfo FragmentSpecialization{
        .mapEntryCount = static_cast<u32>(ConstantEntries.size()),
        .pMapEntries = ConstantEntries.data(),
        .dataSize = Description.FragmentConstants.size() * sizeof(u32),
        .pData = Description.FragmentConstants.data(),
    };

    std::vector<VkPipelineShaderStageCreateInfo> Stages;
    Stages.reserve(2);
    Stages.push_back(
        VkPipelineShaderStageCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = Vs->Module,
            .pName = Vs->EntryPoint.c_str(),
        }
    );
    if (Fs != nullptr) {
        Stages.push_back(
            VkPipelineShaderStageCreateInfo{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module = Fs->Module,
                .pName = Fs->EntryPoint.c_str(),
                .pSpecializationInfo = ConstantEntries.empty() ? nullptr : &FragmentSpecialization,
            }
        );
    }

    VkVertexInputBindingDescription BindingDescription{};
    BindingDescription.binding = 0;
    BindingDescription.stride = Description.VertexStrideBytes;
    BindingDescription.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> Attributes;
    Attributes.reserve(Description.VertexAttributes.size());
    for (const VertexAttribute& Attribute : Description.VertexAttributes) {
        VkVertexInputAttributeDescription NativeAttribute{};
        NativeAttribute.location = Attribute.Location;
        NativeAttribute.binding = 0;
        NativeAttribute.format = ToVkFormat(Attribute.AttributeFormat);
        NativeAttribute.offset = Attribute.OffsetBytes;
        Attributes.push_back(NativeAttribute);
    }

    VkPipelineVertexInputStateCreateInfo VertexInput{};
    VertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (!Attributes.empty() && Description.VertexStrideBytes > 0) {
        VertexInput.vertexBindingDescriptionCount = 1;
        VertexInput.pVertexBindingDescriptions = &BindingDescription;
        VertexInput.vertexAttributeDescriptionCount = static_cast<u32>(Attributes.size());
        VertexInput.pVertexAttributeDescriptions = Attributes.data();
    }

    VkPipelineInputAssemblyStateCreateInfo InputAssembly{};
    InputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    InputAssembly.topology = ToVkTopology(Description.Topology);
    InputAssembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo ViewportState{};
    ViewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    ViewportState.viewportCount = 1;
    ViewportState.scissorCount = 1;

    const VkPipelineRasterizationStateCreateInfo Raster =
        MakeRasterizationState(Description, Impl->Properties.SupportsDepthClamp);

    VkPipelineMultisampleStateCreateInfo Multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

    const VkPipelineDepthStencilStateCreateInfo DepthStencil = MakeDepthStencilState(Description);

    std::vector<VkFormat> ColorFormats;
    std::vector<VkPipelineColorBlendAttachmentState> BlendAttachments;
    ColorFormats.reserve(Description.ColorAttachmentFormats.size());
    BlendAttachments.reserve(Description.ColorAttachmentFormats.size());
    for (Format ColorFormat : Description.ColorAttachmentFormats) {
        ColorFormats.push_back(ToVkFormat(ColorFormat));
        BlendAttachments.push_back(MakeBlendAttachment(Description));
    }

    VkPipelineColorBlendStateCreateInfo ColorBlend{};
    ColorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    ColorBlend.attachmentCount = static_cast<u32>(BlendAttachments.size());
    ColorBlend.pAttachments = BlendAttachments.empty() ? nullptr : BlendAttachments.data();

    const std::array<VkDynamicState, 2> DynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo DynamicInfo{};
    DynamicInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    DynamicInfo.dynamicStateCount = static_cast<u32>(DynamicStates.size());
    DynamicInfo.pDynamicStates = DynamicStates.data();

    VkPipelineRenderingCreateInfo RenderingCreate{};
    RenderingCreate.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    RenderingCreate.colorAttachmentCount = static_cast<u32>(ColorFormats.size());
    RenderingCreate.pColorAttachmentFormats = ColorFormats.empty() ? nullptr : ColorFormats.data();
    RenderingCreate.depthAttachmentFormat = ToVkFormat(Description.DepthAttachmentFormat);
    if (HasStencilAspect(Description.DepthAttachmentFormat)) {
        RenderingCreate.stencilAttachmentFormat = ToVkFormat(Description.DepthAttachmentFormat);
    }

    VkGraphicsPipelineCreateInfo PipeInfo{};
    PipeInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    PipeInfo.pNext = &RenderingCreate;
    PipeInfo.stageCount = static_cast<u32>(Stages.size());
    PipeInfo.pStages = Stages.data();
    PipeInfo.pVertexInputState = &VertexInput;
    PipeInfo.pInputAssemblyState = &InputAssembly;
    PipeInfo.pViewportState = &ViewportState;
    PipeInfo.pRasterizationState = &Raster;
    PipeInfo.pMultisampleState = &Multisample;
    PipeInfo.pDepthStencilState = &DepthStencil;
    PipeInfo.pColorBlendState = &ColorBlend;
    PipeInfo.pDynamicState = &DynamicInfo;
    PipeInfo.layout = Layout;

    VkPipeline Pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(Impl->LogicalDevice, VK_NULL_HANDLE, 1, &PipeInfo, nullptr, &Pipeline) !=
        VK_SUCCESS) {
        vkDestroyPipelineLayout(Impl->LogicalDevice, Layout, nullptr);
        PLANA_LOG_ERROR("vkCreateGraphicsPipelines failed for '{}'", Description.DebugName);
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreePipelineIndices.empty()) {
        SlotIndex = Impl->FreePipelineIndices.back();
        Impl->FreePipelineIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Pipelines.size());
        Impl->Pipelines.emplace_back();
    }

    PipelineSlot& Slot = Impl->Pipelines[SlotIndex];
    Slot.Pipeline = Pipeline;
    Slot.Layout = Layout;
    Slot.PushConstantBytes = Description.PushConstantBytes;
    Slot.DebugName = Description.DebugName;
    Slot.Alive = true;
    return GraphicsPipelineHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyGraphicsPipeline(GraphicsPipelineHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Pipelines.size()) {
        return;
    }
    PipelineSlot& Slot = Impl->Pipelines[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Pipeline;
    Entry.Pipeline = Slot.Pipeline;
    Entry.PipelineLayout = Slot.Layout;

    Slot.Pipeline = VK_NULL_HANDLE;
    Slot.Layout = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreePipelineIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

ComputePipelineHandle Device::CreateComputePipeline(const ComputePipelineDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }

    const ShaderSlot* Cs = Impl->FindShader(Description.ComputeShader);
    if (Cs == nullptr) {
        PLANA_LOG_ERROR("CreateComputePipeline requires a valid compute shader");
        return {};
    }

    VkPipelineLayout Layout =
        CreateBindlessPipelineLayout(*Impl, VK_SHADER_STAGE_COMPUTE_BIT, Description.PushConstantBytes);
    if (Layout == VK_NULL_HANDLE) {
        return {};
    }

    VkComputePipelineCreateInfo PipeInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = Cs->Module,
                .pName = Cs->EntryPoint.c_str(),
            },
        .layout = Layout,
    };

    VkPipeline Pipeline = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(Impl->LogicalDevice, VK_NULL_HANDLE, 1, &PipeInfo, nullptr, &Pipeline) != VK_SUCCESS) {
        vkDestroyPipelineLayout(Impl->LogicalDevice, Layout, nullptr);
        PLANA_LOG_ERROR("vkCreateComputePipelines failed for '{}'", Description.DebugName);
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeComputePipelineIndices.empty()) {
        SlotIndex = Impl->FreeComputePipelineIndices.back();
        Impl->FreeComputePipelineIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->ComputePipelines.size());
        Impl->ComputePipelines.emplace_back();
    }

    ComputePipelineSlot& Slot = Impl->ComputePipelines[SlotIndex];
    Slot.Pipeline = Pipeline;
    Slot.Layout = Layout;
    Slot.PushConstantBytes = Description.PushConstantBytes;
    Slot.DebugName = Description.DebugName;
    Slot.Alive = true;
    return ComputePipelineHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyComputePipeline(ComputePipelineHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->ComputePipelines.size()) {
        return;
    }
    ComputePipelineSlot& Slot = Impl->ComputePipelines[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Pipeline;
    Entry.Pipeline = Slot.Pipeline;
    Entry.PipelineLayout = Slot.Layout;

    Slot.Pipeline = VK_NULL_HANDLE;
    Slot.Layout = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeComputePipelineIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

}  // namespace plana::rhi
