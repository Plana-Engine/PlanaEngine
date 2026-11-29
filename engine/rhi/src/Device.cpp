#include "plana/rhi/Device.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/platform/Platform.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif

namespace plana::rhi {

VkFormat ToVkFormat(Format Fmt) noexcept {
    switch (Fmt) {
        case Format::RGBA8Unorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8Srgb:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case Format::BGRA8Unorm:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case Format::BGRA8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case Format::R32Float:
            return VK_FORMAT_R32_SFLOAT;
        case Format::RG32Float:
            return VK_FORMAT_R32G32_SFLOAT;
        case Format::RGB32Float:
            return VK_FORMAT_R32G32B32_SFLOAT;
        case Format::RGBA32Float:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case Format::D32Float:
            return VK_FORMAT_D32_SFLOAT;
        case Format::Undefined:
        default:
            return VK_FORMAT_UNDEFINED;
    }
}

Format FromVkFormat(VkFormat Fmt) noexcept {
    switch (Fmt) {
        case VK_FORMAT_R8G8B8A8_UNORM:
            return Format::RGBA8Unorm;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return Format::RGBA8Srgb;
        case VK_FORMAT_B8G8R8A8_UNORM:
            return Format::BGRA8Unorm;
        case VK_FORMAT_B8G8R8A8_SRGB:
            return Format::BGRA8Srgb;
        case VK_FORMAT_R32_SFLOAT:
            return Format::R32Float;
        case VK_FORMAT_R32G32_SFLOAT:
            return Format::RG32Float;
        case VK_FORMAT_R32G32B32_SFLOAT:
            return Format::RGB32Float;
        case VK_FORMAT_R32G32B32A32_SFLOAT:
            return Format::RGBA32Float;
        case VK_FORMAT_D32_SFLOAT:
            return Format::D32Float;
        default:
            return Format::Undefined;
    }
}

const char* ResourceStateToString(ResourceState State) noexcept {
    switch (State) {
        case ResourceState::Undefined:
            return "Undefined";
        case ResourceState::TransferSrc:
            return "TransferSrc";
        case ResourceState::TransferDst:
            return "TransferDst";
        case ResourceState::VertexAndIndexBuffer:
            return "VertexAndIndexBuffer";
        case ResourceState::ShaderRead:
            return "ShaderRead";
        case ResourceState::StorageReadWrite:
            return "StorageReadWrite";
        case ResourceState::ColorAttachment:
            return "ColorAttachment";
        case ResourceState::DepthAttachmentWrite:
            return "DepthAttachmentWrite";
        case ResourceState::DepthAttachmentRead:
            return "DepthAttachmentRead";
        case ResourceState::Present:
            return "Present";
        default:
            return "Unknown";
    }
}

const char* FormatToString(Format Fmt) noexcept {
    switch (Fmt) {
        case Format::RGBA8Unorm:
            return "RGBA8Unorm";
        case Format::RGBA8Srgb:
            return "RGBA8Srgb";
        case Format::BGRA8Unorm:
            return "BGRA8Unorm";
        case Format::BGRA8Srgb:
            return "BGRA8Srgb";
        case Format::R32Float:
            return "R32Float";
        case Format::RG32Float:
            return "RG32Float";
        case Format::RGB32Float:
            return "RGB32Float";
        case Format::RGBA32Float:
            return "RGBA32Float";
        case Format::D32Float:
            return "D32Float";
        case Format::Undefined:
        default:
            return "Undefined";
    }
}

SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth, bool IsSourceBarrier) noexcept {
    switch (State) {
        case ResourceState::Undefined:
            return SyncAccessInfo{
                .StageMask = IsSourceBarrier ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT
                                             : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        case ResourceState::TransferSrc:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .AccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            };
        case ResourceState::TransferDst:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .AccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            };
        case ResourceState::VertexAndIndexBuffer:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                .AccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        case ResourceState::ShaderRead:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                .ImageLayout = IsDepth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                                       : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
        case ResourceState::StorageReadWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask =
                    VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_GENERAL,
            };
        case ResourceState::ColorAttachment:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .AccessMask =
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentRead:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
            };
        case ResourceState::Present:
            return SyncAccessInfo{
                .StageMask = IsSourceBarrier ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT
                                             : VK_PIPELINE_STAGE_2_NONE,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            };
        default:
            return SyncAccessInfo{};
    }
}

namespace {

constexpr const char* ValidationLayerName = "VK_LAYER_KHRONOS_validation";

void SetEnvVar(const char* Name, const std::string& Value) {
#if defined(_WIN32)
    (void)_putenv_s(Name, Value.c_str());
#else
    (void)setenv(Name, Value.c_str(), 1);
#endif
}

std::string GetEnvVar(const char* Name) {
#if defined(_WIN32)
    char* Buffer = nullptr;
    usize Len = 0;
    if (_dupenv_s(&Buffer, &Len, Name) == 0 && Buffer != nullptr) {
        std::string Result(Buffer);
        std::free(Buffer);
        return Result;
    }
    return {};
#else
    const char* Val = std::getenv(Name);
    return Val != nullptr ? std::string(Val) : std::string{};
#endif
}

void ConfigureValidationLayerSearchPath() {
    std::vector<std::filesystem::path> CandidateDirs;
#if defined(PLANA_VCPKG_VALIDATION_LAYER_DIR)
    CandidateDirs.emplace_back(PLANA_VCPKG_VALIDATION_LAYER_DIR);
#endif
    std::error_code Ec;
    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    if (!Ec) {
        CandidateDirs.push_back(Cwd);
        CandidateDirs.push_back(Cwd / "bin");
    }

#if defined(_WIN32)
    constexpr char PathSep = ';';
#else
    constexpr char PathSep = ':';
#endif

    std::string CurrentLayerPath = GetEnvVar("VK_ADD_LAYER_PATH");
    bool Modified = false;

    for (const std::filesystem::path& Dir : CandidateDirs) {
        if (Dir.empty()) {
            continue;
        }
        const std::filesystem::path Manifest = Dir / "VkLayer_khronos_validation.json";
        if (std::filesystem::exists(Manifest, Ec) && !Ec) {
            const std::string DirStr = Dir.string();
            if (CurrentLayerPath.find(DirStr) == std::string::npos) {
                if (!CurrentLayerPath.empty()) {
                    CurrentLayerPath.push_back(PathSep);
                }
                CurrentLayerPath.append(DirStr);
                Modified = true;
            }
        }
    }

    if (Modified) {
        SetEnvVar("VK_ADD_LAYER_PATH", CurrentLayerPath);
    }
}

bool HasLayer(const std::vector<VkLayerProperties>& Layers, const char* Name) {
    return std::ranges::any_of(Layers, [Name](const VkLayerProperties& Prop) {
        return std::strcmp(Prop.layerName, Name) == 0;
    });
}

bool HasExtension(const std::vector<VkExtensionProperties>& Extensions, const char* Name) {
    return std::ranges::any_of(Extensions, [Name](const VkExtensionProperties& Prop) {
        return std::strcmp(Prop.extensionName, Name) == 0;
    });
}

VkCompareOp ToVkCompareOp(CompareOp Op) noexcept {
    switch (Op) {
        case CompareOp::Never:
            return VK_COMPARE_OP_NEVER;
        case CompareOp::Less:
            return VK_COMPARE_OP_LESS;
        case CompareOp::LessOrEqual:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case CompareOp::Equal:
            return VK_COMPARE_OP_EQUAL;
        case CompareOp::Greater:
            return VK_COMPARE_OP_GREATER;
        case CompareOp::GreaterOrEqual:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case CompareOp::Always:
        default:
            return VK_COMPARE_OP_ALWAYS;
    }
}

VkCullModeFlags ToVkCullMode(CullMode Mode) noexcept {
    switch (Mode) {
        case CullMode::None:
            return VK_CULL_MODE_NONE;
        case CullMode::Front:
            return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back:
        default:
            return VK_CULL_MODE_BACK_BIT;
    }
}

VkPrimitiveTopology ToVkTopology(PrimitiveTopology Topo) noexcept {
    switch (Topo) {
        case PrimitiveTopology::LineList:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::TriangleList:
        default:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkBufferUsageFlags ToVkBufferUsage(BufferUsage Usage) noexcept {
    VkBufferUsageFlags Flags = 0;
    if (HasBufferUsage(Usage, BufferUsage::Vertex)) {
        Flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Index)) {
        Flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Uniform)) {
        Flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Storage)) {
        Flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::StagingSrc)) {
        Flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::StagingDst)) {
        Flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::ShaderDeviceAddress)) {
        Flags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::Indirect)) {
        Flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    return Flags;
}

VkImageUsageFlags ToVkImageUsage(TextureUsage Usage) noexcept {
    VkImageUsageFlags Flags = 0;
    if (HasTextureUsage(Usage, TextureUsage::Sampled)) {
        Flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::Storage)) {
        Flags |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::ColorAttachment)) {
        Flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::DepthStencilAttachment)) {
        Flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::TransferSrc)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::TransferDst)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    return Flags;
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsMessengerCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT Severity, VkDebugUtilsMessageTypeFlagsEXT MessageType,
    const VkDebugUtilsMessengerCallbackDataEXT* CallbackData, void* UserData) {
    if ((MessageType == VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) &&
        ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) == 0) &&
        CallbackData->pMessageIdName != nullptr &&
        std::strcmp(CallbackData->pMessageIdName, "Loader Message") == 0) {
        return VK_FALSE;
    }
    if (UserData == nullptr || CallbackData == nullptr || CallbackData->pMessage == nullptr) {
        return VK_FALSE;
    }

    auto* State = static_cast<DeviceImplState*>(UserData);
    const std::string Msg(CallbackData->pMessage);

    {
        std::scoped_lock Lock(State->ValidationMutex);
        if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
            ++State->Validation.ErrorCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[ERROR] " + Msg);
            }
        } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
            ++State->Validation.WarningCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[WARN] " + Msg);
            }
        } else {
            ++State->Validation.InfoCount;
        }
    }

    if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        PLANA_LOG_ERROR("VulkanValidation", "{}", Msg);
    } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        PLANA_LOG_WARN("VulkanValidation", "{}", Msg);
    }
    return VK_FALSE;
}

