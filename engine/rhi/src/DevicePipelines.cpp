#include <array>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"
#include "plana/core/JobPool.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::rhi {

namespace {

constexpr u32 GuaranteedPushConstantBytes = 128u;

[[nodiscard]] VkPipelineLayout CreateBindlessPipelineLayout(
    const DeviceImplState& State,
    VkShaderStageFlags Stages,
    u32 PushConstantBytes
) {
    PLANA_ASSERT(
        PushConstantBytes <= GuaranteedPushConstantBytes,
        "{} bytes of push constants; Vulkan guarantees only {}",
        PushConstantBytes,
        GuaranteedPushConstantBytes
    );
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
    }
    return BlendAttachment;
}

[[nodiscard]] VkPipelineShaderStageCreateInfo MakeShaderStage(const ShaderObject& Shader) {
    const std::array<VkShaderStageFlagBits, 3> NativeStages = {
        VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        VK_SHADER_STAGE_COMPUTE_BIT,
    };
    return VkPipelineShaderStageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = NativeStages[static_cast<usize>(Shader.Stage)],
        .module = Shader.Module,
        .pName = Shader.EntryPoint.c_str(),
    };
}

// The Vulkan create info points at these arrays, so they live until the pipeline is made.
struct GraphicsPipelineArrays {
    std::vector<VkPipelineShaderStageCreateInfo> Stages;
    std::vector<VkSpecializationMapEntry> FragmentConstantEntries;
    VkVertexInputBindingDescription VertexBinding{};
    std::vector<VkVertexInputAttributeDescription> VertexAttributes;
    std::vector<VkFormat> ColorFormats;
    std::vector<VkPipelineColorBlendAttachmentState> BlendAttachments;
};

[[nodiscard]] GraphicsPipelineArrays MakePipelineArrays(
    const GraphicsPipelineDescription& Description,
    const ShaderObject& VertexShader,
    const ShaderObject* FragmentShader
) {
    GraphicsPipelineArrays Arrays;
    Arrays.Stages.push_back(MakeShaderStage(VertexShader));
    if (FragmentShader != nullptr) {
        Arrays.Stages.push_back(MakeShaderStage(*FragmentShader));
        for (u32 Id = 0; Id < Description.FragmentConstants.size(); ++Id) {
            Arrays.FragmentConstantEntries.push_back(
                VkSpecializationMapEntry{
                    .constantID = Id,
                    .offset = Id * static_cast<u32>(sizeof(u32)),
                    .size = sizeof(u32),
                }
            );
        }
    }
    Arrays.VertexBinding = {
        .binding = 0,
        .stride = Description.VertexStrideBytes,
        .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    for (const VertexAttribute& Attribute : Description.VertexAttributes) {
        Arrays.VertexAttributes.push_back(
            VkVertexInputAttributeDescription{
                .location = Attribute.Location,
                .binding = 0,
                .format = ToVkFormat(Attribute.AttributeFormat),
                .offset = Attribute.OffsetBytes,
            }
        );
    }
    for (Format ColorFormat : Description.ColorAttachmentFormats) {
        Arrays.ColorFormats.push_back(ToVkFormat(ColorFormat));
        Arrays.BlendAttachments.push_back(MakeBlendAttachment(Description));
        if (FragmentShader == nullptr) {
            Arrays.BlendAttachments.back().colorWriteMask = 0u;
        }
    }
    return Arrays;
}

[[nodiscard]] VkPipeline CreateNativeGraphicsPipeline(
    const DeviceImplState& State,
    const GraphicsPipelineDescription& Description,
    GraphicsPipelineArrays Arrays,
    VkPipelineLayout Layout
) {
    const VkSpecializationInfo FragmentConstants{
        .mapEntryCount = static_cast<u32>(Arrays.FragmentConstantEntries.size()),
        .pMapEntries = Arrays.FragmentConstantEntries.data(),
        .dataSize = Description.FragmentConstants.size() * sizeof(u32),
        .pData = Description.FragmentConstants.data(),
    };
    if (!Arrays.FragmentConstantEntries.empty()) {
        Arrays.Stages.back().pSpecializationInfo = &FragmentConstants;
    }
    const bool ReadsVertexBuffer = !Arrays.VertexAttributes.empty() && Description.VertexStrideBytes > 0;
    const VkPipelineVertexInputStateCreateInfo VertexInput{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = ReadsVertexBuffer ? 1u : 0u,
        .pVertexBindingDescriptions = &Arrays.VertexBinding,
        .vertexAttributeDescriptionCount = ReadsVertexBuffer ? static_cast<u32>(Arrays.VertexAttributes.size()) : 0u,
        .pVertexAttributeDescriptions = Arrays.VertexAttributes.data(),
    };
    const VkPipelineInputAssemblyStateCreateInfo InputAssembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = ToVkTopology(Description.Topology),
    };
    const VkPipelineViewportStateCreateInfo ViewportState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo Raster =
        MakeRasterizationState(Description, State.Properties.SupportsDepthClamp);
    const VkPipelineMultisampleStateCreateInfo Multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineDepthStencilStateCreateInfo DepthStencil = MakeDepthStencilState(Description);
    const VkPipelineColorBlendStateCreateInfo ColorBlend{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = static_cast<u32>(Arrays.BlendAttachments.size()),
        .pAttachments = Arrays.BlendAttachments.data(),
    };
    const std::array<VkDynamicState, 2> DynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    const VkPipelineDynamicStateCreateInfo DynamicInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = static_cast<u32>(DynamicStates.size()),
        .pDynamicStates = DynamicStates.data(),
    };
    const VkFormat DepthFormat = ToVkFormat(Description.DepthAttachmentFormat);
    const VkPipelineRenderingCreateInfo AttachmentFormats{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = static_cast<u32>(Arrays.ColorFormats.size()),
        .pColorAttachmentFormats = Arrays.ColorFormats.data(),
        .depthAttachmentFormat = DepthFormat,
        .stencilAttachmentFormat =
            HasStencilAspect(Description.DepthAttachmentFormat) ? DepthFormat : VK_FORMAT_UNDEFINED,
    };
    const VkGraphicsPipelineCreateInfo PipelineInfo{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &AttachmentFormats,
        .stageCount = static_cast<u32>(Arrays.Stages.size()),
        .pStages = Arrays.Stages.data(),
        .pVertexInputState = &VertexInput,
        .pInputAssemblyState = &InputAssembly,
        .pViewportState = &ViewportState,
        .pRasterizationState = &Raster,
        .pMultisampleState = &Multisample,
        .pDepthStencilState = &DepthStencil,
        .pColorBlendState = &ColorBlend,
        .pDynamicState = &DynamicInfo,
        .layout = Layout,
    };
    VkPipeline Pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(State.LogicalDevice, State.PipelineCache, 1, &PipelineInfo, nullptr, &Pipeline) !=
        VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return Pipeline;
}