bool DestroySwapchainResources(DeviceImplState& State) {
    if (State.LogicalDevice == VK_NULL_HANDLE) {
        return true;
    }
    for (VkSemaphore Sem : State.SwapchainRenderFinishedSemaphores) {
        if (Sem != VK_NULL_HANDLE) {
            vkDestroySemaphore(State.LogicalDevice, Sem, nullptr);
        }
    }
    State.SwapchainRenderFinishedSemaphores.clear();

    for (VkImageView View : State.SwapchainViews) {
        if (View != VK_NULL_HANDLE) {
            vkDestroyImageView(State.LogicalDevice, View, nullptr);
        }
    }
    State.SwapchainViews.clear();
    State.SwapchainImages.clear();
    State.SwapchainImageInitialized.clear();

    if (State.Swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(State.LogicalDevice, State.Swapchain, nullptr);
        State.Swapchain = VK_NULL_HANDLE;
    }
    return true;
}

bool CreateOrRecreateSwapchain(DeviceImplState& State, u32 RequestedWidth, u32 RequestedHeight) {
    if (State.Surface == VK_NULL_HANDLE || State.LogicalDevice == VK_NULL_HANDLE) {
        return false;
    }

    VkSurfaceCapabilitiesKHR Caps{
        .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
    };
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(State.PhysicalDevice, State.Surface, &Caps) !=
        VK_SUCCESS) {
        return false;
    }

    VkExtent2D Extent = Caps.currentExtent;
    if (Extent.width == 0xFFFFFFFFu || Extent.height == 0xFFFFFFFFu) {
        Extent.width =
            std::clamp(RequestedWidth, Caps.minImageExtent.width, Caps.maxImageExtent.width);
        Extent.height =
            std::clamp(RequestedHeight, Caps.minImageExtent.height, Caps.maxImageExtent.height);
    }

    if (Extent.width == 0 || Extent.height == 0) {
        State.SwapchainWidth = 0;
        State.SwapchainHeight = 0;
        return true;
    }

    u32 FormatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &FormatCount,
                                         nullptr);
    if (FormatCount == 0) {
        return false;
    }
    std::vector<VkSurfaceFormatKHR> SurfaceFormats(FormatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &FormatCount,
                                         SurfaceFormats.data());

    VkSurfaceFormatKHR ChosenFormat = SurfaceFormats[0];
    for (const VkSurfaceFormatKHR& Candidate : SurfaceFormats) {
        if ((Candidate.format == VK_FORMAT_B8G8R8A8_UNORM ||
             Candidate.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            Candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            ChosenFormat = Candidate;
            break;
        }
    }

    u32 PresentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(State.PhysicalDevice, State.Surface,
                                              &PresentModeCount, nullptr);
    std::vector<VkPresentModeKHR> PresentModes(PresentModeCount);
    if (PresentModeCount > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(State.PhysicalDevice, State.Surface,
                                                  &PresentModeCount, PresentModes.data());
    }

    VkPresentModeKHR ChosenPresentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (!State.Config.EnableVSync) {
        for (VkPresentModeKHR Mode : PresentModes) {
            if (Mode == VK_PRESENT_MODE_MAILBOX_KHR || Mode == VK_PRESENT_MODE_IMMEDIATE_KHR) {
                ChosenPresentMode = Mode;
                break;
            }
        }
    }

    u32 DesiredImageCount = std::max<u32>(Caps.minImageCount + 1u, 3u);
    if (Caps.maxImageCount > 0 && DesiredImageCount > Caps.maxImageCount) {
        DesiredImageCount = Caps.maxImageCount;
    }

    VkSwapchainKHR OldSwapchain = State.Swapchain;

    VkSwapchainCreateInfoKHR CreateInfo{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = State.Surface,
        .minImageCount = DesiredImageCount,
        .imageFormat = ChosenFormat.format,
        .imageColorSpace = ChosenFormat.colorSpace,
        .imageExtent = Extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = Caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = ChosenPresentMode,
        .clipped = VK_TRUE,
        .oldSwapchain = OldSwapchain,
    };

    VkSwapchainKHR NewSwapchain = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(State.LogicalDevice, &CreateInfo, nullptr, &NewSwapchain) !=
        VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateSwapchainKHR failed");
        return false;
    }

    State.Swapchain = VK_NULL_HANDLE;
    if (OldSwapchain != VK_NULL_HANDLE) {
        for (VkSemaphore Sem : State.SwapchainRenderFinishedSemaphores) {
            if (Sem != VK_NULL_HANDLE) {
                vkDestroySemaphore(State.LogicalDevice, Sem, nullptr);
            }
        }
        State.SwapchainRenderFinishedSemaphores.clear();
        for (VkImageView View : State.SwapchainViews) {
            if (View != VK_NULL_HANDLE) {
                vkDestroyImageView(State.LogicalDevice, View, nullptr);
            }
        }
        State.SwapchainViews.clear();
        vkDestroySwapchainKHR(State.LogicalDevice, OldSwapchain, nullptr);
    }

    State.Swapchain = NewSwapchain;
    State.SwapchainVkFormat = ChosenFormat.format;
    State.SwapchainRhiFormat = FromVkFormat(ChosenFormat.format);
    State.SwapchainWidth = Extent.width;
    State.SwapchainHeight = Extent.height;

    u32 ImageCount = 0;
    vkGetSwapchainImagesKHR(State.LogicalDevice, State.Swapchain, &ImageCount, nullptr);
    State.SwapchainImages.resize(ImageCount);
    vkGetSwapchainImagesKHR(State.LogicalDevice, State.Swapchain, &ImageCount,
                            State.SwapchainImages.data());

    State.SwapchainViews.resize(ImageCount, VK_NULL_HANDLE);
    State.SwapchainRenderFinishedSemaphores.resize(ImageCount, VK_NULL_HANDLE);
    State.SwapchainImageInitialized.assign(ImageCount, false);

    for (u32 Idx = 0; Idx < ImageCount; ++Idx) {
        VkImageViewCreateInfo ViewInfo{};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = State.SwapchainImages[Idx];
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = State.SwapchainVkFormat;
        ViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ViewInfo.subresourceRange.baseMipLevel = 0;
        ViewInfo.subresourceRange.levelCount = 1;
        ViewInfo.subresourceRange.baseArrayLayer = 0;
        ViewInfo.subresourceRange.layerCount = 1;
        if (vkCreateImageView(State.LogicalDevice, &ViewInfo, nullptr,
                              &State.SwapchainViews[Idx]) != VK_SUCCESS) {
            return false;
        }

        VkSemaphoreCreateInfo SemInfo{};
        SemInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(State.LogicalDevice, &SemInfo, nullptr,
                              &State.SwapchainRenderFinishedSemaphores[Idx]) != VK_SUCCESS) {
            return false;
        }
    }

    State.SwapchainNeedsRecreate = false;
    return true;
}

void HarvestFrameTimestamps(DeviceImplState& State, FrameSyncSlot& Frame) {
    if (!State.Properties.SupportsTimestampQueries || Frame.TimestampPool == VK_NULL_HANDLE ||
        !Frame.TimestampsSubmitted || Frame.TimestampsHarvested || Frame.NextTimestampQuery < 2) {
        return;
    }

    std::vector<u64> Ticks(Frame.NextTimestampQuery, 0);
    const VkResult Res =
        vkGetQueryPoolResults(State.LogicalDevice, Frame.TimestampPool, 0, Frame.NextTimestampQuery,
                              Ticks.size() * sizeof(u64), Ticks.data(), sizeof(u64),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    Frame.TimestampsHarvested = true;
    if (Res != VK_SUCCESS) {
        return;
    }

    const f64 NanosPerTick = static_cast<f64>(State.Properties.TimestampPeriodNanos);
    const auto ToMillis = [NanosPerTick](u64 StartTick, u64 EndTick) noexcept -> f64 {
        if (EndTick <= StartTick) {
            return 0.0;
        }
        return static_cast<f64>(EndTick - StartTick) * NanosPerTick * 1.0e-6;
    };

    State.LastGpuFrameTimeMs = ToMillis(Ticks[0], Ticks[1]);
    State.LastGpuPassTimings.clear();
    State.LastGpuPassTimings.reserve(Frame.TimestampScopes.size());
    for (const TimestampScopeRecord& Scope : Frame.TimestampScopes) {
        if (Scope.StartQuery < Ticks.size() && Scope.EndQuery < Ticks.size()) {
            State.LastGpuPassTimings.push_back(GpuPassTiming{
                .Name = Scope.Name,
                .DurationMs = ToMillis(Ticks[Scope.StartQuery], Ticks[Scope.EndQuery]),
            });
        }
    }
}

}  // namespace

Device::Device() : Impl(std::make_unique<ImplState>()) {}

Device::~Device() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][RHI] Exception during destructor Shutdown\n", stderr);
    }
}

bool Device::Initialize(const DeviceConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->Properties = DeviceProperties{};
    ResetValidationStats();

    if (Config.EnableValidation) {
        ConfigureValidationLayerSearchPath();
    }

    if (volkInitialize() != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "volkInitialize failed (no Vulkan loader found on system)");
        return false;
    }

    u32 LayerCount = 0;
    vkEnumerateInstanceLayerProperties(&LayerCount, nullptr);
    std::vector<VkLayerProperties> AvailableLayers(LayerCount);
    if (LayerCount > 0) {
        vkEnumerateInstanceLayerProperties(&LayerCount, AvailableLayers.data());
    }

    u32 ExtCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ExtCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExts(ExtCount);
    if (ExtCount > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &ExtCount, AvailableExts.data());
    }

    std::vector<const char*> EnabledLayers;
    std::vector<const char*> EnabledInstanceExts;
    bool HasDebugUtils = HasExtension(AvailableExts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    if (Config.EnableValidation && HasLayer(AvailableLayers, ValidationLayerName)) {
        EnabledLayers.push_back(ValidationLayerName);
        Impl->ValidationEnabled = true;

        if (!HasDebugUtils) {
            u32 ValExtCount = 0;
            vkEnumerateInstanceExtensionProperties(ValidationLayerName, &ValExtCount, nullptr);
            std::vector<VkExtensionProperties> ValExts(ValExtCount);
            if (ValExtCount > 0) {
                vkEnumerateInstanceExtensionProperties(ValidationLayerName, &ValExtCount,
                                                       ValExts.data());
            }
            HasDebugUtils = HasExtension(ValExts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    } else if (Config.EnableValidation) {
        PLANA_LOG_WARN("RHI", "VK_LAYER_KHRONOS_validation requested but not found by loader");
    }

    if (Impl->ValidationEnabled && HasDebugUtils) {
        EnabledInstanceExts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    if (Config.EnableSwapchain) {
#if defined(PLANA_HEADLESS_ONLY)
        PLANA_LOG_ERROR("RHI", "EnableSwapchain=true is unsupported when PLANA_HEADLESS_ONLY=ON");
        return false;
#else
        if (Config.TargetPlatform == nullptr ||
            Config.TargetPlatform->GetNativeWindowHandle() == nullptr) {
            PLANA_LOG_ERROR("RHI", "EnableSwapchain=true requires an initialized SDL3 window");
            return false;
        }
        Uint32 SdlExtCount = 0;
        const char* const* SdlExts = SDL_Vulkan_GetInstanceExtensions(&SdlExtCount);
        if (SdlExts == nullptr || SdlExtCount == 0) {
            PLANA_LOG_ERROR("RHI", "SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError());
            return false;
        }
        for (Uint32 Idx = 0; Idx < SdlExtCount; ++Idx) {
            EnabledInstanceExts.push_back(SdlExts[Idx]);
        }
#endif
    }

    VkApplicationInfo AppInfo{};
    AppInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    AppInfo.pApplicationName = Config.ApplicationName.c_str();
    AppInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.pEngineName = "PlanaEngine";
    AppInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT DebugCreateInfo{};
    DebugCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    DebugCreateInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                      VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    DebugCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    DebugCreateInfo.pfnUserCallback = DebugUtilsMessengerCallback;
    DebugCreateInfo.pUserData = Impl.get();

    VkInstanceCreateInfo InstanceInfo{};
    InstanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    InstanceInfo.pApplicationInfo = &AppInfo;
    InstanceInfo.enabledLayerCount = static_cast<u32>(EnabledLayers.size());
    InstanceInfo.ppEnabledLayerNames = EnabledLayers.empty() ? nullptr : EnabledLayers.data();
    InstanceInfo.enabledExtensionCount = static_cast<u32>(EnabledInstanceExts.size());
    InstanceInfo.ppEnabledExtensionNames =
        EnabledInstanceExts.empty() ? nullptr : EnabledInstanceExts.data();
    if (Impl->ValidationEnabled && HasDebugUtils) {
        InstanceInfo.pNext = &DebugCreateInfo;
    }

    if (vkCreateInstance(&InstanceInfo, nullptr, &Impl->Instance) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateInstance (Vulkan 1.3) failed");
        return false;
    }
    volkLoadInstance(Impl->Instance);

    if (Impl->ValidationEnabled && HasDebugUtils && vkCreateDebugUtilsMessengerEXT != nullptr) {
        (void)vkCreateDebugUtilsMessengerEXT(Impl->Instance, &DebugCreateInfo, nullptr,
                                             &Impl->DebugMessenger);
    }

    if (Config.EnableSwapchain) {
#if !defined(PLANA_HEADLESS_ONLY)
        auto* Window = static_cast<SDL_Window*>(Config.TargetPlatform->GetNativeWindowHandle());
        if (!SDL_Vulkan_CreateSurface(Window, Impl->Instance, nullptr, &Impl->Surface)) {
            PLANA_LOG_ERROR("RHI", "SDL_Vulkan_CreateSurface failed: {}", SDL_GetError());
            Shutdown();
            return false;
        }
#endif
    }

    u32 PhysicalCount = 0;
    vkEnumeratePhysicalDevices(Impl->Instance, &PhysicalCount, nullptr);
    if (PhysicalCount == 0) {
        PLANA_LOG_ERROR("RHI", "No Vulkan physical devices detected");
        Shutdown();
        return false;
    }
    std::vector<VkPhysicalDevice> PhysicalDevices(PhysicalCount);
    vkEnumeratePhysicalDevices(Impl->Instance, &PhysicalCount, PhysicalDevices.data());

    i32 BestScore = -1;
    u32 BestQueueFamily = 0;

    for (VkPhysicalDevice Candidate : PhysicalDevices) {
        VkPhysicalDeviceVulkan13Features Feat13{};
        Feat13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceVulkan12Features Feat12{};
        Feat12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        Feat12.pNext = &Feat13;
        VkPhysicalDeviceFeatures2 Feat2{};
        Feat2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        Feat2.pNext = &Feat12;
        vkGetPhysicalDeviceFeatures2(Candidate, &Feat2);

        VkPhysicalDeviceProperties Props{};
        vkGetPhysicalDeviceProperties(Candidate, &Props);

        if (Props.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        if (Feat13.dynamicRendering == VK_FALSE || Feat13.synchronization2 == VK_FALSE ||
            Feat12.timelineSemaphore == VK_FALSE || Feat12.descriptorIndexing == VK_FALSE ||
            Feat12.bufferDeviceAddress == VK_FALSE) {
            continue;
        }

        if (Config.EnableSwapchain) {
            u32 DevExtCount = 0;
            vkEnumerateDeviceExtensionProperties(Candidate, nullptr, &DevExtCount, nullptr);
            std::vector<VkExtensionProperties> DevExts(DevExtCount);
            if (DevExtCount > 0) {
                vkEnumerateDeviceExtensionProperties(Candidate, nullptr, &DevExtCount,
                                                     DevExts.data());
            }
            if (!HasExtension(DevExts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
                continue;
            }
        }

        u32 QueueFamilyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, nullptr);
        std::vector<VkQueueFamilyProperties> QueueProps(QueueFamilyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, QueueProps.data());

        bool FoundQueue = false;
        u32 CandidateQueueFamily = 0;
        for (u32 QIdx = 0; QIdx < QueueFamilyCount; ++QIdx) {
            const VkQueueFlags RequiredFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((QueueProps[QIdx].queueFlags & RequiredFlags) != RequiredFlags) {
                continue;
            }
            if (Config.EnableSwapchain) {
                VkBool32 SupportsPresent = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(Candidate, QIdx, Impl->Surface,
                                                     &SupportsPresent);
                if (SupportsPresent == VK_FALSE) {
                    continue;
                }
            }
            CandidateQueueFamily = QIdx;
            FoundQueue = true;
            break;
        }

        if (!FoundQueue) {
            continue;
        }

        i32 Score = 100;
        if (Config.PreferSoftwareAdapter && Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            Score += 10000;
        } else if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            Score += 1000;
        } else if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            Score += 500;
        }

        if (Score > BestScore) {
            BestScore = Score;
            Impl->PhysicalDevice = Candidate;
            BestQueueFamily = CandidateQueueFamily;
        }
    }

    if (Impl->PhysicalDevice == VK_NULL_HANDLE) {
        PLANA_LOG_ERROR("RHI", "No Vulkan 1.3 capable physical device found");
        Shutdown();
        return false;
    }

    Impl->GraphicsQueueFamily = BestQueueFamily;

    VkPhysicalDeviceVulkan12Properties Props12{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
        .driverID = VK_DRIVER_ID_NVIDIA_PROPRIETARY,
    };
    VkPhysicalDeviceProperties2 Props2{};
    Props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    Props2.pNext = &Props12;
    vkGetPhysicalDeviceProperties2(Impl->PhysicalDevice, &Props2);

    const VkPhysicalDeviceProperties& RawProps = Props2.properties;
    Impl->Properties.DeviceName = RawProps.deviceName;
    Impl->Properties.VendorId = RawProps.vendorID;
    Impl->Properties.DeviceId = RawProps.deviceID;
    Impl->Properties.ApiVersionMajor = VK_API_VERSION_MAJOR(RawProps.apiVersion);
    Impl->Properties.ApiVersionMinor = VK_API_VERSION_MINOR(RawProps.apiVersion);
    Impl->Properties.ApiVersionPatch = VK_API_VERSION_PATCH(RawProps.apiVersion);
    Impl->Properties.IsDiscreteGpu = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    Impl->Properties.IsSoftwareRasterizer = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    Impl->Properties.SupportsDynamicRendering = true;
    Impl->Properties.SupportsSynchronization2 = true;
    Impl->Properties.SupportsBindless = true;
    Impl->Properties.SupportsBufferDeviceAddress = true;
    Impl->Properties.TimestampPeriodNanos = RawProps.limits.timestampPeriod;

    u32 FinalQueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> FinalQueueProps(FinalQueueFamilyCount);
    if (FinalQueueFamilyCount > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount,
                                                 FinalQueueProps.data());
    }
    Impl->Properties.SupportsTimestampQueries =
        (Impl->GraphicsQueueFamily < FinalQueueProps.size()) &&
        (FinalQueueProps[Impl->GraphicsQueueFamily].timestampValidBits > 0) &&
        (RawProps.limits.timestampPeriod > 0.0f);

    const f32 QueuePriority = 1.0f;
    VkDeviceQueueCreateInfo QueueInfo{};
    QueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    QueueInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;
    QueueInfo.queueCount = 1;
    QueueInfo.pQueuePriorities = &QueuePriority;

    VkPhysicalDeviceVulkan13Features Enable13{};
    Enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    Enable13.dynamicRendering = VK_TRUE;
    Enable13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features Enable12{};
    Enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Enable12.pNext = &Enable13;
    Enable12.descriptorIndexing = VK_TRUE;
    Enable12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    Enable12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    Enable12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    Enable12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    Enable12.descriptorBindingPartiallyBound = VK_TRUE;
    Enable12.runtimeDescriptorArray = VK_TRUE;
    Enable12.timelineSemaphore = VK_TRUE;
    Enable12.bufferDeviceAddress = VK_TRUE;

    VkPhysicalDeviceFeatures Enable10{};
    VkPhysicalDeviceFeatures Supported10{};
    vkGetPhysicalDeviceFeatures(Impl->PhysicalDevice, &Supported10);
    if (Supported10.fillModeNonSolid == VK_TRUE) {
        Enable10.fillModeNonSolid = VK_TRUE;
    }

    std::vector<const char*> EnabledDeviceExts;
    if (Config.EnableSwapchain) {
        EnabledDeviceExts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkDeviceCreateInfo DeviceInfo{};
    DeviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DeviceInfo.pNext = &Enable12;
    DeviceInfo.queueCreateInfoCount = 1;
    DeviceInfo.pQueueCreateInfos = &QueueInfo;
    DeviceInfo.pEnabledFeatures = &Enable10;
    DeviceInfo.enabledExtensionCount = static_cast<u32>(EnabledDeviceExts.size());
    DeviceInfo.ppEnabledExtensionNames =
        EnabledDeviceExts.empty() ? nullptr : EnabledDeviceExts.data();

    if (vkCreateDevice(Impl->PhysicalDevice, &DeviceInfo, nullptr, &Impl->LogicalDevice) !=
        VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateDevice failed");
        Shutdown();
        return false;
    }
    volkLoadDevice(Impl->LogicalDevice);
    vkGetDeviceQueue(Impl->LogicalDevice, Impl->GraphicsQueueFamily, 0, &Impl->GraphicsQueue);

    // Initialize VMA with Volk dynamic entry points and Buffer Device Address support.
    VmaVulkanFunctions VmaFuncs{};
    VmaFuncs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFuncs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo AllocInfo{};
    AllocInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    AllocInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocInfo.physicalDevice = Impl->PhysicalDevice;
    AllocInfo.device = Impl->LogicalDevice;
    AllocInfo.instance = Impl->Instance;
    AllocInfo.pVulkanFunctions = &VmaFuncs;

    if (vmaCreateAllocator(&AllocInfo, &Impl->Allocator) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vmaCreateAllocator failed");
        Shutdown();
        return false;
    }

    // Immediate command pool + command buffer + fence + timeline semaphore.
    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    PoolInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;

    if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Impl->ImmediatePool) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkCommandBufferAllocateInfo CmdAlloc{};
    CmdAlloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    CmdAlloc.commandPool = Impl->ImmediatePool;
    CmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    CmdAlloc.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(Impl->LogicalDevice, &CmdAlloc, &Impl->ImmediateCmd) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkFenceCreateInfo ImmediateFenceInfo{};
    ImmediateFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(Impl->LogicalDevice, &ImmediateFenceInfo, nullptr, &Impl->ImmediateFence) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkSemaphoreTypeCreateInfo TimelineType{};
    TimelineType.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    TimelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineType.initialValue = 0;

    VkSemaphoreCreateInfo TimelineInfo{};
    TimelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    TimelineInfo.pNext = &TimelineType;
    if (vkCreateSemaphore(Impl->LogicalDevice, &TimelineInfo, nullptr, &Impl->TimelineSemaphore) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    // Per-frame-in-flight pools & sync primitives.
    for (FrameSyncSlot& Frame : Impl->Frames) {
        if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Frame.CommandPool) !=
            VK_SUCCESS) {
            Shutdown();
            return false;
        }
        VkCommandBufferAllocateInfo FrameCmdAlloc = CmdAlloc;
        FrameCmdAlloc.commandPool = Frame.CommandPool;
        if (vkAllocateCommandBuffers(Impl->LogicalDevice, &FrameCmdAlloc, &Frame.CommandBuffer) !=
            VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkFenceCreateInfo SignaledFenceInfo{};
        SignaledFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        SignaledFenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(Impl->LogicalDevice, &SignaledFenceInfo, nullptr, &Frame.InFlightFence) !=
            VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkSemaphoreCreateInfo BinSemInfo{};
        BinSemInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(Impl->LogicalDevice, &BinSemInfo, nullptr,
                              &Frame.ImageAvailableSemaphore) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        if (Impl->Properties.SupportsTimestampQueries) {
            VkQueryPoolCreateInfo QueryInfo{};
            QueryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            QueryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            QueryInfo.queryCount = FrameSyncSlot::MaxTimestampQueries;
            if (vkCreateQueryPool(Impl->LogicalDevice, &QueryInfo, nullptr, &Frame.TimestampPool) !=
                VK_SUCCESS) {
                Frame.TimestampPool = VK_NULL_HANDLE;
                Impl->Properties.SupportsTimestampQueries = false;
            }
        }
    }

    // Global Bindless Descriptor Set (Set 0: Binding 0 = CombinedImageSampler[], Binding 1 =
    // StorageBuffer[]).
    const u32 MaxSafeSamplers =
        std::max<u32>(16u, Props12.maxPerStageDescriptorUpdateAfterBindSamplers / 2u);
    const u32 MaxSafeBuffers =
        std::max<u32>(16u, Props12.maxPerStageDescriptorUpdateAfterBindStorageBuffers / 2u);
    Impl->MaxBindlessTextures = std::min<u32>(1024u, MaxSafeSamplers);
    Impl->MaxBindlessBuffers = std::min<u32>(1024u, MaxSafeBuffers);

    std::array<VkDescriptorSetLayoutBinding, 2> BindlessBindings{};
    BindlessBindings[0].binding = 0;
    BindlessBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    BindlessBindings[0].descriptorCount = Impl->MaxBindlessTextures;
    BindlessBindings[0].stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

    BindlessBindings[1].binding = 1;
    BindlessBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    BindlessBindings[1].descriptorCount = Impl->MaxBindlessBuffers;
    BindlessBindings[1].stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

    const VkDescriptorBindingFlags BindlessFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const std::array<VkDescriptorBindingFlags, 2> BindingFlagsArray = {BindlessFlags,
                                                                       BindlessFlags};

    VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlagsInfo{};
    BindingFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    BindingFlagsInfo.bindingCount = static_cast<u32>(BindingFlagsArray.size());
    BindingFlagsInfo.pBindingFlags = BindingFlagsArray.data();

    VkDescriptorSetLayoutCreateInfo SetLayoutInfo{};
    SetLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    SetLayoutInfo.pNext = &BindingFlagsInfo;
    SetLayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    SetLayoutInfo.bindingCount = static_cast<u32>(BindlessBindings.size());
    SetLayoutInfo.pBindings = BindlessBindings.data();

    if (vkCreateDescriptorSetLayout(Impl->LogicalDevice, &SetLayoutInfo, nullptr,
                                    &Impl->BindlessLayout) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    const std::array<VkDescriptorPoolSize, 2> PoolSizes = {
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = Impl->MaxBindlessTextures,
        },
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = Impl->MaxBindlessBuffers,
        },
    };

    VkDescriptorPoolCreateInfo DescPoolInfo{};
    DescPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    DescPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    DescPoolInfo.maxSets = 1;
    DescPoolInfo.poolSizeCount = static_cast<u32>(PoolSizes.size());
    DescPoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(Impl->LogicalDevice, &DescPoolInfo, nullptr, &Impl->BindlessPool) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkDescriptorSetAllocateInfo DescAlloc{};
    DescAlloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    DescAlloc.descriptorPool = Impl->BindlessPool;
    DescAlloc.descriptorSetCount = 1;
    DescAlloc.pSetLayouts = &Impl->BindlessLayout;

    if (vkAllocateDescriptorSets(Impl->LogicalDevice, &DescAlloc, &Impl->BindlessSet) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    if (Config.EnableSwapchain) {
        const u32 InitW = Config.TargetPlatform->GetWindowWidth();
        const u32 InitH = Config.TargetPlatform->GetWindowHeight();
        if (!CreateOrRecreateSwapchain(*Impl, InitW, InitH)) {
            Shutdown();
            return false;
        }
    }

    Impl->Initialized = true;
    PLANA_LOG_INFO("RHI", "Initialized Vulkan {}.{}.{} on '{}' (validation={}, swapchain={})",
                   Impl->Properties.ApiVersionMajor, Impl->Properties.ApiVersionMinor,
                   Impl->Properties.ApiVersionPatch, Impl->Properties.DeviceName,
                   Impl->ValidationEnabled, Impl->Swapchain != VK_NULL_HANDLE);
    return true;
}

void Device::Shutdown() {
    if (!Impl) {
        return;
    }

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        (void)vkDeviceWaitIdle(Impl->LogicalDevice);
    }

    for (PipelineSlot& Slot : Impl->Pipelines) {
        if (Slot.Alive) {
            if (Slot.Pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(Impl->LogicalDevice, Slot.Pipeline, nullptr);
            }
            if (Slot.Layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(Impl->LogicalDevice, Slot.Layout, nullptr);
            }
            Slot.Alive = false;
        }
    }
    Impl->Pipelines.clear();
    Impl->FreePipelineIndices.clear();

    for (ShaderSlot& Slot : Impl->Shaders) {
        if (Slot.Alive && Slot.Module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(Impl->LogicalDevice, Slot.Module, nullptr);
            Slot.Alive = false;
        }
    }
    Impl->Shaders.clear();
    Impl->FreeShaderIndices.clear();

    for (SamplerSlot& Slot : Impl->Samplers) {
        if (Slot.Alive && Slot.Sampler != VK_NULL_HANDLE) {
            vkDestroySampler(Impl->LogicalDevice, Slot.Sampler, nullptr);
            Slot.Alive = false;
        }
    }
    Impl->Samplers.clear();
    Impl->FreeSamplerIndices.clear();

    for (TextureSlot& Slot : Impl->Textures) {
        if (Slot.Alive) {
            if (Slot.View != VK_NULL_HANDLE) {
                vkDestroyImageView(Impl->LogicalDevice, Slot.View, nullptr);
            }
            if (Slot.Image != VK_NULL_HANDLE && Impl->Allocator != VK_NULL_HANDLE) {
                vmaDestroyImage(Impl->Allocator, Slot.Image, Slot.Allocation);
            }
            Slot.Alive = false;
        }
    }
    Impl->Textures.clear();
    Impl->FreeTextureIndices.clear();

    for (BufferSlot& Slot : Impl->Buffers) {
        if (Slot.Alive && Slot.Buffer != VK_NULL_HANDLE && Impl->Allocator != VK_NULL_HANDLE) {
            vmaDestroyBuffer(Impl->Allocator, Slot.Buffer, Slot.Allocation);
            Slot.Alive = false;
        }
    }
    Impl->Buffers.clear();
    Impl->FreeBufferIndices.clear();

    DestroySwapchainResources(*Impl);

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        if (Impl->BindlessPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(Impl->LogicalDevice, Impl->BindlessPool, nullptr);
            Impl->BindlessPool = VK_NULL_HANDLE;
            Impl->BindlessSet = VK_NULL_HANDLE;
        }
        if (Impl->BindlessLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(Impl->LogicalDevice, Impl->BindlessLayout, nullptr);
            Impl->BindlessLayout = VK_NULL_HANDLE;
        }

        for (FrameSyncSlot& Frame : Impl->Frames) {
            if (Frame.TimestampPool != VK_NULL_HANDLE) {
                vkDestroyQueryPool(Impl->LogicalDevice, Frame.TimestampPool, nullptr);
                Frame.TimestampPool = VK_NULL_HANDLE;
            }
            if (Frame.ImageAvailableSemaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(Impl->LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
                Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
            }
            if (Frame.InFlightFence != VK_NULL_HANDLE) {
                vkDestroyFence(Impl->LogicalDevice, Frame.InFlightFence, nullptr);
                Frame.InFlightFence = VK_NULL_HANDLE;
            }
            if (Frame.CommandPool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(Impl->LogicalDevice, Frame.CommandPool, nullptr);
                Frame.CommandPool = VK_NULL_HANDLE;
                Frame.CommandBuffer = VK_NULL_HANDLE;
            }
        }

        if (Impl->TimelineSemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(Impl->LogicalDevice, Impl->TimelineSemaphore, nullptr);
            Impl->TimelineSemaphore = VK_NULL_HANDLE;
        }
        if (Impl->ImmediateFence != VK_NULL_HANDLE) {
            vkDestroyFence(Impl->LogicalDevice, Impl->ImmediateFence, nullptr);
            Impl->ImmediateFence = VK_NULL_HANDLE;
        }
        if (Impl->ImmediatePool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(Impl->LogicalDevice, Impl->ImmediatePool, nullptr);
            Impl->ImmediatePool = VK_NULL_HANDLE;
            Impl->ImmediateCmd = VK_NULL_HANDLE;
        }
    }

    if (Impl->Allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(Impl->Allocator);
        Impl->Allocator = VK_NULL_HANDLE;
    }

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        vkDestroyDevice(Impl->LogicalDevice, nullptr);
        Impl->LogicalDevice = VK_NULL_HANDLE;
    }

    if (Impl->Surface != VK_NULL_HANDLE && Impl->Instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(Impl->Instance, Impl->Surface, nullptr);
        Impl->Surface = VK_NULL_HANDLE;
    }

    if (Impl->DebugMessenger != VK_NULL_HANDLE && Impl->Instance != VK_NULL_HANDLE &&
        vkDestroyDebugUtilsMessengerEXT != nullptr) {
        vkDestroyDebugUtilsMessengerEXT(Impl->Instance, Impl->DebugMessenger, nullptr);
        Impl->DebugMessenger = VK_NULL_HANDLE;
    }

    if (Impl->Instance != VK_NULL_HANDLE) {
        vkDestroyInstance(Impl->Instance, nullptr);
        Impl->Instance = VK_NULL_HANDLE;
    }

    Impl->PhysicalDevice = VK_NULL_HANDLE;
    Impl->GraphicsQueue = VK_NULL_HANDLE;
    Impl->NextBindlessTextureSlot = 0;
    Impl->NextBindlessBufferSlot = 0;
    Impl->NextTimelineValue = 0;
    Impl->CurrentFrameSlot = 0;
    Impl->FrameActive = false;
    Impl->ValidationEnabled = false;
    Impl->Initialized = false;
}