[[nodiscard]] std::optional<PipelineObject> MakeGraphicsPipeline(
    DeviceImplState& State,
    const GraphicsPipelineDescription& Description,
    const std::optional<ShaderObject>& VertexShader,
    const std::optional<ShaderObject>& FragmentShader
) {
    if (Description.Wireframe && !State.Properties.SupportsWireframe) {
        PLANA_LOG_WARN("Pipeline '{}' needs wireframe rasterization (fillModeNonSolid)", Description.DebugName);
        return {};
    }

    if (!VertexShader || (Description.FragmentShader.IsValid() && !FragmentShader)) {
        PLANA_LOG_ERROR("Pipeline '{}' names a shader that does not exist", Description.DebugName);
        return {};
    }

    PipelineObject Pipeline{
        .Layout = CreateBindlessPipelineLayout(
            State,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            Description.PushConstantBytes
        ),
        .PushConstantBytes = Description.PushConstantBytes,
    };
    if (Pipeline.Layout == VK_NULL_HANDLE) {
        PLANA_LOG_ERROR("vkCreatePipelineLayout failed for '{}'", Description.DebugName);
        return {};
    }
    GraphicsPipelineArrays Arrays =
        MakePipelineArrays(Description, *VertexShader, FragmentShader ? &*FragmentShader : nullptr);
    Pipeline.Pipeline = CreateNativeGraphicsPipeline(State, Description, std::move(Arrays), Pipeline.Layout);
    if (Pipeline.Pipeline == VK_NULL_HANDLE) {
        PLANA_LOG_ERROR("vkCreateGraphicsPipelines failed for '{}'", Description.DebugName);
        DestroyObject(State, Pipeline);
        return {};
    }
    SetDebugName(State, VK_OBJECT_TYPE_PIPELINE, Pipeline.Pipeline, Description.DebugName);
    return Pipeline;
}