bool Device::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

bool Device::IsValidationEnabled() const noexcept {
    return Impl && Impl->ValidationEnabled;
}

bool Device::HasSwapchain() const noexcept {
    return Impl && Impl->Swapchain != VK_NULL_HANDLE;
}

const DeviceProperties& Device::GetProperties() const noexcept {
    return Impl->Properties;
}

ValidationStats Device::GetValidationStats() const {
    std::scoped_lock Lock(Impl->ValidationMutex);
    return Impl->Validation;
}

void Device::ResetValidationStats() {
    std::scoped_lock Lock(Impl->ValidationMutex);
    Impl->Validation = ValidationStats{};
}

u32 Device::GetSwapchainWidth() const noexcept {
    return Impl ? Impl->SwapchainWidth : 0u;
}

u32 Device::GetSwapchainHeight() const noexcept {
    return Impl ? Impl->SwapchainHeight : 0u;
}

Format Device::GetSwapchainFormat() const noexcept {
    return Impl ? Impl->SwapchainRhiFormat : Format::Undefined;
}

bool Device::ResizeSwapchain(u32 Width, u32 Height) {
    if (!IsInitialized() || Impl->Surface == VK_NULL_HANDLE) {
        return false;
    }
    WaitIdle();
    return CreateOrRecreateSwapchain(*Impl, Width, Height);
}

BufferHandle Device::CreateBuffer(const BufferDesc& Desc) {
    if (!IsInitialized() || Desc.SizeBytes == 0) {
        return {};
    }

    VkBufferCreateInfo BufInfo{};
    BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufInfo.size = Desc.SizeBytes;
    BufInfo.usage = ToVkBufferUsage(Desc.Usage);
    if (Desc.Memory == MemoryUsage::GpuOnly) {
        BufInfo.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo AllocCreate{};
    switch (Desc.Memory) {
        case MemoryUsage::CpuToGpu:
            AllocCreate.usage = VMA_MEMORY_USAGE_AUTO;
            AllocCreate.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuToCpu:
            AllocCreate.usage = VMA_MEMORY_USAGE_AUTO;
            AllocCreate.flags =
                VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuOnly:
        default:
            AllocCreate.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            break;
    }

    VkBuffer VkBuf = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocInfo{};
    if (vmaCreateBuffer(Impl->Allocator, &BufInfo, &AllocCreate, &VkBuf, &Allocation, &AllocInfo) !=
        VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vmaCreateBuffer failed ({} bytes)", Desc.SizeBytes);
        return {};
    }

    VkDeviceAddress DevAddr = 0;
    if (HasBufferUsage(Desc.Usage, BufferUsage::ShaderDeviceAddress)) {
        VkBufferDeviceAddressInfo AddrInfo{};
        AddrInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddrInfo.buffer = VkBuf;
        DevAddr = vkGetBufferDeviceAddress(Impl->LogicalDevice, &AddrInfo);
    }

    u32 SlotIdx = 0;
    if (!Impl->FreeBufferIndices.empty()) {
        SlotIdx = Impl->FreeBufferIndices.back();
        Impl->FreeBufferIndices.pop_back();
    } else {
        SlotIdx = static_cast<u32>(Impl->Buffers.size());
        Impl->Buffers.emplace_back();
    }

    BufferSlot& Slot = Impl->Buffers[SlotIdx];
    Slot.Buffer = VkBuf;
    Slot.Allocation = Allocation;
    Slot.AllocInfo = AllocInfo;
    Slot.Desc = Desc;
    Slot.DeviceAddress = DevAddr;
    Slot.Alive = true;
    return BufferHandle{.Index = SlotIdx, .Generation = Slot.Generation};
}

void Device::DestroyBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    vmaDestroyBuffer(Impl->Allocator, Slot.Buffer, Slot.Allocation);
    Slot.Buffer = VK_NULL_HANDLE;
    Slot.Allocation = VK_NULL_HANDLE;
    Slot.DeviceAddress = 0;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeBufferIndices.push_back(Handle.Index);
}

void* Device::MapBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return nullptr;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return nullptr;
    }
    if (Slot.AllocInfo.pMappedData != nullptr) {
        return Slot.AllocInfo.pMappedData;
    }
    void* Mapped = nullptr;
    if (vmaMapMemory(Impl->Allocator, Slot.Allocation, &Mapped) != VK_SUCCESS) {
        return nullptr;
    }
    return Mapped;
}

void Device::UnmapBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    if (Slot.AllocInfo.pMappedData == nullptr) {
        vmaUnmapMemory(Impl->Allocator, Slot.Allocation);
    }
}

bool Device::UploadBufferData(BufferHandle DstBuffer, const void* Data, usize SizeBytes,
                              usize DstOffsetBytes) {
    const BufferSlot* DstSlot = Impl->FindBuffer(DstBuffer);
    if (DstSlot == nullptr || Data == nullptr || SizeBytes == 0 ||
        DstOffsetBytes + SizeBytes > DstSlot->Desc.SizeBytes) {
        return false;
    }

    if (DstSlot->Desc.Memory != MemoryUsage::GpuOnly) {
        void* Ptr = MapBuffer(DstBuffer);
        if (Ptr == nullptr) {
            return false;
        }
        std::memcpy(static_cast<u8*>(Ptr) + DstOffsetBytes, Data, SizeBytes);
        (void)vmaFlushAllocation(Impl->Allocator, DstSlot->Allocation, DstOffsetBytes, SizeBytes);
        UnmapBuffer(DstBuffer);
        return true;
    }

    const BufferHandle Staging = CreateBuffer(BufferDesc{
        .SizeBytes = SizeBytes,
        .Usage = BufferUsage::StagingSrc,
        .Memory = MemoryUsage::CpuToGpu,
        .DebugName = "TransientUploadStaging",
    });
    if (!Staging.IsValid()) {
        return false;
    }

    void* StagingPtr = MapBuffer(Staging);
    if (StagingPtr == nullptr) {
        DestroyBuffer(Staging);
        return false;
    }
    std::memcpy(StagingPtr, Data, SizeBytes);
    const BufferSlot* StagingSlot = Impl->FindBuffer(Staging);
    (void)vmaFlushAllocation(Impl->Allocator, StagingSlot->Allocation, 0, SizeBytes);
    UnmapBuffer(Staging);

    const bool Ok = ImmediateSubmit([&](CommandList& Cmd) {
        Cmd.CopyBuffer(Staging, DstBuffer, SizeBytes, 0, DstOffsetBytes);
    });
    DestroyBuffer(Staging);
    return Ok;
}