[[nodiscard]] std::optional<PipelineObject> MakeComputePipeline(
    DeviceImplState& State,
    const ComputePipelineDescription& Description,
    const std::optional<ShaderObject>& ComputeShader
) {
    if (!ComputeShader) {
        PLANA_LOG_ERROR("Pipeline '{}' names a shader that does not exist", Description.DebugName);
        return {};
    }

    PipelineObject Pipeline{
        .Layout = CreateBindlessPipelineLayout(State, VK_SHADER_STAGE_COMPUTE_BIT, Description.PushConstantBytes),
        .PushConstantBytes = Description.PushConstantBytes,
    };
    if (Pipeline.Layout == VK_NULL_HANDLE) {
        PLANA_LOG_ERROR("vkCreatePipelineLayout failed for '{}'", Description.DebugName);
        return {};
    }
    const VkComputePipelineCreateInfo PipelineInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = MakeShaderStage(*ComputeShader),
        .layout = Pipeline.Layout,
    };
    if (vkCreateComputePipelines(
            State.LogicalDevice,
            State.PipelineCache,
            1,
            &PipelineInfo,
            nullptr,
            &Pipeline.Pipeline
        ) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkCreateComputePipelines failed for '{}'", Description.DebugName);
        DestroyObject(State, Pipeline);
        return {};
    }
    SetDebugName(State, VK_OBJECT_TYPE_PIPELINE, Pipeline.Pipeline, Description.DebugName);
    return Pipeline;
}

// The driver trusts what it is given, so a file that was damaged on the disk must not reach it: its last bytes are the
// hash of the others.
[[nodiscard]] std::vector<u8> ReadPipelineCacheFile(const std::filesystem::path& File) {
    // Old shaders and drivers leave entries behind that nothing removes, so a file this large starts over.
    constexpr usize MaxFileBytes = usize{256} * 1024u * 1024u;
    core::Result<std::vector<u8>> Read = platform::ReadFileBytes(File);
    if (!Read) {
        if (Read.error().Code != core::ErrorCode::NotFound) {
            PLANA_LOG_WARN("The GPU pipelines are compiled again: {}", Read.error().Message);
        }
        return {};
    }
    std::vector<u8> Bytes = *std::move(Read);
    if (Bytes.size() < sizeof(u64) || Bytes.size() > MaxFileBytes) {
        return {};
    }
    const usize DataBytes = Bytes.size() - sizeof(u64);
    const std::optional<u64> Hash = core::ReadPod<u64>(std::span(Bytes).subspan(DataBytes));
    Bytes.resize(DataBytes);
    return Hash == core::HashString64(core::AsText(Bytes)) ? Bytes : std::vector<u8>{};
}

void SavePipelineCache(DeviceImplState& State) {
    if (State.Config.PipelineCacheFile.empty()) {
        return;
    }
    const std::scoped_lock Lock(State.PipelineCacheFileMutex);
    usize SizeBytes = 0;
    if (vkGetPipelineCacheData(State.LogicalDevice, State.PipelineCache, &SizeBytes, nullptr) != VK_SUCCESS ||
        SizeBytes == State.SavedPipelineCacheBytes) {
        return;
    }
    std::vector<u8> Bytes(SizeBytes);
    if (vkGetPipelineCacheData(State.LogicalDevice, State.PipelineCache, &SizeBytes, Bytes.data()) != VK_SUCCESS) {
        return;
    }
    Bytes.resize(SizeBytes);
    const u64 Hash = core::HashString64(core::AsText(Bytes));
    const std::span<const u8> HashBytes = core::BytesOf(Hash);
    Bytes.insert(Bytes.end(), HashBytes.begin(), HashBytes.end());
    if (const core::Result<void> Written = platform::WriteFileAtomic(State.Config.PipelineCacheFile, Bytes); !Written) {
        PLANA_LOG_WARN("The next start compiles the GPU pipelines again: {}", Written.error().Message);
    }
    State.SavedPipelineCacheBytes = SizeBytes;
}

}  // namespace

core::Result<void> CreatePipelineCache(DeviceImplState& State) {
    std::vector<u8> Saved;
    if (!State.Config.PipelineCacheFile.empty()) {
        Saved = ReadPipelineCacheFile(State.Config.PipelineCacheFile);
    }
    // The driver ignores what another GPU or driver version wrote.
    const VkPipelineCacheCreateInfo Info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = Saved.size(),
        .pInitialData = Saved.data(),
    };
    if (vkCreatePipelineCache(State.LogicalDevice, &Info, nullptr, &State.PipelineCache) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreatePipelineCache failed");
    }
    State.LoadedPipelineCacheBytes = Saved.size();
    State.SavedPipelineCacheBytes = Saved.size();
    return {};
}

struct PipelineBuild::ImplState {
    struct GraphicsWork {
        GraphicsPipelineDescription Description;
        std::optional<ShaderObject> VertexShader;
        std::optional<ShaderObject> FragmentShader;
        std::optional<PipelineObject> Made;
    };
    struct ComputeWork {
        ComputePipelineDescription Description;
        std::optional<ShaderObject> Shader;
        std::optional<PipelineObject> Made;
    };