bool Device::ReadbackBufferData(BufferHandle SrcBuffer, void* OutData, usize SizeBytes,
                                usize SrcOffsetBytes) {
    const BufferSlot* SrcSlot = Impl->FindBuffer(SrcBuffer);
    if (SrcSlot == nullptr || OutData == nullptr || SizeBytes == 0 ||
        SrcOffsetBytes + SizeBytes > SrcSlot->Desc.SizeBytes) {
        return false;
    }

    void* Ptr = MapBuffer(SrcBuffer);
    if (Ptr == nullptr) {
        return false;
    }
    (void)vmaInvalidateAllocation(Impl->Allocator, SrcSlot->Allocation, SrcOffsetBytes, SizeBytes);
    std::memcpy(OutData, static_cast<const u8*>(Ptr) + SrcOffsetBytes, SizeBytes);
    UnmapBuffer(SrcBuffer);
    return true;
}

u64 Device::GetBufferDeviceAddress(BufferHandle Handle) const noexcept {
    const BufferSlot* Slot = Impl->FindBuffer(Handle);
    return Slot != nullptr ? static_cast<u64>(Slot->DeviceAddress) : 0ULL;
}

u64 Device::GetBufferSize(BufferHandle Handle) const noexcept {
    const BufferSlot* Slot = Impl->FindBuffer(Handle);
    return Slot != nullptr ? Slot->Desc.SizeBytes : 0ULL;
}

TextureHandle Device::CreateTexture(const TextureDesc& Desc) {
    if (!IsInitialized() || Desc.Width == 0 || Desc.Height == 0 || Desc.Depth == 0) {
        return {};
    }

    const VkFormat VkFmt = ToVkFormat(Desc.PixelFormat);
    if (VkFmt == VK_FORMAT_UNDEFINED) {
        return {};
    }

    VkImageCreateInfo ImgInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = (Desc.Depth > 1) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = VkFmt,
        .extent = {.width = Desc.Width, .height = Desc.Height, .depth = Desc.Depth},
        .mipLevels = std::max<u32>(1u, Desc.MipLevels),
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = ToVkImageUsage(Desc.Usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    VmaAllocationCreateInfo AllocInfo{};
    AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    VkImage Image = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    if (vmaCreateImage(Impl->Allocator, &ImgInfo, &AllocInfo, &Image, &Allocation, nullptr) !=
        VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vmaCreateImage failed ({}x{})", Desc.Width, Desc.Height);
        return {};
    }

    const VkImageAspectFlags Aspect =
        IsDepthFormat(Desc.PixelFormat) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    VkImageViewCreateInfo ViewInfo{};
    ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ViewInfo.image = Image;
    ViewInfo.viewType = (Desc.Depth > 1) ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    ViewInfo.format = VkFmt;
    ViewInfo.subresourceRange.aspectMask = Aspect;
    ViewInfo.subresourceRange.baseMipLevel = 0;
    ViewInfo.subresourceRange.levelCount = ImgInfo.mipLevels;
    ViewInfo.subresourceRange.baseArrayLayer = 0;
    ViewInfo.subresourceRange.layerCount = 1;

    VkImageView View = VK_NULL_HANDLE;
    if (vkCreateImageView(Impl->LogicalDevice, &ViewInfo, nullptr, &View) != VK_SUCCESS) {
        vmaDestroyImage(Impl->Allocator, Image, Allocation);
        return {};
    }

    u32 SlotIdx = 0;
    if (!Impl->FreeTextureIndices.empty()) {
        SlotIdx = Impl->FreeTextureIndices.back();
        Impl->FreeTextureIndices.pop_back();
    } else {
        SlotIdx = static_cast<u32>(Impl->Textures.size());
        Impl->Textures.emplace_back();
    }

    TextureSlot& Slot = Impl->Textures[SlotIdx];
    Slot.Image = Image;
    Slot.View = View;
    Slot.Allocation = Allocation;
    Slot.Desc = Desc;
    Slot.Desc.MipLevels = ImgInfo.mipLevels;
    Slot.NativeFormat = VkFmt;
    Slot.AspectMask = Aspect;
    Slot.Alive = true;
    return TextureHandle{.Index = SlotIdx, .Generation = Slot.Generation};
}

void Device::DestroyTexture(TextureHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Textures.size()) {
        return;
    }
    TextureSlot& Slot = Impl->Textures[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    if (Slot.View != VK_NULL_HANDLE) {
        vkDestroyImageView(Impl->LogicalDevice, Slot.View, nullptr);
        Slot.View = VK_NULL_HANDLE;
    }
    if (Slot.Image != VK_NULL_HANDLE) {
        vmaDestroyImage(Impl->Allocator, Slot.Image, Slot.Allocation);
        Slot.Image = VK_NULL_HANDLE;
        Slot.Allocation = VK_NULL_HANDLE;
    }
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeTextureIndices.push_back(Handle.Index);
}

bool Device::UploadTextureData(TextureHandle DstTexture, const void* Pixels, usize SizeBytes,
                               ResourceState FinalState) {
    const TextureSlot* DstSlot = Impl->FindTexture(DstTexture);
    if (DstSlot == nullptr || Pixels == nullptr || SizeBytes == 0) {
        return false;
    }

    const BufferHandle Staging = CreateBuffer(BufferDesc{
        .SizeBytes = SizeBytes,
        .Usage = BufferUsage::StagingSrc,
        .Memory = MemoryUsage::CpuToGpu,
        .DebugName = "TransientTextureUploadStaging",
    });
    if (!Staging.IsValid()) {
        return false;
    }

    if (!UploadBufferData(Staging, Pixels, SizeBytes, 0)) {
        DestroyBuffer(Staging);
        return false;
    }

    const bool Ok = ImmediateSubmit([&](CommandList& Cmd) {
        Cmd.TextureTransition(DstTexture, ResourceState::Undefined, ResourceState::TransferDst);
        Cmd.CopyBufferToTexture(Staging, DstTexture);
        Cmd.TextureTransition(DstTexture, ResourceState::TransferDst, FinalState);
    });

    DestroyBuffer(Staging);
    return Ok;
}

TextureDesc Device::GetTextureDesc(TextureHandle Handle) const {
    const TextureSlot* Slot = Impl->FindTexture(Handle);
    return Slot != nullptr ? Slot->Desc : TextureDesc{};
}

SamplerHandle Device::CreateSampler(const SamplerDesc& Desc) {
    if (!IsInitialized()) {
        return {};
    }

    VkSamplerCreateInfo SampInfo{};
    SampInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    SampInfo.magFilter = Desc.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SampInfo.minFilter = Desc.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SampInfo.mipmapMode =
        Desc.LinearFilter ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    const VkSamplerAddressMode AddrMode =
        Desc.AddressClamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    SampInfo.addressModeU = AddrMode;
    SampInfo.addressModeV = AddrMode;
    SampInfo.addressModeW = AddrMode;
    SampInfo.minLod = 0.0f;
    SampInfo.maxLod = 16.0f;

    VkSampler Sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(Impl->LogicalDevice, &SampInfo, nullptr, &Sampler) != VK_SUCCESS) {
        return {};
    }

    u32 SlotIdx = 0;
    if (!Impl->FreeSamplerIndices.empty()) {
        SlotIdx = Impl->FreeSamplerIndices.back();
        Impl->FreeSamplerIndices.pop_back();
    } else {
        SlotIdx = static_cast<u32>(Impl->Samplers.size());
        Impl->Samplers.emplace_back();
    }

    SamplerSlot& Slot = Impl->Samplers[SlotIdx];
    Slot.Sampler = Sampler;
    Slot.Desc = Desc;
    Slot.Alive = true;
    return SamplerHandle{.Index = SlotIdx, .Generation = Slot.Generation};
}

void Device::DestroySampler(SamplerHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Samplers.size()) {
        return;
    }
    SamplerSlot& Slot = Impl->Samplers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    vkDestroySampler(Impl->LogicalDevice, Slot.Sampler, nullptr);
    Slot.Sampler = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeSamplerIndices.push_back(Handle.Index);
}

ShaderHandle Device::CreateShader(std::span<const u32> SpirvWords, ShaderStage Stage,
                                  std::string_view EntryPoint, std::string_view DebugName) {
    if (!IsInitialized() || SpirvWords.empty()) {
        return {};
    }

    VkShaderModuleCreateInfo ModInfo{};
    ModInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ModInfo.codeSize = SpirvWords.size() * sizeof(u32);
    ModInfo.pCode = SpirvWords.data();

    VkShaderModule Module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(Impl->LogicalDevice, &ModInfo, nullptr, &Module) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateShaderModule failed for '{}'", DebugName);
        return {};
    }

    u32 SlotIdx = 0;
    if (!Impl->FreeShaderIndices.empty()) {
        SlotIdx = Impl->FreeShaderIndices.back();
        Impl->FreeShaderIndices.pop_back();
    } else {
        SlotIdx = static_cast<u32>(Impl->Shaders.size());
        Impl->Shaders.emplace_back();
    }

    ShaderSlot& Slot = Impl->Shaders[SlotIdx];
    Slot.Module = Module;
    Slot.Stage = Stage;
    Slot.EntryPoint = EntryPoint.empty() ? "main" : std::string(EntryPoint);
    Slot.DebugName = std::string(DebugName);
    Slot.Alive = true;
    return ShaderHandle{.Index = SlotIdx, .Generation = Slot.Generation};
}

void Device::DestroyShader(ShaderHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Shaders.size()) {
        return;
    }
    ShaderSlot& Slot = Impl->Shaders[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    vkDestroyShaderModule(Impl->LogicalDevice, Slot.Module, nullptr);
    Slot.Module = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeShaderIndices.push_back(Handle.Index);
}

GraphicsPipelineHandle Device::CreateGraphicsPipeline(const GraphicsPipelineDesc& Desc) {
    if (!IsInitialized()) {
        return {};
    }

    const ShaderSlot* Vs = Impl->FindShader(Desc.VertexShader);
    const ShaderSlot* Fs = Impl->FindShader(Desc.FragmentShader);
    if (Vs == nullptr || Fs == nullptr) {
        PLANA_LOG_ERROR("RHI", "CreateGraphicsPipeline requires valid vertex & fragment shaders");
        return {};
    }

    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    PushRange.offset = 0;
    PushRange.size = Desc.PushConstantBytes;

    VkPipelineLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    LayoutInfo.setLayoutCount = 1;
    LayoutInfo.pSetLayouts = &Impl->BindlessLayout;
    if (Desc.PushConstantBytes > 0) {
        LayoutInfo.pushConstantRangeCount = 1;
        LayoutInfo.pPushConstantRanges = &PushRange;
    }

    VkPipelineLayout Layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(Impl->LogicalDevice, &LayoutInfo, nullptr, &Layout) != VK_SUCCESS) {
        return {};
    }

    const std::array<VkPipelineShaderStageCreateInfo, 2> Stages = {{
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = Vs->Module,
            .pName = Vs->EntryPoint.c_str(),
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = Fs->Module,
            .pName = Fs->EntryPoint.c_str(),
        },
    }};

    VkVertexInputBindingDescription BindingDesc{};
    BindingDesc.binding = 0;
    BindingDesc.stride = Desc.VertexStrideBytes;
    BindingDesc.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> Attrs;
    Attrs.reserve(Desc.VertexAttributes.size());
    for (const VertexAttribute& Attr : Desc.VertexAttributes) {
        VkVertexInputAttributeDescription VkAttr{};
        VkAttr.location = Attr.Location;
        VkAttr.binding = 0;
        VkAttr.format = ToVkFormat(Attr.AttributeFormat);
        VkAttr.offset = Attr.OffsetBytes;
        Attrs.push_back(VkAttr);
    }

    VkPipelineVertexInputStateCreateInfo VertexInput{};
    VertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (!Attrs.empty() && Desc.VertexStrideBytes > 0) {
        VertexInput.vertexBindingDescriptionCount = 1;
        VertexInput.pVertexBindingDescriptions = &BindingDesc;
        VertexInput.vertexAttributeDescriptionCount = static_cast<u32>(Attrs.size());
        VertexInput.pVertexAttributeDescriptions = Attrs.data();
    }

    VkPipelineInputAssemblyStateCreateInfo InputAssembly{};
    InputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    InputAssembly.topology = ToVkTopology(Desc.Topology);
    InputAssembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo ViewportState{};
    ViewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    ViewportState.viewportCount = 1;
    ViewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo Raster{};
    Raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    Raster.depthClampEnable = VK_FALSE;
    Raster.rasterizerDiscardEnable = VK_FALSE;
    Raster.polygonMode = Desc.Wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    Raster.cullMode = ToVkCullMode(Desc.Cull);
    Raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    Raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo Multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    DepthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    DepthStencil.depthTestEnable = Desc.DepthTestEnable ? VK_TRUE : VK_FALSE;
    DepthStencil.depthWriteEnable = Desc.DepthWriteEnable ? VK_TRUE : VK_FALSE;
    DepthStencil.depthCompareOp = ToVkCompareOp(Desc.DepthCompare);

    std::vector<VkFormat> ColorFormats;
    std::vector<VkPipelineColorBlendAttachmentState> BlendAttachments;
    ColorFormats.reserve(Desc.ColorAttachmentFormats.size());
    BlendAttachments.reserve(Desc.ColorAttachmentFormats.size());
    for (Format ColorFmt : Desc.ColorAttachmentFormats) {
        ColorFormats.push_back(ToVkFormat(ColorFmt));
        VkPipelineColorBlendAttachmentState BlendAtt{};
        BlendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        BlendAtt.blendEnable = VK_FALSE;
        BlendAttachments.push_back(BlendAtt);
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
    RenderingCreate.depthAttachmentFormat = ToVkFormat(Desc.DepthAttachmentFormat);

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
    if (vkCreateGraphicsPipelines(Impl->LogicalDevice, VK_NULL_HANDLE, 1, &PipeInfo, nullptr,
                                  &Pipeline) != VK_SUCCESS) {
        vkDestroyPipelineLayout(Impl->LogicalDevice, Layout, nullptr);
        PLANA_LOG_ERROR("RHI", "vkCreateGraphicsPipelines failed for '{}'", Desc.DebugName);
        return {};
    }

    u32 SlotIdx = 0;
    if (!Impl->FreePipelineIndices.empty()) {
        SlotIdx = Impl->FreePipelineIndices.back();
        Impl->FreePipelineIndices.pop_back();
    } else {
        SlotIdx = static_cast<u32>(Impl->Pipelines.size());
        Impl->Pipelines.emplace_back();
    }

    PipelineSlot& Slot = Impl->Pipelines[SlotIdx];
    Slot.Pipeline = Pipeline;
    Slot.Layout = Layout;
    Slot.PushConstantBytes = Desc.PushConstantBytes;
    Slot.DebugName = Desc.DebugName;
    Slot.Alive = true;
    return GraphicsPipelineHandle{.Index = SlotIdx, .Generation = Slot.Generation};
}

void Device::DestroyGraphicsPipeline(GraphicsPipelineHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Pipelines.size()) {
        return;
    }
    PipelineSlot& Slot = Impl->Pipelines[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }
    if (Slot.Pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(Impl->LogicalDevice, Slot.Pipeline, nullptr);
        Slot.Pipeline = VK_NULL_HANDLE;
    }
    if (Slot.Layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(Impl->LogicalDevice, Slot.Layout, nullptr);
        Slot.Layout = VK_NULL_HANDLE;
    }
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreePipelineIndices.push_back(Handle.Index);
}

u32 Device::RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler) {
    const TextureSlot* TexSlot = Impl->FindTexture(Texture);
    const SamplerSlot* SampSlot = Impl->FindSampler(Sampler);
    if (TexSlot == nullptr || SampSlot == nullptr ||
        Impl->NextBindlessTextureSlot >= Impl->MaxBindlessTextures) {
        return InvalidBindlessIndex;
    }

    const u32 Index = Impl->NextBindlessTextureSlot++;

    VkDescriptorImageInfo ImgInfo{};
    ImgInfo.sampler = SampSlot->Sampler;
    ImgInfo.imageView = TexSlot->View;
    ImgInfo.imageLayout = IsDepthFormat(TexSlot->Desc.PixelFormat)
                              ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                              : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImgInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

u32 Device::RegisterBindlessStorageBuffer(BufferHandle Buffer) {
    const BufferSlot* BufSlot = Impl->FindBuffer(Buffer);
    if (BufSlot == nullptr || Impl->NextBindlessBufferSlot >= Impl->MaxBindlessBuffers) {
        return InvalidBindlessIndex;
    }

    const u32 Index = Impl->NextBindlessBufferSlot++;

    VkDescriptorBufferInfo BufInfo{};
    BufInfo.buffer = BufSlot->Buffer;
    BufInfo.offset = 0;
    BufInfo.range = BufSlot->Desc.SizeBytes;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 1;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Write.pBufferInfo = &BufInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

bool Device::ImmediateSubmit(const std::function<void(CommandList&)>& RecordFn) {
    if (!IsInitialized() || !RecordFn) {
        return false;
    }

    if (vkResetCommandPool(Impl->LogicalDevice, Impl->ImmediatePool, 0) != VK_SUCCESS) {
        return false;
    }

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(Impl->ImmediateCmd, &BeginInfo) != VK_SUCCESS) {
        return false;
    }

    CommandList Cmd(this, Impl->ImmediateCmd);
    RecordFn(Cmd);

    if (vkEndCommandBuffer(Impl->ImmediateCmd) != VK_SUCCESS) {
        return false;
    }

    const u64 SignalValue = ++Impl->NextTimelineValue;

    VkCommandBufferSubmitInfo CmdSubmit{};
    CmdSubmit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CmdSubmit.commandBuffer = Impl->ImmediateCmd;

    VkSemaphoreSubmitInfo SignalSubmit{};
    SignalSubmit.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSubmit.semaphore = Impl->TimelineSemaphore;
    SignalSubmit.value = SignalValue;
    SignalSubmit.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSubmitInfo2 Submit2{};
    Submit2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    Submit2.commandBufferInfoCount = 1;
    Submit2.pCommandBufferInfos = &CmdSubmit;
    Submit2.signalSemaphoreInfoCount = 1;
    Submit2.pSignalSemaphoreInfos = &SignalSubmit;

    (void)vkResetFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence);
    if (vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Impl->ImmediateFence) != VK_SUCCESS) {
        return false;
    }

    return vkWaitForFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence, VK_TRUE, UINT64_MAX) ==
           VK_SUCCESS;
}

bool Device::BeginFrame(CommandList& OutCmd) {
    OutCmd = CommandList{};
    if (!IsInitialized() || Impl->FrameActive) {
        return false;
    }

    if (Impl->Config.EnableSwapchain && Impl->Config.TargetPlatform != nullptr) {
        const u32 WinW = Impl->Config.TargetPlatform->GetWindowWidth();
        const u32 WinH = Impl->Config.TargetPlatform->GetWindowHeight();
        if (WinW == 0 || WinH == 0) {
            return false;
        }
        if (Impl->SwapchainNeedsRecreate || WinW != Impl->SwapchainWidth ||
            WinH != Impl->SwapchainHeight) {
            if (!ResizeSwapchain(WinW, WinH) || Impl->SwapchainWidth == 0 ||
                Impl->SwapchainHeight == 0) {
                return false;
            }
        }
    }

    FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];
    if (vkWaitForFences(Impl->LogicalDevice, 1, &Frame.InFlightFence, VK_TRUE, UINT64_MAX) !=
        VK_SUCCESS) {
        return false;
    }

    HarvestFrameTimestamps(*Impl, Frame);

    if (Impl->Swapchain != VK_NULL_HANDLE) {
        const VkResult AcquireRes = vkAcquireNextImageKHR(
            Impl->LogicalDevice, Impl->Swapchain, UINT64_MAX, Frame.ImageAvailableSemaphore,
            VK_NULL_HANDLE, &Impl->AcquiredSwapchainImageIndex);
        if (AcquireRes == VK_ERROR_OUT_OF_DATE_KHR) {
            Impl->SwapchainNeedsRecreate = true;
            return false;
        }
        if (AcquireRes != VK_SUCCESS && AcquireRes != VK_SUBOPTIMAL_KHR) {
            return false;
        }
        if (AcquireRes == VK_SUBOPTIMAL_KHR) {
            Impl->SwapchainNeedsRecreate = true;
        }
    }

    (void)vkResetFences(Impl->LogicalDevice, 1, &Frame.InFlightFence);
    (void)vkResetCommandPool(Impl->LogicalDevice, Frame.CommandPool, 0);

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(Frame.CommandBuffer, &BeginInfo) != VK_SUCCESS) {
        return false;
    }

    if (Impl->Swapchain != VK_NULL_HANDLE &&
        Impl->AcquiredSwapchainImageIndex < Impl->SwapchainImageInitialized.size()) {
        Impl->SwapchainImageInitialized[Impl->AcquiredSwapchainImageIndex] = false;
    }

    Frame.TimestampScopes.clear();
    Frame.OpenScopeQuery = 0xFFFFFFFFu;
    Frame.OpenScopeName.clear();
    Frame.TimestampsSubmitted = false;
    Frame.TimestampsHarvested = true;
    Frame.NextTimestampQuery = 0;

    if (Impl->Properties.SupportsTimestampQueries && Frame.TimestampPool != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(Frame.CommandBuffer, Frame.TimestampPool, 0,
                            FrameSyncSlot::MaxTimestampQueries);
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                             Frame.TimestampPool, 0);
        Frame.NextTimestampQuery = 2;  // Reserve slot 1 for EndFrame timestamp.
    }

    Impl->FrameActive = true;
    OutCmd = CommandList(this, Frame.CommandBuffer);
    return true;
}