    explicit ImplState(DeviceImplState& InDevice)
        : Device(InDevice) {}
    ImplState(const ImplState&) = delete;
    ImplState& operator=(const ImplState&) = delete;

    ~ImplState() {
        Jobs.Shutdown();
        const auto DestroyMade = [this](const auto& Works) {
            for (const auto& Work : Works) {
                if (Work.Made) {
                    DestroyObject(Device, *Work.Made);
                }
            }
        };
        DestroyMade(Graphics);
        DestroyMade(Compute);
    }

    void Start() {
        Jobs.Initialize();
        Done = Jobs.Dispatch([this] {
            const u32 Count = static_cast<u32>(Graphics.size() + Compute.size());
            Jobs.ParallelFor(Count, 1, [this](u32 Index) {
                if (Index < Graphics.size()) {
                    GraphicsWork& Work = Graphics[Index];
                    Work.Made = MakeGraphicsPipeline(Device, Work.Description, Work.VertexShader, Work.FragmentShader);
                } else {
                    ComputeWork& Work = Compute[Index - Graphics.size()];
                    Work.Made = MakeComputePipeline(Device, Work.Description, Work.Shader);
                }
            });
            SavePipelineCache(Device);
        });
    }

    DeviceImplState& Device;
    std::vector<GraphicsWork> Graphics;
    std::vector<ComputeWork> Compute;
    core::JobPool Jobs;
    core::JobHandle Done;
};

PipelineBuild::PipelineBuild(std::unique_ptr<ImplState> InImpl)
    : Impl(std::move(InImpl)) {}

PipelineBuild::~PipelineBuild() = default;
PipelineBuild::PipelineBuild(PipelineBuild&&) noexcept = default;
PipelineBuild& PipelineBuild::operator=(PipelineBuild&&) noexcept = default;

bool PipelineBuild::IsDone() const noexcept {
    return Impl->Done.IsComplete();
}

PipelineBuild Device::StartPipelines(
    std::span<const GraphicsPipelineDescription> Graphics,
    std::span<const ComputePipelineDescription> Compute
) {
    auto Build = std::make_unique<PipelineBuild::ImplState>(*Impl);
    // The threads get copies: this thread goes on adding shaders to the table.
    const auto CopyShader = [this](ShaderHandle Handle) -> std::optional<ShaderObject> {
        const ShaderObject* const Shader = Impl->Shaders.Find(Handle);
        return Shader != nullptr ? std::optional(*Shader) : std::nullopt;
    };
    for (const GraphicsPipelineDescription& Description : Graphics) {
        Build->Graphics.push_back({
            .Description = Description,
            .VertexShader = CopyShader(Description.VertexShader),
            .FragmentShader = CopyShader(Description.FragmentShader),
        });
    }
    for (const ComputePipelineDescription& Description : Compute) {
        Build->Compute.push_back({.Description = Description, .Shader = CopyShader(Description.ComputeShader)});
    }
    if (IsInitialized() && !(Graphics.empty() && Compute.empty())) {
        Build->Start();
    }
    return PipelineBuild(std::move(Build));
}

PipelineHandles Device::FinishPipelines(PipelineBuild Build) {
    PipelineBuild::ImplState& Finished = *Build.Impl;
    Finished.Jobs.Wait(Finished.Done);
    const auto Keep = [](auto& Works, auto& Table) {
        std::vector<decltype(Table.Add({}))> Handles;
        Handles.reserve(Works.size());
        for (auto& Work : Works) {
            const std::optional<PipelineObject> Made = std::exchange(Work.Made, std::nullopt);
            Handles.push_back(Made ? Table.Add(*Made) : decltype(Table.Add({})){});
        }
        return Handles;
    };
    return {
        .Graphics = Keep(Finished.Graphics, Impl->GraphicsPipelines),
        .Compute = Keep(Finished.Compute, Impl->ComputePipelines),
    };
}

void Device::DestroyGraphicsPipeline(GraphicsPipelineHandle Handle) {
    if (std::optional<PipelineObject> Pipeline = Impl->GraphicsPipelines.Take(Handle)) {
        Retire(*Impl, *Pipeline);
    }
}

void Device::DestroyComputePipeline(ComputePipelineHandle Handle) {
    if (std::optional<PipelineObject> Pipeline = Impl->ComputePipelines.Take(Handle)) {
        Retire(*Impl, *Pipeline);
    }
}

}  // namespace plana::rhi