bool Device::EndFrame(CommandList& Cmd) {
    if (!IsInitialized() || !Impl->FrameActive || !Cmd.IsValid()) {
        return false;
    }

    FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];

    // Ensure swapchain image is transitioned to PRESENT_SRC_KHR even if caller submitted an empty
    // frame without BlitToSwapchain.
    if (Impl->Swapchain != VK_NULL_HANDLE &&
        Impl->AcquiredSwapchainImageIndex < Impl->SwapchainImages.size() &&
        !Impl->SwapchainImageInitialized[Impl->AcquiredSwapchainImageIndex]) {
        VkImageMemoryBarrier2 ToPresent{};
        ToPresent.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        ToPresent.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        ToPresent.srcAccessMask = VK_ACCESS_2_NONE;
        ToPresent.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        ToPresent.dstAccessMask = VK_ACCESS_2_NONE;
        ToPresent.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ToPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        ToPresent.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToPresent.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToPresent.image = Impl->SwapchainImages[Impl->AcquiredSwapchainImageIndex];
        ToPresent.subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };

        VkDependencyInfo Dep{};
        Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dep.imageMemoryBarrierCount = 1;
        Dep.pImageMemoryBarriers = &ToPresent;
        vkCmdPipelineBarrier2(Frame.CommandBuffer, &Dep);
        Impl->SwapchainImageInitialized[Impl->AcquiredSwapchainImageIndex] = true;
    }

    if (Impl->Properties.SupportsTimestampQueries && Frame.TimestampPool != VK_NULL_HANDLE &&
        Frame.NextTimestampQuery >= 2) {
        if (Frame.OpenScopeQuery != 0xFFFFFFFFu) {
            Cmd.EndGpuTimestampScope();
        }
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                             Frame.TimestampPool, 1);
        Frame.TimestampsSubmitted = true;
        Frame.TimestampsHarvested = false;
    }

    if (vkEndCommandBuffer(Frame.CommandBuffer) != VK_SUCCESS) {
        Impl->FrameActive = false;
        return false;
    }

    const u64 TimelineVal = ++Impl->NextTimelineValue;
    Frame.TimelineTargetValue = TimelineVal;

    VkCommandBufferSubmitInfo CmdSubmit{};
    CmdSubmit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CmdSubmit.commandBuffer = Frame.CommandBuffer;

    std::vector<VkSemaphoreSubmitInfo> WaitSemaphores;
    std::vector<VkSemaphoreSubmitInfo> SignalSemaphores;

    VkSemaphoreSubmitInfo TimelineSignal{};
    TimelineSignal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    TimelineSignal.semaphore = Impl->TimelineSemaphore;
    TimelineSignal.value = TimelineVal;
    TimelineSignal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    SignalSemaphores.push_back(TimelineSignal);

    VkSemaphore RenderDoneSemaphore = VK_NULL_HANDLE;
    if (Impl->Swapchain != VK_NULL_HANDLE) {
        VkSemaphoreSubmitInfo AcquireWait{};
        AcquireWait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        AcquireWait.semaphore = Frame.ImageAvailableSemaphore;
        AcquireWait.value = 0;
        AcquireWait.stageMask =
            VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        WaitSemaphores.push_back(AcquireWait);

        RenderDoneSemaphore =
            Impl->SwapchainRenderFinishedSemaphores[Impl->AcquiredSwapchainImageIndex];
        VkSemaphoreSubmitInfo PresentSignal{};
        PresentSignal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        PresentSignal.semaphore = RenderDoneSemaphore;
        PresentSignal.value = 0;
        PresentSignal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        SignalSemaphores.push_back(PresentSignal);
    }

    VkSubmitInfo2 Submit2{};
    Submit2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    Submit2.waitSemaphoreInfoCount = static_cast<u32>(WaitSemaphores.size());
    Submit2.pWaitSemaphoreInfos = WaitSemaphores.empty() ? nullptr : WaitSemaphores.data();
    Submit2.commandBufferInfoCount = 1;
    Submit2.pCommandBufferInfos = &CmdSubmit;
    Submit2.signalSemaphoreInfoCount = static_cast<u32>(SignalSemaphores.size());
    Submit2.pSignalSemaphoreInfos = SignalSemaphores.data();

    if (vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Frame.InFlightFence) != VK_SUCCESS) {
        Impl->FrameActive = false;
        return false;
    }

    if (Impl->Swapchain != VK_NULL_HANDLE) {
        VkPresentInfoKHR PresentInfo{};
        PresentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        PresentInfo.waitSemaphoreCount = 1;
        PresentInfo.pWaitSemaphores = &RenderDoneSemaphore;
        PresentInfo.swapchainCount = 1;
        PresentInfo.pSwapchains = &Impl->Swapchain;
        PresentInfo.pImageIndices = &Impl->AcquiredSwapchainImageIndex;

        const VkResult PresentRes = vkQueuePresentKHR(Impl->GraphicsQueue, &PresentInfo);
        if (PresentRes == VK_ERROR_OUT_OF_DATE_KHR || PresentRes == VK_SUBOPTIMAL_KHR) {
            Impl->SwapchainNeedsRecreate = true;
        } else if (PresentRes != VK_SUCCESS) {
            Impl->FrameActive = false;
            return false;
        }
    }

    Impl->FrameActive = false;
    Impl->LastSubmittedFrameSlot = Impl->CurrentFrameSlot;
    Impl->CurrentFrameSlot = (Impl->CurrentFrameSlot + 1u) % ImplState::MaxFramesInFlight;
    return true;
}

void Device::WaitIdle() {
    if (IsInitialized() && Impl->LogicalDevice != VK_NULL_HANDLE) {
        (void)vkDeviceWaitIdle(Impl->LogicalDevice);
        HarvestFrameTimestamps(*Impl, Impl->Frames[Impl->LastSubmittedFrameSlot]);
    }
}

u64 Device::GetCompletedTimelineValue() const noexcept {
    if (!IsInitialized() || Impl->TimelineSemaphore == VK_NULL_HANDLE) {
        return 0;
    }
    u64 Value = 0;
    if (vkGetSemaphoreCounterValue(Impl->LogicalDevice, Impl->TimelineSemaphore, &Value) !=
        VK_SUCCESS) {
        return 0;
    }
    return Value;
}

f64 Device::GetLastGpuFrameTimeMs() const noexcept {
    return Impl ? Impl->LastGpuFrameTimeMs : 0.0;
}

std::span<const GpuPassTiming> Device::GetLastGpuPassTimings() const noexcept {
    if (!Impl) {
        return {};
    }
    return Impl->LastGpuPassTimings;
}

nlohmann::json Device::Inspect() const {
    const ValidationStats Val = GetValidationStats();
    nlohmann::json PassTimingsJson = nlohmann::json::array();
    for (const GpuPassTiming& Timing : Impl->LastGpuPassTimings) {
        PassTimingsJson.push_back({
            {"pass", Timing.Name},
            {"duration_ms", Timing.DurationMs},
        });
    }

    return nlohmann::json{
        {"subsystem", "plana::rhi::Device"},
        {"initialized", Impl->Initialized},
        {"validation_enabled", Impl->ValidationEnabled},
        {"has_swapchain", Impl->Swapchain != VK_NULL_HANDLE},
        {"swapchain_width", Impl->SwapchainWidth},
        {"swapchain_height", Impl->SwapchainHeight},
        {"swapchain_format", FormatToString(Impl->SwapchainRhiFormat)},
        {"completed_timeline_value", GetCompletedTimelineValue()},
        {"last_gpu_frame_time_ms", Impl->LastGpuFrameTimeMs},
        {"last_gpu_pass_timings", std::move(PassTimingsJson)},
        {"bindless_registered_textures", Impl->NextBindlessTextureSlot},
        {"bindless_registered_buffers", Impl->NextBindlessBufferSlot},
        {"device",
         {
             {"name", Impl->Properties.DeviceName},
             {"vendor_id", Impl->Properties.VendorId},
             {"device_id", Impl->Properties.DeviceId},
             {"api_version", std::to_string(Impl->Properties.ApiVersionMajor) + "." +
                                 std::to_string(Impl->Properties.ApiVersionMinor) + "." +
                                 std::to_string(Impl->Properties.ApiVersionPatch)},
             {"discrete_gpu", Impl->Properties.IsDiscreteGpu},
             {"software_rasterizer", Impl->Properties.IsSoftwareRasterizer},
             {"dynamic_rendering", Impl->Properties.SupportsDynamicRendering},
             {"synchronization2", Impl->Properties.SupportsSynchronization2},
             {"bindless", Impl->Properties.SupportsBindless},
             {"buffer_device_address", Impl->Properties.SupportsBufferDeviceAddress},
             {"timestamp_queries", Impl->Properties.SupportsTimestampQueries},
             {"timestamp_period_nanos", Impl->Properties.TimestampPeriodNanos},
         }},
        {"validation",
         {
             {"error_count", Val.ErrorCount},
             {"warning_count", Val.WarningCount},
             {"info_count", Val.InfoCount},
         }},
    };
}

}  // namespace plana::rhi
