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
#include "plana/core/Profiler.h"
#include "plana/platform/Platform.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif

namespace plana::rhi {

VkFormat ToVkFormat(Format PixelFormat) noexcept {
    switch (PixelFormat) {
        case Format::R8Unorm:
            return VK_FORMAT_R8_UNORM;
        case Format::RG8Unorm:
            return VK_FORMAT_R8G8_UNORM;
        case Format::RGBA8Unorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8Srgb:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case Format::BGRA8Unorm:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case Format::BGRA8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case Format::R16Float:
            return VK_FORMAT_R16_SFLOAT;
        case Format::RG16Float:
            return VK_FORMAT_R16G16_SFLOAT;
        case Format::RGBA16Float:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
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
        case Format::D32FloatS8Uint:
            return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case Format::Undefined:
        default:
            return VK_FORMAT_UNDEFINED;
    }
}

Format FromVkFormat(VkFormat PixelFormat) noexcept {
    switch (PixelFormat) {
        case VK_FORMAT_R8_UNORM:
            return Format::R8Unorm;
        case VK_FORMAT_R8G8_UNORM:
            return Format::RG8Unorm;
        case VK_FORMAT_R8G8B8A8_UNORM:
            return Format::RGBA8Unorm;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return Format::RGBA8Srgb;
        case VK_FORMAT_B8G8R8A8_UNORM:
            return Format::BGRA8Unorm;
        case VK_FORMAT_B8G8R8A8_SRGB:
            return Format::BGRA8Srgb;
        case VK_FORMAT_R16_SFLOAT:
            return Format::R16Float;
        case VK_FORMAT_R16G16_SFLOAT:
            return Format::RG16Float;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return Format::RGBA16Float;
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
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return Format::D32FloatS8Uint;
        default:
            return Format::Undefined;
    }
}

const char* ResourceStateToString(ResourceState State) noexcept {
    switch (State) {
        case ResourceState::Undefined:
            return "Undefined";
        case ResourceState::TransferSource:
            return "TransferSource";
        case ResourceState::TransferDestination:
            return "TransferDestination";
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
        case ResourceState::IndirectArgument:
            return "IndirectArgument";
        default:
            return "Unknown";
    }
}

const char* FormatToString(Format PixelFormat) noexcept {
    switch (PixelFormat) {
        case Format::R8Unorm:
            return "R8Unorm";
        case Format::RG8Unorm:
            return "RG8Unorm";
        case Format::RGBA8Unorm:
            return "RGBA8Unorm";
        case Format::RGBA8Srgb:
            return "RGBA8Srgb";
        case Format::BGRA8Unorm:
            return "BGRA8Unorm";
        case Format::BGRA8Srgb:
            return "BGRA8Srgb";
        case Format::R16Float:
            return "R16Float";
        case Format::RG16Float:
            return "RG16Float";
        case Format::RGBA16Float:
            return "RGBA16Float";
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
        case Format::D32FloatS8Uint:
            return "D32FloatS8Uint";
        case Format::Undefined:
        default:
            return "Undefined";
    }
}

SyncAccessInfo MapResourceState(ResourceState State, bool IsDepth, bool IsSourceBarrier) noexcept {
    switch (State) {
        case ResourceState::Undefined:
            return SyncAccessInfo{
                .StageMask =
                    IsSourceBarrier ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        case ResourceState::TransferSource:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .AccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            };
        case ResourceState::TransferDestination:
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
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                .ImageLayout =
                    IsDepth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
        case ResourceState::StorageReadWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .AccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_GENERAL,
            };
        case ResourceState::ColorAttachment:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .AccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentWrite:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask =
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            };
        case ResourceState::DepthAttachmentRead:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
            };
        case ResourceState::Present:
            return SyncAccessInfo{
                .StageMask = IsSourceBarrier ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_NONE,
                .AccessMask = VK_ACCESS_2_NONE,
                .ImageLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            };
        case ResourceState::IndirectArgument:
            return SyncAccessInfo{
                .StageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                .AccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                .ImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
        default:
            return SyncAccessInfo{};
    }
}

namespace {

constexpr const char* ValidationLayerName = "VK_LAYER_KHRONOS_validation";

void SetEnvironmentVar(const char* Name, const std::string& Value) {
#if defined(_WIN32)
    (void)_putenv_s(Name, Value.c_str());
#else
    (void)setenv(Name, Value.c_str(), 1);
#endif
}

std::string GetEnvironmentVar(const char* Name) {
#if defined(_WIN32)
    char* Buffer = nullptr;
    usize Length = 0;
    if (_dupenv_s(&Buffer, &Length, Name) == 0 && Buffer != nullptr) {
        std::string Result(Buffer);
        std::free(Buffer);
        return Result;
    }
    return {};
#else
    const char* Value = std::getenv(Name);
    return Value != nullptr ? std::string(Value) : std::string{};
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
    constexpr char PathSeparator = ';';
#else
    constexpr char PathSeparator = ':';
#endif

    std::string CurrentLayerPath = GetEnvironmentVar("VK_ADD_LAYER_PATH");
    bool Modified = false;

    for (const std::filesystem::path& Directory : CandidateDirs) {
        if (Directory.empty()) {
            continue;
        }
        const std::filesystem::path Manifest = Directory / "VkLayer_khronos_validation.json";
        if (std::filesystem::exists(Manifest, Ec) && !Ec) {
            const std::string DirectoryString = Directory.string();
            if (CurrentLayerPath.find(DirectoryString) == std::string::npos) {
                if (!CurrentLayerPath.empty()) {
                    CurrentLayerPath.push_back(PathSeparator);
                }
                CurrentLayerPath.append(DirectoryString);
                Modified = true;
            }
        }
    }

    if (Modified) {
        SetEnvironmentVar("VK_ADD_LAYER_PATH", CurrentLayerPath);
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

VkStencilOp ToVkStencilOp(StencilOp Op) noexcept {
    switch (Op) {
        case StencilOp::Zero:
            return VK_STENCIL_OP_ZERO;
        case StencilOp::Replace:
            return VK_STENCIL_OP_REPLACE;
        case StencilOp::IncrementClamp:
            return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case StencilOp::DecrementClamp:
            return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case StencilOp::Invert:
            return VK_STENCIL_OP_INVERT;
        case StencilOp::Keep:
        default:
            return VK_STENCIL_OP_KEEP;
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

VkPrimitiveTopology ToVkTopology(PrimitiveTopology Topology) noexcept {
    switch (Topology) {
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
    if (HasBufferUsage(Usage, BufferUsage::StagingSource)) {
        Flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasBufferUsage(Usage, BufferUsage::StagingDestination)) {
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
    if (HasTextureUsage(Usage, TextureUsage::TransferSource)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (HasTextureUsage(Usage, TextureUsage::TransferDestination)) {
        Flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    return Flags;
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilitiesMessengerCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
    VkDebugUtilsMessageTypeFlagsEXT MessageType,
    const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
    void* UserData
) {
    if ((MessageType == VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) &&
        ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) == 0) && CallbackData->pMessageIdName != nullptr &&
        std::strcmp(CallbackData->pMessageIdName, "Loader Message") == 0) {
        return VK_FALSE;
    }
    if (UserData == nullptr || CallbackData == nullptr || CallbackData->pMessage == nullptr) {
        return VK_FALSE;
    }

    auto* State = static_cast<DeviceImplState*>(UserData);
    const std::string Message(CallbackData->pMessage);

    {
        std::scoped_lock Lock(State->ValidationMutex);
        if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
            ++State->Validation.ErrorCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[ERROR] " + Message);
            }
        } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
            ++State->Validation.WarningCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[WARN] " + Message);
            }
        } else {
            ++State->Validation.InfoCount;
        }
    }

    if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        PLANA_LOG_ERROR("VulkanValidation", "{}", Message);
    } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        PLANA_LOG_WARN("VulkanValidation", "{}", Message);
    }
    return VK_FALSE;
}

bool DestroySwapchainResources(DeviceImplState& State) {
    if (State.LogicalDevice == VK_NULL_HANDLE) {
        return true;
    }
    for (VkSemaphore Semaphore : State.SwapchainRenderFinishedSemaphores) {
        if (Semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(State.LogicalDevice, Semaphore, nullptr);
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
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(State.PhysicalDevice, State.Surface, &Caps) != VK_SUCCESS) {
        return false;
    }

    VkExtent2D Extent = Caps.currentExtent;
    if (Extent.width == 0xFFFFFFFFu || Extent.height == 0xFFFFFFFFu) {
        Extent.width = std::clamp(RequestedWidth, Caps.minImageExtent.width, Caps.maxImageExtent.width);
        Extent.height = std::clamp(RequestedHeight, Caps.minImageExtent.height, Caps.maxImageExtent.height);
    }

    if (Extent.width == 0 || Extent.height == 0) {
        State.SwapchainWidth = 0;
        State.SwapchainHeight = 0;
        return true;
    }

    u32 FormatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &FormatCount, nullptr);
    if (FormatCount == 0) {
        return false;
    }
    std::vector<VkSurfaceFormatKHR> SurfaceFormats(FormatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &FormatCount, SurfaceFormats.data());

    VkSurfaceFormatKHR ChosenFormat = SurfaceFormats[0];
    bool FoundPreferredUnorm = false;
    for (const VkSurfaceFormatKHR& Candidate : SurfaceFormats) {
        if ((Candidate.format == VK_FORMAT_B8G8R8A8_UNORM || Candidate.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            Candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            ChosenFormat = Candidate;
            FoundPreferredUnorm = true;
            break;
        }
    }
    if (!FoundPreferredUnorm) {
        for (const VkSurfaceFormatKHR& Candidate : SurfaceFormats) {
            if (Candidate.format == VK_FORMAT_B8G8R8A8_UNORM || Candidate.format == VK_FORMAT_R8G8B8A8_UNORM) {
                ChosenFormat = Candidate;
                break;
            }
        }
    }

    u32 PresentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(State.PhysicalDevice, State.Surface, &PresentModeCount, nullptr);
    std::vector<VkPresentModeKHR> PresentModes(PresentModeCount);
    if (PresentModeCount > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(
            State.PhysicalDevice,
            State.Surface,
            &PresentModeCount,
            PresentModes.data()
        );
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
    if (vkCreateSwapchainKHR(State.LogicalDevice, &CreateInfo, nullptr, &NewSwapchain) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateSwapchainKHR failed");
        return false;
    }

    State.Swapchain = VK_NULL_HANDLE;
    if (OldSwapchain != VK_NULL_HANDLE) {
        for (VkSemaphore Semaphore : State.SwapchainRenderFinishedSemaphores) {
            if (Semaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(State.LogicalDevice, Semaphore, nullptr);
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
    vkGetSwapchainImagesKHR(State.LogicalDevice, State.Swapchain, &ImageCount, State.SwapchainImages.data());

    State.SwapchainViews.resize(ImageCount, VK_NULL_HANDLE);
    State.SwapchainRenderFinishedSemaphores.resize(ImageCount, VK_NULL_HANDLE);
    State.SwapchainImageInitialized.assign(ImageCount, false);

    for (u32 Index = 0; Index < ImageCount; ++Index) {
        VkImageViewCreateInfo ViewInfo{};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = State.SwapchainImages[Index];
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = State.SwapchainVkFormat;
        ViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ViewInfo.subresourceRange.baseMipLevel = 0;
        ViewInfo.subresourceRange.levelCount = 1;
        ViewInfo.subresourceRange.baseArrayLayer = 0;
        ViewInfo.subresourceRange.layerCount = 1;
        if (vkCreateImageView(State.LogicalDevice, &ViewInfo, nullptr, &State.SwapchainViews[Index]) != VK_SUCCESS) {
            return false;
        }

        VkSemaphoreCreateInfo SemaphoreInfo{};
        SemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(
                State.LogicalDevice,
                &SemaphoreInfo,
                nullptr,
                &State.SwapchainRenderFinishedSemaphores[Index]
            ) != VK_SUCCESS) {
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
    const VkResult Result = vkGetQueryPoolResults(
        State.LogicalDevice,
        Frame.TimestampPool,
        0,
        Frame.NextTimestampQuery,
        Ticks.size() * sizeof(u64),
        Ticks.data(),
        sizeof(u64),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT
    );
    Frame.TimestampsHarvested = true;
    if (Result != VK_SUCCESS) {
        return;
    }

    const f64 NsPerTick = static_cast<f64>(State.Properties.TimestampPeriodNs);
    const auto ToMs = [NsPerTick](u64 StartTick, u64 EndTick) noexcept -> f64 {
        if (EndTick <= StartTick) {
            return 0.0;
        }
        return static_cast<f64>(EndTick - StartTick) * NsPerTick * 1.0e-6;
    };

    State.LastGpuFrameTimeMs = ToMs(Ticks[0], Ticks[1]);
    State.LastGpuPassTimings.clear();
    State.LastGpuPassTimings.reserve(Frame.TimestampScopes.size());
    for (const TimestampScopeRecord& Scope : Frame.TimestampScopes) {
        if (Scope.StartQuery < Ticks.size() && Scope.EndQuery < Ticks.size()) {
            State.LastGpuPassTimings.push_back(
                GpuPassTiming{
                    .Name = Scope.Name,
                    .DurationMs = ToMs(Ticks[Scope.StartQuery], Ticks[Scope.EndQuery]),
                }
            );
        }
    }
}

void DestroyDeferredEntryNow(DeviceImplState& State, DeferredDeletionEntry& Entry) {
    if (State.LogicalDevice == VK_NULL_HANDLE) {
        return;
    }
    switch (Entry.Kind) {
        case DeferredResourceKind::Buffer:
            if (Entry.Buffer != VK_NULL_HANDLE && State.Allocator != VK_NULL_HANDLE) {
                vmaDestroyBuffer(State.Allocator, Entry.Buffer, Entry.Allocation);
            }
            break;
        case DeferredResourceKind::Texture:
            for (VkImageView SubView : Entry.ExtraViews) {
                if (SubView != VK_NULL_HANDLE) {
                    vkDestroyImageView(State.LogicalDevice, SubView, nullptr);
                }
            }
            if (Entry.MainView != VK_NULL_HANDLE) {
                vkDestroyImageView(State.LogicalDevice, Entry.MainView, nullptr);
            }
            if (Entry.Image != VK_NULL_HANDLE && State.Allocator != VK_NULL_HANDLE) {
                vmaDestroyImage(State.Allocator, Entry.Image, Entry.Allocation);
            }
            break;
        case DeferredResourceKind::Sampler:
            if (Entry.Sampler != VK_NULL_HANDLE) {
                vkDestroySampler(State.LogicalDevice, Entry.Sampler, nullptr);
            }
            break;
        case DeferredResourceKind::Shader:
            if (Entry.ShaderModule != VK_NULL_HANDLE) {
                vkDestroyShaderModule(State.LogicalDevice, Entry.ShaderModule, nullptr);
            }
            break;
        case DeferredResourceKind::Pipeline:
            if (Entry.Pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(State.LogicalDevice, Entry.Pipeline, nullptr);
            }
            if (Entry.PipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(State.LogicalDevice, Entry.PipelineLayout, nullptr);
            }
            break;
    }
}

u32 FlushDeferredGarbage(DeviceImplState& State, u64 CompletedTimelineValue, bool ForceAll) {
    u32 Reclaimed = 0;

    std::erase_if(State.PendingBindlessFrees, [&](const DeferredBindlessFreeEntry& Item) {
        if (!ForceAll && Item.RetireTimelineValue > CompletedTimelineValue) {
            return false;
        }
        switch (Item.Domain) {
            case BindlessDomain::Texture2D:
                State.FreeBindlessTextureSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::StorageBuffer:
                State.FreeBindlessBufferSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::Cubemap:
                State.FreeBindlessCubemapSlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::ShadowArray:
                State.FreeBindlessShadowArraySlots.push_back(Item.SlotIndex);
                break;
            case BindlessDomain::TextureArray:
                State.FreeBindlessTextureArraySlots.push_back(Item.SlotIndex);
                break;
        }
        ++Reclaimed;
        return true;
    });

    std::erase_if(State.PendingDeletions, [&](DeferredDeletionEntry& Entry) {
        if (!ForceAll && Entry.RetireTimelineValue > CompletedTimelineValue) {
            return false;
        }
        DestroyDeferredEntryNow(State, Entry);
        ++Reclaimed;
        return true;
    });

    State.TotalGarbageCollected += Reclaimed;
    return Reclaimed;
}

}  // namespace

Device::Device()
    : Impl(std::make_unique<ImplState>()) {}

Device::~Device() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][RHI] Exception during destructor Shutdown\n", stderr);
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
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

    u32 ExtensionCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    if (ExtensionCount > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &ExtensionCount, AvailableExtensions.data());
    }

    std::vector<const char*> EnabledLayers;
    std::vector<const char*> EnabledInstanceExtensions;
    bool HasDebugUtilities = HasExtension(AvailableExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    if (Config.EnableValidation && HasLayer(AvailableLayers, ValidationLayerName)) {
        EnabledLayers.push_back(ValidationLayerName);
        Impl->ValidationEnabled = true;

        if (!HasDebugUtilities) {
            u32 ValidationExtensionCount = 0;
            vkEnumerateInstanceExtensionProperties(ValidationLayerName, &ValidationExtensionCount, nullptr);
            std::vector<VkExtensionProperties> ValidationExtensions(ValidationExtensionCount);
            if (ValidationExtensionCount > 0) {
                vkEnumerateInstanceExtensionProperties(
                    ValidationLayerName,
                    &ValidationExtensionCount,
                    ValidationExtensions.data()
                );
            }
            HasDebugUtilities = HasExtension(ValidationExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    } else if (Config.EnableValidation) {
        PLANA_LOG_WARN("RHI", "VK_LAYER_KHRONOS_validation requested but not found by loader");
    }

    if (Impl->ValidationEnabled && HasDebugUtilities) {
        EnabledInstanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    if (Config.EnableSwapchain) {
#if defined(PLANA_HEADLESS_ONLY)
        PLANA_LOG_ERROR("RHI", "EnableSwapchain=true is unsupported when PLANA_HEADLESS_ONLY=ON");
        return false;
#else
        if (Config.TargetPlatform == nullptr || Config.TargetPlatform->GetNativeWindowHandle() == nullptr) {
            PLANA_LOG_ERROR("RHI", "EnableSwapchain=true requires an initialized SDL3 window");
            return false;
        }
        Uint32 SdlExtensionCount = 0;
        const char* const* SdlExtensions = SDL_Vulkan_GetInstanceExtensions(&SdlExtensionCount);
        if (SdlExtensions == nullptr || SdlExtensionCount == 0) {
            PLANA_LOG_ERROR("RHI", "SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError());
            return false;
        }
        for (Uint32 Index = 0; Index < SdlExtensionCount; ++Index) {
            EnabledInstanceExtensions.push_back(SdlExtensions[Index]);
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
    DebugCreateInfo.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    DebugCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    DebugCreateInfo.pfnUserCallback = DebugUtilitiesMessengerCallback;
    DebugCreateInfo.pUserData = Impl.get();

    VkInstanceCreateInfo InstanceInfo{};
    InstanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    InstanceInfo.pApplicationInfo = &AppInfo;
    InstanceInfo.enabledLayerCount = static_cast<u32>(EnabledLayers.size());
    InstanceInfo.ppEnabledLayerNames = EnabledLayers.empty() ? nullptr : EnabledLayers.data();
    InstanceInfo.enabledExtensionCount = static_cast<u32>(EnabledInstanceExtensions.size());
    InstanceInfo.ppEnabledExtensionNames =
        EnabledInstanceExtensions.empty() ? nullptr : EnabledInstanceExtensions.data();
    if (Impl->ValidationEnabled && HasDebugUtilities) {
        InstanceInfo.pNext = &DebugCreateInfo;
    }

    if (vkCreateInstance(&InstanceInfo, nullptr, &Impl->Instance) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateInstance (Vulkan 1.3) failed");
        return false;
    }
    volkLoadInstance(Impl->Instance);

    if (Impl->ValidationEnabled && HasDebugUtilities && vkCreateDebugUtilsMessengerEXT != nullptr) {
        (void)vkCreateDebugUtilsMessengerEXT(Impl->Instance, &DebugCreateInfo, nullptr, &Impl->DebugMessenger);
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
        VkPhysicalDeviceVulkan13Features Features13{};
        Features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceVulkan12Features Features12{};
        Features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        Features12.pNext = &Features13;
        VkPhysicalDeviceVulkan11Features Features11{};
        Features11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        Features11.pNext = &Features12;
        VkPhysicalDeviceFeatures2 Features2{};
        Features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        Features2.pNext = &Features11;
        vkGetPhysicalDeviceFeatures2(Candidate, &Features2);

        VkPhysicalDeviceProperties Props{};
        vkGetPhysicalDeviceProperties(Candidate, &Props);

        if (Props.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        if (Features13.dynamicRendering == VK_FALSE || Features13.synchronization2 == VK_FALSE ||
            Features12.timelineSemaphore == VK_FALSE || Features12.descriptorIndexing == VK_FALSE ||
            Features12.bufferDeviceAddress == VK_FALSE || Features12.scalarBlockLayout == VK_FALSE ||
            Features11.shaderDrawParameters == VK_FALSE || Features2.features.drawIndirectFirstInstance == VK_FALSE) {
            continue;
        }

        if (Config.EnableSwapchain) {
            u32 DeviceExtensionCount = 0;
            vkEnumerateDeviceExtensionProperties(Candidate, nullptr, &DeviceExtensionCount, nullptr);
            std::vector<VkExtensionProperties> DeviceExtensions(DeviceExtensionCount);
            if (DeviceExtensionCount > 0) {
                vkEnumerateDeviceExtensionProperties(
                    Candidate,
                    nullptr,
                    &DeviceExtensionCount,
                    DeviceExtensions.data()
                );
            }
            if (!HasExtension(DeviceExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
                continue;
            }
        }

        u32 QueueFamilyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, nullptr);
        std::vector<VkQueueFamilyProperties> QueueProps(QueueFamilyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, QueueProps.data());

        bool FoundQueue = false;
        u32 CandidateQueueFamily = 0;
        for (u32 QIndex = 0; QIndex < QueueFamilyCount; ++QIndex) {
            const VkQueueFlags RequiredFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((QueueProps[QIndex].queueFlags & RequiredFlags) != RequiredFlags) {
                continue;
            }
            if (Config.EnableSwapchain) {
                VkBool32 SupportsPresent = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(Candidate, QIndex, Impl->Surface, &SupportsPresent);
                if (SupportsPresent == VK_FALSE) {
                    continue;
                }
            }
            CandidateQueueFamily = QIndex;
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
    Impl->Properties.TimestampPeriodNs = RawProps.limits.timestampPeriod;
    Impl->Properties.MaxStorageBufferRange = static_cast<u64>(RawProps.limits.maxStorageBufferRange);

    u32 FinalQueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> FinalQueueProps(FinalQueueFamilyCount);
    if (FinalQueueFamilyCount > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount, FinalQueueProps.data());
    }
    Impl->Properties.SupportsTimestampQueries = (Impl->GraphicsQueueFamily < FinalQueueProps.size()) &&
        (FinalQueueProps[Impl->GraphicsQueueFamily].timestampValidBits > 0) && (RawProps.limits.timestampPeriod > 0.0f);

    const f32 QueuePriority = 1.0f;
    VkDeviceQueueCreateInfo QueueInfo{};
    QueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    QueueInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;
    QueueInfo.queueCount = 1;
    QueueInfo.pQueuePriorities = &QueuePriority;

    VkPhysicalDeviceVulkan13Features Supported13{};
    Supported13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features Supported12{};
    Supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Supported12.pNext = &Supported13;
    VkPhysicalDeviceVulkan11Features Supported11{};
    Supported11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Supported11.pNext = &Supported12;
    VkPhysicalDeviceFeatures2 Supported2{};
    Supported2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Supported2.pNext = &Supported11;
    vkGetPhysicalDeviceFeatures2(Impl->PhysicalDevice, &Supported2);
    const VkPhysicalDeviceFeatures& Supported10 = Supported2.features;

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
    Enable12.scalarBlockLayout = VK_TRUE;
    if (Supported12.drawIndirectCount == VK_TRUE) {
        Enable12.drawIndirectCount = VK_TRUE;
        Impl->Properties.SupportsDrawIndirectCount = true;
    }

    VkPhysicalDeviceVulkan11Features Enable11{};
    Enable11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Enable11.pNext = &Enable12;
    if (Supported11.shaderDrawParameters == VK_TRUE) {
        Enable11.shaderDrawParameters = VK_TRUE;
    }

    VkPhysicalDeviceFeatures Enable10{};
    if (Supported10.fillModeNonSolid == VK_TRUE) {
        Enable10.fillModeNonSolid = VK_TRUE;
        Impl->Properties.SupportsWireframe = true;
    }
    if (Supported10.multiDrawIndirect == VK_TRUE) {
        Enable10.multiDrawIndirect = VK_TRUE;
        Impl->Properties.SupportsMultiDrawIndirect = true;
    }
    if (Supported10.drawIndirectFirstInstance == VK_TRUE) {
        Enable10.drawIndirectFirstInstance = VK_TRUE;
    }
    if (Supported10.samplerAnisotropy == VK_TRUE) {
        Enable10.samplerAnisotropy = VK_TRUE;
        Impl->Properties.SupportsSamplerAnisotropy = true;
        Impl->Properties.MaxSamplerAnisotropy = RawProps.limits.maxSamplerAnisotropy;
    }
    if (Supported10.depthClamp == VK_TRUE) {
        Enable10.depthClamp = VK_TRUE;
        Impl->Properties.SupportsDepthClamp = true;
    }
    if (Supported10.imageCubeArray == VK_TRUE) {
        Enable10.imageCubeArray = VK_TRUE;
    }

    std::vector<const char*> EnabledDeviceExtensions;
    if (Config.EnableSwapchain) {
        EnabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkDeviceCreateInfo DeviceInfo{};
    DeviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DeviceInfo.pNext = &Enable11;
    DeviceInfo.queueCreateInfoCount = 1;
    DeviceInfo.pQueueCreateInfos = &QueueInfo;
    DeviceInfo.pEnabledFeatures = &Enable10;
    DeviceInfo.enabledExtensionCount = static_cast<u32>(EnabledDeviceExtensions.size());
    DeviceInfo.ppEnabledExtensionNames = EnabledDeviceExtensions.empty() ? nullptr : EnabledDeviceExtensions.data();

    if (vkCreateDevice(Impl->PhysicalDevice, &DeviceInfo, nullptr, &Impl->LogicalDevice) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateDevice failed");
        Shutdown();
        return false;
    }
    volkLoadDevice(Impl->LogicalDevice);
    vkGetDeviceQueue(Impl->LogicalDevice, Impl->GraphicsQueueFamily, 0, &Impl->GraphicsQueue);

    // Initialize VMA with Volk dynamic entry points and Buffer Device Address support.
    VmaVulkanFunctions VmaFunctions{};
    VmaFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo AllocationInfo{};
    AllocationInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    AllocationInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocationInfo.physicalDevice = Impl->PhysicalDevice;
    AllocationInfo.device = Impl->LogicalDevice;
    AllocationInfo.instance = Impl->Instance;
    AllocationInfo.pVulkanFunctions = &VmaFunctions;

    if (vmaCreateAllocator(&AllocationInfo, &Impl->Allocator) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vmaCreateAllocator failed");
        Shutdown();
        return false;
    }

    // Immediate command pool + command buffer + fence + timeline semaphore.
    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    PoolInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;

    if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Impl->ImmediatePool) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkCommandBufferAllocateInfo CommandAllocateInfo{};
    CommandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    CommandAllocateInfo.commandPool = Impl->ImmediatePool;
    CommandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    CommandAllocateInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(Impl->LogicalDevice, &CommandAllocateInfo, &Impl->ImmediateCommand) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkFenceCreateInfo ImmediateFenceInfo{};
    ImmediateFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(Impl->LogicalDevice, &ImmediateFenceInfo, nullptr, &Impl->ImmediateFence) != VK_SUCCESS) {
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
    if (vkCreateSemaphore(Impl->LogicalDevice, &TimelineInfo, nullptr, &Impl->TimelineSemaphore) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    // Per-frame-in-flight pools & sync primitives.
    for (FrameSyncSlot& Frame : Impl->Frames) {
        if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Frame.CommandPool) != VK_SUCCESS) {
            Shutdown();
            return false;
        }
        VkCommandBufferAllocateInfo FrameCommandAllocateInfo = CommandAllocateInfo;
        FrameCommandAllocateInfo.commandPool = Frame.CommandPool;
        if (vkAllocateCommandBuffers(Impl->LogicalDevice, &FrameCommandAllocateInfo, &Frame.CommandBuffer) !=
            VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkFenceCreateInfo SignaledFenceInfo{};
        SignaledFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        SignaledFenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(Impl->LogicalDevice, &SignaledFenceInfo, nullptr, &Frame.InFlightFence) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkSemaphoreCreateInfo BinarySemaphoreInfo{};
        BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(Impl->LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore) !=
            VK_SUCCESS) {
            Shutdown();
            return false;
        }

        if (Impl->Properties.SupportsTimestampQueries) {
            VkQueryPoolCreateInfo QueryInfo{};
            QueryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            QueryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            QueryInfo.queryCount = FrameSyncSlot::MaxTimestampQueries;
            if (vkCreateQueryPool(Impl->LogicalDevice, &QueryInfo, nullptr, &Frame.TimestampPool) != VK_SUCCESS) {
                Frame.TimestampPool = VK_NULL_HANDLE;
                Impl->Properties.SupportsTimestampQueries = false;
            }
        }
    }

    // Global Bindless Descriptor Set (Set 0):
    // Binding 0 = Sampler2D[], Binding 1 = StorageBuffer[], Binding 2 = SamplerCube[],
    // Binding 3 = Sampler2DArrayShadow[], Binding 4 = Sampler2DArray[].
    const u32 TotalSafeSamplers = std::max<u32>(64u, Props12.maxPerStageDescriptorUpdateAfterBindSamplers / 2u);
    const u32 MaxSafeBuffers = std::max<u32>(64u, Props12.maxPerStageDescriptorUpdateAfterBindStorageBuffers / 2u);

    Impl->MaxBindlessTextures = std::min<u32>(4096u, (TotalSafeSamplers * 3u) / 4u);
    const u32 RemainingSamplers = std::max<u32>(16u, TotalSafeSamplers - Impl->MaxBindlessTextures);
    Impl->MaxBindlessCubemaps = std::min<u32>(256u, std::max<u32>(8u, RemainingSamplers / 2u));
    Impl->MaxBindlessShadowArrays = std::min<u32>(128u, std::max<u32>(4u, RemainingSamplers / 4u));
    Impl->MaxBindlessTextureArrays = std::min<u32>(128u, std::max<u32>(4u, RemainingSamplers / 4u));
    Impl->MaxBindlessBuffers = std::min<u32>(2048u, MaxSafeBuffers);

    const VkShaderStageFlags AllBindlessStages = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

    std::array<VkDescriptorSetLayoutBinding, 5> BindlessBindings{};
    BindlessBindings[0] = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessTextures,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[1] = {
        .binding = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = Impl->MaxBindlessBuffers,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[2] = {
        .binding = 2,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessCubemaps,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[3] = {
        .binding = 3,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessShadowArrays,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[4] = {
        .binding = 4,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessTextureArrays,
        .stageFlags = AllBindlessStages,
    };

    const VkDescriptorBindingFlags BindlessFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const std::array<VkDescriptorBindingFlags, 5> BindingFlagsArray = {
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
    };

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

    if (vkCreateDescriptorSetLayout(Impl->LogicalDevice, &SetLayoutInfo, nullptr, &Impl->BindlessLayout) !=
        VK_SUCCESS) {
        Shutdown();
        return false;
    }

    const u32 CombinedSamplerPoolTotal = Impl->MaxBindlessTextures + Impl->MaxBindlessCubemaps +
        Impl->MaxBindlessShadowArrays + Impl->MaxBindlessTextureArrays;

    const std::array<VkDescriptorPoolSize, 2> PoolSizes = {
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = CombinedSamplerPoolTotal,
        },
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = Impl->MaxBindlessBuffers,
        },
    };

    VkDescriptorPoolCreateInfo DescriptorPoolInfo{};
    DescriptorPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    DescriptorPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    DescriptorPoolInfo.maxSets = 1;
    DescriptorPoolInfo.poolSizeCount = static_cast<u32>(PoolSizes.size());
    DescriptorPoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(Impl->LogicalDevice, &DescriptorPoolInfo, nullptr, &Impl->BindlessPool) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    VkDescriptorSetAllocateInfo DescriptorAllocator{};
    DescriptorAllocator.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    DescriptorAllocator.descriptorPool = Impl->BindlessPool;
    DescriptorAllocator.descriptorSetCount = 1;
    DescriptorAllocator.pSetLayouts = &Impl->BindlessLayout;

    if (vkAllocateDescriptorSets(Impl->LogicalDevice, &DescriptorAllocator, &Impl->BindlessSet) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    if (Config.EnableSwapchain) {
        const u32 InitialWidth = Config.TargetPlatform->GetWindowWidth();
        const u32 InitialHeight = Config.TargetPlatform->GetWindowHeight();
        if (!CreateOrRecreateSwapchain(*Impl, InitialWidth, InitialHeight)) {
            Shutdown();
            return false;
        }
    }

    Impl->Initialized = true;
    PLANA_LOG_INFO(
        "RHI",
        "Initialized Vulkan {}.{}.{} on '{}' (validation={}, swapchain={})",
        Impl->Properties.ApiVersionMajor,
        Impl->Properties.ApiVersionMinor,
        Impl->Properties.ApiVersionPatch,
        Impl->Properties.DeviceName,
        Impl->ValidationEnabled,
        Impl->Swapchain != VK_NULL_HANDLE
    );
    return true;
}

void Device::Shutdown() {
    if (!Impl) {
        return;
    }

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        (void)vkDeviceWaitIdle(Impl->LogicalDevice);
        (void)FlushDeferredGarbage(*Impl, UINT64_MAX, true);
    }

    for (ComputePipelineSlot& Slot : Impl->ComputePipelines) {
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
    Impl->ComputePipelines.clear();
    Impl->FreeComputePipelineIndices.clear();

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
            for (SubresourceImageView& Sub : Slot.SubViews) {
                if (Sub.View != VK_NULL_HANDLE) {
                    vkDestroyImageView(Impl->LogicalDevice, Sub.View, nullptr);
                }
            }
            Slot.SubViews.clear();
            if (Slot.DepthOnlySampleView != VK_NULL_HANDLE) {
                vkDestroyImageView(Impl->LogicalDevice, Slot.DepthOnlySampleView, nullptr);
                Slot.DepthOnlySampleView = VK_NULL_HANDLE;
            }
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
            Impl->ImmediateCommand = VK_NULL_HANDLE;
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
    Impl->FreeBindlessTextureSlots.clear();
    Impl->BindlessTextureAlive.clear();
    Impl->NextBindlessBufferSlot = 0;
    Impl->FreeBindlessBufferSlots.clear();
    Impl->BindlessBufferAlive.clear();
    Impl->NextBindlessCubemapSlot = 0;
    Impl->FreeBindlessCubemapSlots.clear();
    Impl->BindlessCubemapAlive.clear();
    Impl->NextBindlessShadowArraySlot = 0;
    Impl->FreeBindlessShadowArraySlots.clear();
    Impl->BindlessShadowArrayAlive.clear();
    Impl->NextBindlessTextureArraySlot = 0;
    Impl->FreeBindlessTextureArraySlots.clear();
    Impl->BindlessTextureArrayAlive.clear();
    Impl->PendingDeletions.clear();
    Impl->PendingBindlessFrees.clear();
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

BufferHandle Device::CreateBuffer(const BufferDescription& Description) {
    if (!IsInitialized() || Description.SizeBytes == 0) {
        return {};
    }

    VkBufferCreateInfo BufferInfo{};
    BufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufferInfo.size = Description.SizeBytes;
    BufferInfo.usage = ToVkBufferUsage(Description.Usage);
    if (Description.Memory == MemoryUsage::GpuOnly) {
        BufferInfo.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo AllocationCreateInfo{};
    switch (Description.Memory) {
        case MemoryUsage::CpuToGpu:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocationCreateInfo.flags =
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuToCpu:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocationCreateInfo.flags =
                VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case MemoryUsage::GpuOnly:
        default:
            AllocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            break;
    }

    VkBuffer NativeBuffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocationInfo{};
    if (vmaCreateBuffer(
            Impl->Allocator,
            &BufferInfo,
            &AllocationCreateInfo,
            &NativeBuffer,
            &Allocation,
            &AllocationInfo
        ) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vmaCreateBuffer failed ({} bytes)", Description.SizeBytes);
        return {};
    }

    VkDeviceAddress DeviceAddress = 0;
    if (HasBufferUsage(Description.Usage, BufferUsage::ShaderDeviceAddress)) {
        VkBufferDeviceAddressInfo AddressInfo{};
        AddressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddressInfo.buffer = NativeBuffer;
        DeviceAddress = vkGetBufferDeviceAddress(Impl->LogicalDevice, &AddressInfo);
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeBufferIndices.empty()) {
        SlotIndex = Impl->FreeBufferIndices.back();
        Impl->FreeBufferIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Buffers.size());
        Impl->Buffers.emplace_back();
    }

    BufferSlot& Slot = Impl->Buffers[SlotIndex];
    Slot.Buffer = NativeBuffer;
    Slot.Allocation = Allocation;
    Slot.AllocationInfo = AllocationInfo;
    Slot.Description = Description;
    Slot.DeviceAddress = DeviceAddress;
    Slot.Alive = true;
    return BufferHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Buffer;
    Entry.Buffer = Slot.Buffer;
    Entry.Allocation = Slot.Allocation;

    Slot.Buffer = VK_NULL_HANDLE;
    Slot.Allocation = VK_NULL_HANDLE;
    Slot.DeviceAddress = 0;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeBufferIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

void* Device::MapBuffer(BufferHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Buffers.size()) {
        return nullptr;
    }
    BufferSlot& Slot = Impl->Buffers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return nullptr;
    }
    if (Slot.AllocationInfo.pMappedData != nullptr) {
        return Slot.AllocationInfo.pMappedData;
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
    if (Slot.Description.Memory == MemoryUsage::CpuToGpu) {
        (void)vmaFlushAllocation(Impl->Allocator, Slot.Allocation, 0, VK_WHOLE_SIZE);
    }
    if (Slot.AllocationInfo.pMappedData == nullptr) {
        vmaUnmapMemory(Impl->Allocator, Slot.Allocation);
    }
}

bool Device::UploadBufferData(
    BufferHandle DestinationBuffer,
    const void* Data,
    usize SizeBytes,
    usize DestinationOffsetBytes
) {
    PLANA_PROFILE_SCOPE("Rhi::UploadBufferData");
    const BufferSlot* DestinationSlot = Impl->FindBuffer(DestinationBuffer);
    if (DestinationSlot == nullptr || Data == nullptr || SizeBytes == 0 ||
        DestinationOffsetBytes + SizeBytes > DestinationSlot->Description.SizeBytes) {
        return false;
    }

    if (DestinationSlot->Description.Memory != MemoryUsage::GpuOnly) {
        void* Ptr = MapBuffer(DestinationBuffer);
        if (Ptr == nullptr) {
            return false;
        }
        std::memcpy(static_cast<u8*>(Ptr) + DestinationOffsetBytes, Data, SizeBytes);
        (void)vmaFlushAllocation(Impl->Allocator, DestinationSlot->Allocation, DestinationOffsetBytes, SizeBytes);
        UnmapBuffer(DestinationBuffer);
        return true;
    }

    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = BufferUsage::StagingSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientUploadStaging",
        }
    );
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

    const ResourceState PostUploadState =
        HasBufferUsage(DestinationSlot->Description.Usage, BufferUsage::Vertex | BufferUsage::Index)
        ? ResourceState::VertexAndIndexBuffer
        : ResourceState::ShaderRead;
    const bool Ok = ImmediateSubmit([&](CommandList& Command) {
        Command.CopyBuffer(Staging, DestinationBuffer, SizeBytes, 0, DestinationOffsetBytes);
        Command.BufferTransition(DestinationBuffer, ResourceState::TransferDestination, PostUploadState);
    });
    DestroyBuffer(Staging);
    return Ok;
}

bool Device::ReadbackBufferData(BufferHandle SourceBuffer, void* OutData, usize SizeBytes, usize SourceOffsetBytes) {
    const BufferSlot* SourceSlot = Impl->FindBuffer(SourceBuffer);
    if (SourceSlot == nullptr || OutData == nullptr || SizeBytes == 0 ||
        SourceOffsetBytes + SizeBytes > SourceSlot->Description.SizeBytes) {
        return false;
    }

    void* Ptr = MapBuffer(SourceBuffer);
    if (Ptr == nullptr) {
        return false;
    }
    (void)vmaInvalidateAllocation(Impl->Allocator, SourceSlot->Allocation, SourceOffsetBytes, SizeBytes);
    std::memcpy(OutData, static_cast<const u8*>(Ptr) + SourceOffsetBytes, SizeBytes);
    UnmapBuffer(SourceBuffer);
    return true;
}

u64 Device::GetBufferDeviceAddress(BufferHandle Handle) const noexcept {
    const BufferSlot* Slot = Impl->FindBuffer(Handle);
    return Slot != nullptr ? static_cast<u64>(Slot->DeviceAddress) : 0ULL;
}

u64 Device::GetBufferSize(BufferHandle Handle) const noexcept {
    const BufferSlot* Slot = Impl->FindBuffer(Handle);
    return Slot != nullptr ? Slot->Description.SizeBytes : 0ULL;
}

TextureHandle Device::CreateTexture(const TextureDescription& Description) {
    if (!IsInitialized() || Description.Width == 0 || Description.Height == 0 || Description.Depth == 0) {
        return {};
    }

    const VkFormat NativeFormat = ToVkFormat(Description.PixelFormat);
    if (NativeFormat == VK_FORMAT_UNDEFINED) {
        return {};
    }

    const bool IsCube = (Description.Dimension == TextureDimension::TextureCube);
    const bool Is3D = (Description.Dimension == TextureDimension::Texture3D || Description.Depth > 1);
    const u32 EffectiveLayers = IsCube ? 6u : (Is3D ? 1u : std::max<u32>(1u, Description.ArrayLayers));

    VkImageCreateInfo ImageInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = IsCube ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) : 0u,
        .imageType = Is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = NativeFormat,
        .extent =
            {
                .width = Description.Width,
                .height = Description.Height,
                .depth = Is3D ? Description.Depth : 1u,
            },
        .mipLevels = std::max<u32>(1u, Description.MipLevels),
        .arrayLayers = EffectiveLayers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = ToVkImageUsage(Description.Usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    VmaAllocationCreateInfo AllocationInfo{};
    AllocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    VkImage Image = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    if (vmaCreateImage(Impl->Allocator, &ImageInfo, &AllocationInfo, &Image, &Allocation, nullptr) != VK_SUCCESS) {
        PLANA_LOG_ERROR(
            "RHI",
            "vmaCreateImage failed ({}x{}x{})",
            Description.Width,
            Description.Height,
            EffectiveLayers
        );
        return {};
    }

    VkImageAspectFlags Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    if (HasStencilAspect(Description.PixelFormat)) {
        Aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    } else if (IsDepthFormat(Description.PixelFormat)) {
        Aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    }

    VkImageViewType ViewType = VK_IMAGE_VIEW_TYPE_2D;
    if (IsCube) {
        ViewType = VK_IMAGE_VIEW_TYPE_CUBE;
    } else if (Is3D) {
        ViewType = VK_IMAGE_VIEW_TYPE_3D;
    } else if (Description.Dimension == TextureDimension::Texture2DArray || EffectiveLayers > 1u) {
        ViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    }

    VkImageViewCreateInfo ViewInfo{};
    ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ViewInfo.image = Image;
    ViewInfo.viewType = ViewType;
    ViewInfo.format = NativeFormat;
    ViewInfo.subresourceRange.aspectMask = Aspect;
    ViewInfo.subresourceRange.baseMipLevel = 0;
    ViewInfo.subresourceRange.levelCount = ImageInfo.mipLevels;
    ViewInfo.subresourceRange.baseArrayLayer = 0;
    ViewInfo.subresourceRange.layerCount = EffectiveLayers;

    VkImageView View = VK_NULL_HANDLE;
    if (vkCreateImageView(Impl->LogicalDevice, &ViewInfo, nullptr, &View) != VK_SUCCESS) {
        vmaDestroyImage(Impl->Allocator, Image, Allocation);
        return {};
    }

    // Combined depth/stencil images must be sampled through a single-aspect (depth-only) view.
    VkImageView DepthOnlySampleView = VK_NULL_HANDLE;
    if (HasStencilAspect(Description.PixelFormat) && HasTextureUsage(Description.Usage, TextureUsage::Sampled)) {
        VkImageViewCreateInfo DepthViewInfo = ViewInfo;
        DepthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (vkCreateImageView(Impl->LogicalDevice, &DepthViewInfo, nullptr, &DepthOnlySampleView) != VK_SUCCESS) {
            vkDestroyImageView(Impl->LogicalDevice, View, nullptr);
            vmaDestroyImage(Impl->Allocator, Image, Allocation);
            return {};
        }
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeTextureIndices.empty()) {
        SlotIndex = Impl->FreeTextureIndices.back();
        Impl->FreeTextureIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Textures.size());
        Impl->Textures.emplace_back();
    }

    TextureSlot& Slot = Impl->Textures[SlotIndex];
    Slot.Image = Image;
    Slot.View = View;
    Slot.DepthOnlySampleView = DepthOnlySampleView;
    Slot.SubViews.clear();
    Slot.Allocation = Allocation;
    Slot.Description = Description;
    Slot.Description.MipLevels = ImageInfo.mipLevels;
    Slot.Description.ArrayLayers = EffectiveLayers;
    if (Is3D) {
        Slot.Description.Dimension = TextureDimension::Texture3D;
    }
    Slot.NativeFormat = NativeFormat;
    Slot.AspectMask = Aspect;
    Slot.Alive = true;
    return TextureHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyTexture(TextureHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Textures.size()) {
        return;
    }
    TextureSlot& Slot = Impl->Textures[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Texture;
    Entry.Image = Slot.Image;
    Entry.MainView = Slot.View;
    Entry.Allocation = Slot.Allocation;
    Entry.ExtraViews.reserve(Slot.SubViews.size());
    for (const SubresourceImageView& Sub : Slot.SubViews) {
        if (Sub.View != VK_NULL_HANDLE) {
            Entry.ExtraViews.push_back(Sub.View);
        }
    }

    if (Slot.DepthOnlySampleView != VK_NULL_HANDLE) {
        Entry.ExtraViews.push_back(Slot.DepthOnlySampleView);
    }

    Slot.SubViews.clear();
    Slot.View = VK_NULL_HANDLE;
    Slot.DepthOnlySampleView = VK_NULL_HANDLE;
    Slot.Image = VK_NULL_HANDLE;
    Slot.Allocation = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeTextureIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

bool Device::UploadTextureData(
    TextureHandle DestinationTexture,
    const void* Pixels,
    usize SizeBytes,
    ResourceState FinalState
) {
    const std::array<TextureUploadSlice, 1> Slices = {{
        {.MipLevel = 0, .ArrayLayer = 0, .Pixels = Pixels, .SizeBytes = SizeBytes},
    }};
    return UploadTextureSubresources(DestinationTexture, Slices, FinalState);
}

bool Device::UploadTextureSubresources(
    TextureHandle DestinationTexture,
    std::span<const TextureUploadSlice> Slices,
    ResourceState FinalState
) {
    PLANA_PROFILE_SCOPE("Rhi::UploadTextureSubresources");
    const TextureSlot* DestinationSlot = Impl->FindTexture(DestinationTexture);
    if (DestinationSlot == nullptr || Slices.empty()) {
        return false;
    }

    const u32 BytesPerPixel = GetFormatBytesPerPixel(DestinationSlot->Description.PixelFormat);
    if (BytesPerPixel == 0) {
        return false;
    }
    // Satisfies both optimalBufferCopyOffsetAlignment (16B) and 12-byte RGB32Float texel alignment.
    constexpr u64 SliceAlignment = 48ULL;
    const auto AlignSliceOffset = [](u64 Offset) noexcept -> u64 {
        const u64 Remainder = Offset % SliceAlignment;
        return Remainder == 0ULL ? Offset : (Offset + (SliceAlignment - Remainder));
    };

    u64 TotalBytes = 0;
    for (const TextureUploadSlice& Slice : Slices) {
        if (Slice.Pixels == nullptr || Slice.SizeBytes == 0 ||
            Slice.MipLevel >= DestinationSlot->Description.MipLevels || Slice.MipLevel >= 32u ||
            Slice.ArrayLayer >= DestinationSlot->Description.ArrayLayers) {
            return false;
        }
        const u32 MipW = std::max(1u, DestinationSlot->Description.Width >> Slice.MipLevel);
        const u32 MipH = std::max(1u, DestinationSlot->Description.Height >> Slice.MipLevel);
        const u32 MipD = (DestinationSlot->Description.Dimension == TextureDimension::Texture3D)
            ? std::max(1u, DestinationSlot->Description.Depth >> Slice.MipLevel)
            : 1u;
        const u64 ExpectedBytes =
            static_cast<u64>(MipW) * static_cast<u64>(MipH) * static_cast<u64>(MipD) * BytesPerPixel;
        if (Slice.SizeBytes < ExpectedBytes) {
            return false;
        }
        TotalBytes = AlignSliceOffset(TotalBytes);
        TotalBytes += Slice.SizeBytes;
    }

    const BufferHandle Staging = CreateBuffer(
        BufferDescription{
            .SizeBytes = TotalBytes,
            .Usage = BufferUsage::StagingSource,
            .Memory = MemoryUsage::CpuToGpu,
            .DebugName = "TransientTextureSubresourceStaging",
        }
    );
    if (!Staging.IsValid()) {
        return false;
    }

    void* MappedPtr = MapBuffer(Staging);
    if (MappedPtr == nullptr) {
        DestroyBuffer(Staging);
        return false;
    }

    std::vector<u64> Offsets;
    Offsets.reserve(Slices.size());
    u64 RunningOffset = 0;
    for (const TextureUploadSlice& Slice : Slices) {
        RunningOffset = AlignSliceOffset(RunningOffset);
        Offsets.push_back(RunningOffset);
        std::memcpy(static_cast<u8*>(MappedPtr) + RunningOffset, Slice.Pixels, Slice.SizeBytes);
        RunningOffset += Slice.SizeBytes;
    }

    const BufferSlot* StagingSlot = Impl->FindBuffer(Staging);
    (void)vmaFlushAllocation(Impl->Allocator, StagingSlot->Allocation, 0, TotalBytes);
    UnmapBuffer(Staging);

    const bool Ok = ImmediateSubmit([&](CommandList& Command) {
        Command.TextureTransition(DestinationTexture, ResourceState::Undefined, ResourceState::TransferDestination);
        for (usize Index = 0; Index < Slices.size(); ++Index) {
            Command.CopyBufferToTextureSubresource(
                Staging,
                Offsets[Index],
                DestinationTexture,
                Slices[Index].MipLevel,
                Slices[Index].ArrayLayer
            );
        }
        Command.TextureTransition(DestinationTexture, ResourceState::TransferDestination, FinalState);
    });

    DestroyBuffer(Staging);
    return Ok;
}

TextureDescription Device::GetTextureDescription(TextureHandle Handle) const {
    const TextureSlot* Slot = Impl->FindTexture(Handle);
    return Slot != nullptr ? Slot->Description : TextureDescription{};
}

SamplerHandle Device::CreateSampler(const SamplerDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }

    VkSamplerCreateInfo SamplerInfo{};
    SamplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    SamplerInfo.magFilter = Description.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SamplerInfo.minFilter = Description.LinearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    SamplerInfo.mipmapMode =
        Description.LinearMipFilter ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;

    VkSamplerAddressMode AddressMode = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (Description.AddressBorderWhite) {
        AddressMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        SamplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    } else if (Description.AddressClamp) {
        AddressMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
    SamplerInfo.addressModeU = AddressMode;
    SamplerInfo.addressModeV = AddressMode;
    SamplerInfo.addressModeW = AddressMode;
    SamplerInfo.minLod = Description.MinLod;
    SamplerInfo.maxLod = Description.MaxLod;

    if (Description.MaxAnisotropy > 1.0f && Impl->Properties.SupportsSamplerAnisotropy) {
        SamplerInfo.anisotropyEnable = VK_TRUE;
        SamplerInfo.maxAnisotropy = std::min(Description.MaxAnisotropy, Impl->Properties.MaxSamplerAnisotropy);
    }

    if (Description.CompareEnable) {
        SamplerInfo.compareEnable = VK_TRUE;
        SamplerInfo.compareOp = ToVkCompareOp(Description.Compare);
    }

    VkSampler Sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(Impl->LogicalDevice, &SamplerInfo, nullptr, &Sampler) != VK_SUCCESS) {
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeSamplerIndices.empty()) {
        SlotIndex = Impl->FreeSamplerIndices.back();
        Impl->FreeSamplerIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Samplers.size());
        Impl->Samplers.emplace_back();
    }

    SamplerSlot& Slot = Impl->Samplers[SlotIndex];
    Slot.Sampler = Sampler;
    Slot.Description = Description;
    Slot.Alive = true;
    return SamplerHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroySampler(SamplerHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Samplers.size()) {
        return;
    }
    SamplerSlot& Slot = Impl->Samplers[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Sampler;
    Entry.Sampler = Slot.Sampler;

    Slot.Sampler = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeSamplerIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

ShaderHandle Device::CreateShader(
    std::span<const u32> SpirvWords,
    ShaderStage Stage,
    std::string_view EntryPoint,
    std::string_view DebugName
) {
    if (!IsInitialized() || SpirvWords.empty()) {
        return {};
    }

    VkShaderModuleCreateInfo ModuleInfo{};
    ModuleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ModuleInfo.codeSize = SpirvWords.size() * sizeof(u32);
    ModuleInfo.pCode = SpirvWords.data();

    VkShaderModule Module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(Impl->LogicalDevice, &ModuleInfo, nullptr, &Module) != VK_SUCCESS) {
        PLANA_LOG_ERROR("RHI", "vkCreateShaderModule failed for '{}'", DebugName);
        return {};
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeShaderIndices.empty()) {
        SlotIndex = Impl->FreeShaderIndices.back();
        Impl->FreeShaderIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->Shaders.size());
        Impl->Shaders.emplace_back();
    }

    ShaderSlot& Slot = Impl->Shaders[SlotIndex];
    Slot.Module = Module;
    Slot.Stage = Stage;
    Slot.EntryPoint = EntryPoint.empty() ? "main" : std::string(EntryPoint);
    Slot.DebugName = std::string(DebugName);
    Slot.Alive = true;
    return ShaderHandle{.Index = SlotIndex, .Generation = Slot.Generation};
}

void Device::DestroyShader(ShaderHandle Handle) {
    if (!IsInitialized() || !Handle.IsValid() || Handle.Index >= Impl->Shaders.size()) {
        return;
    }
    ShaderSlot& Slot = Impl->Shaders[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation) {
        return;
    }

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::Shader;
    Entry.ShaderModule = Slot.Module;

    Slot.Module = VK_NULL_HANDLE;
    Slot.Alive = false;
    ++Slot.Generation;
    if (Slot.Generation == 0) {
        Slot.Generation = 1;
    }
    Impl->FreeShaderIndices.push_back(Handle.Index);

    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
GraphicsPipelineHandle Device::CreateGraphicsPipeline(const GraphicsPipelineDescription& Description) {
    if (!IsInitialized()) {
        return {};
    }
    if (Description.Wireframe && !Impl->Properties.SupportsWireframe) {
        PLANA_LOG_WARN("RHI", "Pipeline '{}' needs wireframe rasterization (fillModeNonSolid)", Description.DebugName);
        return {};
    }

    const ShaderSlot* Vs = Impl->FindShader(Description.VertexShader);
    const ShaderSlot* Fs =
        Description.FragmentShader.IsValid() ? Impl->FindShader(Description.FragmentShader) : nullptr;
    if (Vs == nullptr || (Description.FragmentShader.IsValid() && Fs == nullptr)) {
        PLANA_LOG_ERROR("RHI", "CreateGraphicsPipeline requires valid shader handles");
        return {};
    }

    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    PushRange.offset = 0;
    PushRange.size = Description.PushConstantBytes;

    VkPipelineLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    LayoutInfo.setLayoutCount = 1;
    LayoutInfo.pSetLayouts = &Impl->BindlessLayout;
    if (Description.PushConstantBytes > 0) {
        LayoutInfo.pushConstantRangeCount = 1;
        LayoutInfo.pPushConstantRanges = &PushRange;
    }

    VkPipelineLayout Layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(Impl->LogicalDevice, &LayoutInfo, nullptr, &Layout) != VK_SUCCESS) {
        return {};
    }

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

    VkPipelineRasterizationStateCreateInfo Raster{};
    Raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    Raster.depthClampEnable =
        (Description.DepthClampEnable && Impl->Properties.SupportsDepthClamp) ? VK_TRUE : VK_FALSE;
    Raster.rasterizerDiscardEnable = VK_FALSE;
    Raster.polygonMode = Description.Wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    Raster.cullMode = ToVkCullMode(Description.Cull);
    Raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    Raster.depthBiasEnable = Description.DepthBiasEnable ? VK_TRUE : VK_FALSE;
    Raster.depthBiasConstantFactor = Description.DepthBiasConstantFactor;
    Raster.depthBiasSlopeFactor = Description.DepthBiasSlopeFactor;
    Raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo Multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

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

    std::vector<VkFormat> ColorFormats;
    std::vector<VkPipelineColorBlendAttachmentState> BlendAttachments;
    ColorFormats.reserve(Description.ColorAttachmentFormats.size());
    BlendAttachments.reserve(Description.ColorAttachmentFormats.size());
    for (Format ColorFormat : Description.ColorAttachmentFormats) {
        ColorFormats.push_back(ToVkFormat(ColorFormat));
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
        BlendAttachments.push_back(BlendAttachment);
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
        PLANA_LOG_ERROR("RHI", "vkCreateGraphicsPipelines failed for '{}'", Description.DebugName);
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
        PLANA_LOG_ERROR("RHI", "CreateComputePipeline requires a valid compute shader");
        return {};
    }

    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    PushRange.offset = 0;
    PushRange.size = Description.PushConstantBytes;

    VkPipelineLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    LayoutInfo.setLayoutCount = 1;
    LayoutInfo.pSetLayouts = &Impl->BindlessLayout;
    if (Description.PushConstantBytes > 0) {
        LayoutInfo.pushConstantRangeCount = 1;
        LayoutInfo.pPushConstantRanges = &PushRange;
    }

    VkPipelineLayout Layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(Impl->LogicalDevice, &LayoutInfo, nullptr, &Layout) != VK_SUCCESS) {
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
        PLANA_LOG_ERROR("RHI", "vkCreateComputePipelines failed for '{}'", Description.DebugName);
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

u32 Device::RegisterBindlessTexture(TextureHandle Texture, SamplerHandle Sampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(Texture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessTextureSlots.empty()) {
        Index = Impl->FreeBindlessTextureSlots.back();
        Impl->FreeBindlessTextureSlots.pop_back();
    } else if (Impl->NextBindlessTextureSlot < Impl->MaxBindlessTextures) {
        Index = Impl->NextBindlessTextureSlot++;
        Impl->BindlessTextureAlive.resize(Impl->NextBindlessTextureSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessTextureAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->GetSampledView();
    ImageInfo.imageLayout = FoundTexture->GetSampledLayout();

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UpdateBindlessTexture(u32 BindlessIndex, TextureHandle Texture, SamplerHandle Sampler) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessTextureSlot) {
        return;
    }
    const TextureSlot* FoundTexture = Impl->FindTexture(Texture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return;
    }

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->GetSampledView();
    ImageInfo.imageLayout = FoundTexture->GetSampledLayout();

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = BindlessIndex;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
}

void Device::UnregisterBindlessTexture(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessTextureSlot ||
        BindlessIndex >= Impl->BindlessTextureAlive.size() || Impl->BindlessTextureAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessTextureAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessTextureSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::Texture2D,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessStorageBuffer(BufferHandle Buffer) {
    const BufferSlot* FoundBuffer = Impl->FindBuffer(Buffer);
    if (FoundBuffer == nullptr) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessBufferSlots.empty()) {
        Index = Impl->FreeBindlessBufferSlots.back();
        Impl->FreeBindlessBufferSlots.pop_back();
    } else if (Impl->NextBindlessBufferSlot < Impl->MaxBindlessBuffers) {
        Index = Impl->NextBindlessBufferSlot++;
        Impl->BindlessBufferAlive.resize(Impl->NextBindlessBufferSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessBufferAlive[Index] = 1u;

    VkDescriptorBufferInfo BufferInfo{};
    BufferInfo.buffer = FoundBuffer->Buffer;
    BufferInfo.offset = 0;
    const u64 MaxStorageRange = std::max<u64>(1ULL, Impl->Properties.MaxStorageBufferRange);
    BufferInfo.range = std::min(FoundBuffer->Description.SizeBytes, MaxStorageRange);

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 1;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Write.pBufferInfo = &BufferInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessStorageBuffer(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessBufferSlot ||
        BindlessIndex >= Impl->BindlessBufferAlive.size() || Impl->BindlessBufferAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessBufferAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessBufferSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::StorageBuffer,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessCubemap(TextureHandle CubemapTexture, SamplerHandle Sampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(CubemapTexture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr ||
        FoundTexture->Description.Dimension != TextureDimension::TextureCube) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessCubemapSlots.empty()) {
        Index = Impl->FreeBindlessCubemapSlots.back();
        Impl->FreeBindlessCubemapSlots.pop_back();
    } else if (Impl->NextBindlessCubemapSlot < Impl->MaxBindlessCubemaps) {
        Index = Impl->NextBindlessCubemapSlot++;
        Impl->BindlessCubemapAlive.resize(Impl->NextBindlessCubemapSlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessCubemapAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->View;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 2;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessCubemap(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessCubemapSlot ||
        BindlessIndex >= Impl->BindlessCubemapAlive.size() || Impl->BindlessCubemapAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessCubemapAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessCubemapSlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::Cubemap,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessShadowArray(TextureHandle DepthArrayTexture, SamplerHandle ComparisonSampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(DepthArrayTexture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(ComparisonSampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr || !IsDepthFormat(FoundTexture->Description.PixelFormat) ||
        !FoundSampler->Description.CompareEnable) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessShadowArraySlots.empty()) {
        Index = Impl->FreeBindlessShadowArraySlots.back();
        Impl->FreeBindlessShadowArraySlots.pop_back();
    } else if (Impl->NextBindlessShadowArraySlot < Impl->MaxBindlessShadowArrays) {
        Index = Impl->NextBindlessShadowArraySlot++;
        Impl->BindlessShadowArrayAlive.resize(Impl->NextBindlessShadowArraySlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessShadowArrayAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->View;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 3;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessShadowArray(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessShadowArraySlot ||
        BindlessIndex >= Impl->BindlessShadowArrayAlive.size() || Impl->BindlessShadowArrayAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessShadowArrayAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessShadowArraySlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::ShadowArray,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::RegisterBindlessTextureArray(TextureHandle ArrayTexture, SamplerHandle Sampler) {
    const TextureSlot* FoundTexture = Impl->FindTexture(ArrayTexture);
    const SamplerSlot* FoundSampler = Impl->FindSampler(Sampler);
    if (FoundTexture == nullptr || FoundSampler == nullptr) {
        return InvalidBindlessIndex;
    }

    u32 Index = InvalidBindlessIndex;
    if (!Impl->FreeBindlessTextureArraySlots.empty()) {
        Index = Impl->FreeBindlessTextureArraySlots.back();
        Impl->FreeBindlessTextureArraySlots.pop_back();
    } else if (Impl->NextBindlessTextureArraySlot < Impl->MaxBindlessTextureArrays) {
        Index = Impl->NextBindlessTextureArraySlot++;
        Impl->BindlessTextureArrayAlive.resize(Impl->NextBindlessTextureArraySlot, 0u);
    } else {
        return InvalidBindlessIndex;
    }
    Impl->BindlessTextureArrayAlive[Index] = 1u;

    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = FoundSampler->Sampler;
    ImageInfo.imageView = FoundTexture->GetSampledView();
    ImageInfo.imageLayout = FoundTexture->GetSampledLayout();

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 4;
    Write.dstArrayElement = Index;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    Write.pImageInfo = &ImageInfo;

    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
    return Index;
}

void Device::UnregisterBindlessTextureArray(u32 BindlessIndex) {
    if (!IsInitialized() || BindlessIndex >= Impl->NextBindlessTextureArraySlot ||
        BindlessIndex >= Impl->BindlessTextureArrayAlive.size() ||
        Impl->BindlessTextureArrayAlive[BindlessIndex] == 0u) {
        return;
    }
    Impl->BindlessTextureArrayAlive[BindlessIndex] = 0u;
    const u64 RetireValue = Impl->GetSafeRetireTimelineValue();
    if (!Impl->FrameActive && GetCompletedTimelineValue() >= RetireValue) {
        Impl->FreeBindlessTextureArraySlots.push_back(BindlessIndex);
        ++Impl->TotalGarbageCollected;
    } else {
        Impl->PendingBindlessFrees.push_back(
            DeferredBindlessFreeEntry{
                .RetireTimelineValue = RetireValue,
                .Domain = BindlessDomain::TextureArray,
                .SlotIndex = BindlessIndex,
            }
        );
    }
}

u32 Device::CollectGarbage() {
    if (!IsInitialized() || Impl->FrameActive) {
        return 0;
    }
    return FlushDeferredGarbage(*Impl, GetCompletedTimelineValue(), false);
}

u32 Device::GetPendingDeletionCount() const noexcept {
    if (!Impl) {
        return 0;
    }
    return static_cast<u32>(Impl->PendingDeletions.size() + Impl->PendingBindlessFrees.size());
}

u32 Device::GetFreeBindlessTextureSlotCount() const noexcept {
    return Impl ? static_cast<u32>(Impl->FreeBindlessTextureSlots.size()) : 0u;
}

u32 Device::GetFreeBindlessBufferSlotCount() const noexcept {
    return Impl ? static_cast<u32>(Impl->FreeBindlessBufferSlots.size()) : 0u;
}

bool Device::ImmediateSubmit(const std::function<void(CommandList&)>& RecordFunction) {
    PLANA_PROFILE_SCOPE("Rhi::ImmediateSubmit");
    if (!IsInitialized() || !RecordFunction) {
        return false;
    }

    if (vkResetCommandPool(Impl->LogicalDevice, Impl->ImmediatePool, 0) != VK_SUCCESS) {
        return false;
    }

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(Impl->ImmediateCommand, &BeginInfo) != VK_SUCCESS) {
        return false;
    }

    CommandList Command(this, Impl->ImmediateCommand);
    RecordFunction(Command);

    if (vkEndCommandBuffer(Impl->ImmediateCommand) != VK_SUCCESS) {
        return false;
    }

    const u64 PreviousTimelineValue = Impl->NextTimelineValue;
    const u64 SignalValue = ++Impl->NextTimelineValue;

    // If an immediate transfer occurs while a frame command buffer is still open, keep any
    // resources retired during the active frame deferred until the frame itself submits & signals.
    if (Impl->FrameActive) {
        for (DeferredDeletionEntry& Item : Impl->PendingDeletions) {
            if (Item.RetireTimelineValue == SignalValue) {
                Item.RetireTimelineValue = SignalValue + 1ULL;
            }
        }
        for (DeferredBindlessFreeEntry& Item : Impl->PendingBindlessFrees) {
            if (Item.RetireTimelineValue == SignalValue) {
                Item.RetireTimelineValue = SignalValue + 1ULL;
            }
        }
    }

    VkCommandBufferSubmitInfo CommandSubmit{};
    CommandSubmit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CommandSubmit.commandBuffer = Impl->ImmediateCommand;

    VkSemaphoreSubmitInfo WaitSubmit{};
    WaitSubmit.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    WaitSubmit.semaphore = Impl->TimelineSemaphore;
    WaitSubmit.value = PreviousTimelineValue;
    WaitSubmit.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSemaphoreSubmitInfo SignalSubmit{};
    SignalSubmit.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSubmit.semaphore = Impl->TimelineSemaphore;
    SignalSubmit.value = SignalValue;
    SignalSubmit.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSubmitInfo2 Submit2{};
    Submit2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    Submit2.waitSemaphoreInfoCount = (PreviousTimelineValue > 0) ? 1u : 0u;
    Submit2.pWaitSemaphoreInfos = (PreviousTimelineValue > 0) ? &WaitSubmit : nullptr;
    Submit2.commandBufferInfoCount = 1;
    Submit2.pCommandBufferInfos = &CommandSubmit;
    Submit2.signalSemaphoreInfoCount = 1;
    Submit2.pSignalSemaphoreInfos = &SignalSubmit;

    (void)vkResetFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence);
    if (vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Impl->ImmediateFence) != VK_SUCCESS) {
        return false;
    }

    const bool WaitOk =
        vkWaitForFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    (void)CollectGarbage();
    return WaitOk;
}

bool Device::BeginFrame(CommandList& OutCommand) {
    PLANA_PROFILE_SCOPE("Rhi::BeginFrame");
    OutCommand = CommandList{};
    if (!IsInitialized() || Impl->FrameActive) {
        return false;
    }

    if (Impl->Config.EnableSwapchain && Impl->Config.TargetPlatform != nullptr) {
        const u32 WinW = Impl->Config.TargetPlatform->GetWindowWidth();
        const u32 WinH = Impl->Config.TargetPlatform->GetWindowHeight();
        if (WinW == 0 || WinH == 0) {
            return false;
        }
        if (Impl->SwapchainNeedsRecreate || WinW != Impl->SwapchainWidth || WinH != Impl->SwapchainHeight) {
            if (!ResizeSwapchain(WinW, WinH) || Impl->SwapchainWidth == 0 || Impl->SwapchainHeight == 0) {
                return false;
            }
        }
    }

    FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];
    {
        PLANA_PROFILE_SCOPE("Rhi::WaitInFlightFence");
        if (vkWaitForFences(Impl->LogicalDevice, 1, &Frame.InFlightFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
            return false;
        }
    }

    HarvestFrameTimestamps(*Impl, Frame);
    (void)CollectGarbage();

    Impl->SwapchainImageAcquired = false;
    if (Impl->Swapchain != VK_NULL_HANDLE) {
        const VkResult AcquireResult = vkAcquireNextImageKHR(
            Impl->LogicalDevice,
            Impl->Swapchain,
            UINT64_MAX,
            Frame.ImageAvailableSemaphore,
            VK_NULL_HANDLE,
            &Impl->AcquiredSwapchainImageIndex
        );
        if (AcquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
            Impl->SwapchainNeedsRecreate = true;
            return false;
        }
        if (AcquireResult != VK_SUCCESS && AcquireResult != VK_SUBOPTIMAL_KHR) {
            return false;
        }
        if (AcquireResult == VK_SUBOPTIMAL_KHR) {
            Impl->SwapchainNeedsRecreate = true;
        }
        Impl->SwapchainImageAcquired = true;
    }

    (void)vkResetCommandPool(Impl->LogicalDevice, Frame.CommandPool, 0);

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(Frame.CommandBuffer, &BeginInfo) != VK_SUCCESS) {
        if (Impl->SwapchainImageAcquired) {
            (void)vkQueueWaitIdle(Impl->GraphicsQueue);
            vkDestroySemaphore(Impl->LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
            VkSemaphoreCreateInfo BinarySemaphoreInfo{};
            BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            (void)vkCreateSemaphore(Impl->LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore);
            Impl->SwapchainImageAcquired = false;
            Impl->SwapchainNeedsRecreate = true;
        }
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
        vkCmdResetQueryPool(Frame.CommandBuffer, Frame.TimestampPool, 0, FrameSyncSlot::MaxTimestampQueries);
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Frame.TimestampPool, 0);
        Frame.NextTimestampQuery = 2;  // Reserve slot 1 for EndFrame timestamp.
    }

    Impl->FrameActive = true;
    OutCommand = CommandList(this, Frame.CommandBuffer);
    return true;
}

bool Device::EndFrame(CommandList& Command) {
    PLANA_PROFILE_SCOPE("Rhi::EndFrame");
    if (!IsInitialized() || !Impl->FrameActive || !Command.IsValid()) {
        return false;
    }

    FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];

    // Ensure swapchain image is transitioned to PRESENT_SRC_KHR even if caller submitted an empty
    // frame without BlitToSwapchain.
    if (Impl->Swapchain != VK_NULL_HANDLE && Impl->AcquiredSwapchainImageIndex < Impl->SwapchainImages.size() &&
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

        VkDependencyInfo Dependency{};
        Dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dependency.imageMemoryBarrierCount = 1;
        Dependency.pImageMemoryBarriers = &ToPresent;
        vkCmdPipelineBarrier2(Frame.CommandBuffer, &Dependency);
        Impl->SwapchainImageInitialized[Impl->AcquiredSwapchainImageIndex] = true;
    }

    if (Impl->Properties.SupportsTimestampQueries && Frame.TimestampPool != VK_NULL_HANDLE &&
        Frame.NextTimestampQuery >= 2) {
        if (Frame.OpenScopeQuery != 0xFFFFFFFFu) {
            Command.EndGpuTimestampScope();
        }
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Frame.TimestampPool, 1);
        Frame.TimestampsSubmitted = true;
        Frame.TimestampsHarvested = false;
    }

    if (vkEndCommandBuffer(Frame.CommandBuffer) != VK_SUCCESS) {
        if (Impl->SwapchainImageAcquired) {
            (void)vkQueueWaitIdle(Impl->GraphicsQueue);
            vkDestroySemaphore(Impl->LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
            VkSemaphoreCreateInfo BinarySemaphoreInfo{};
            BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            (void)vkCreateSemaphore(Impl->LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore);
            Impl->SwapchainImageAcquired = false;
            Impl->SwapchainNeedsRecreate = true;
        }
        Impl->FrameActive = false;
        return false;
    }

    const u64 PreviousTimelineValue = Impl->NextTimelineValue;
    const u64 TimelineValue = ++Impl->NextTimelineValue;
    Frame.TimelineTargetValue = TimelineValue;

    VkCommandBufferSubmitInfo CommandSubmit{};
    CommandSubmit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CommandSubmit.commandBuffer = Frame.CommandBuffer;

    std::vector<VkSemaphoreSubmitInfo> WaitSemaphores;
    std::vector<VkSemaphoreSubmitInfo> SignalSemaphores;

    if (PreviousTimelineValue > 0) {
        VkSemaphoreSubmitInfo PreviousFrameWait{};
        PreviousFrameWait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        PreviousFrameWait.semaphore = Impl->TimelineSemaphore;
        PreviousFrameWait.value = PreviousTimelineValue;
        PreviousFrameWait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        WaitSemaphores.push_back(PreviousFrameWait);
    }

    VkSemaphoreSubmitInfo TimelineSignal{};
    TimelineSignal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    TimelineSignal.semaphore = Impl->TimelineSemaphore;
    TimelineSignal.value = TimelineValue;
    TimelineSignal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    SignalSemaphores.push_back(TimelineSignal);

    VkSemaphore RenderDoneSemaphore = VK_NULL_HANDLE;
    if (Impl->Swapchain != VK_NULL_HANDLE && Impl->SwapchainImageAcquired) {
        VkSemaphoreSubmitInfo AcquireWait{};
        AcquireWait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        AcquireWait.semaphore = Frame.ImageAvailableSemaphore;
        AcquireWait.value = 0;
        AcquireWait.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        WaitSemaphores.push_back(AcquireWait);

        RenderDoneSemaphore = Impl->SwapchainRenderFinishedSemaphores[Impl->AcquiredSwapchainImageIndex];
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
    Submit2.pCommandBufferInfos = &CommandSubmit;
    Submit2.signalSemaphoreInfoCount = static_cast<u32>(SignalSemaphores.size());
    Submit2.pSignalSemaphoreInfos = SignalSemaphores.data();

    (void)vkResetFences(Impl->LogicalDevice, 1, &Frame.InFlightFence);
    if (vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Frame.InFlightFence) != VK_SUCCESS) {
        Impl->SwapchainImageAcquired = false;
        Impl->FrameActive = false;
        return false;
    }

    if (Impl->Swapchain != VK_NULL_HANDLE && Impl->SwapchainImageAcquired) {
        Impl->SwapchainImageAcquired = false;
        VkPresentInfoKHR PresentInfo{};
        PresentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        PresentInfo.waitSemaphoreCount = 1;
        PresentInfo.pWaitSemaphores = &RenderDoneSemaphore;
        PresentInfo.swapchainCount = 1;
        PresentInfo.pSwapchains = &Impl->Swapchain;
        PresentInfo.pImageIndices = &Impl->AcquiredSwapchainImageIndex;

        const VkResult PresentResult = vkQueuePresentKHR(Impl->GraphicsQueue, &PresentInfo);
        if (PresentResult == VK_ERROR_OUT_OF_DATE_KHR || PresentResult == VK_SUBOPTIMAL_KHR) {
            Impl->SwapchainNeedsRecreate = true;
        } else if (PresentResult != VK_SUCCESS) {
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
        PLANA_PROFILE_SCOPE("Rhi::WaitIdle");
        (void)vkDeviceWaitIdle(Impl->LogicalDevice);
        HarvestFrameTimestamps(*Impl, Impl->Frames[Impl->LastSubmittedFrameSlot]);
        (void)CollectGarbage();
    }
}

u64 Device::GetCompletedTimelineValue() const noexcept {
    if (!IsInitialized() || Impl->TimelineSemaphore == VK_NULL_HANDLE) {
        return 0;
    }
    u64 Value = 0;
    if (vkGetSemaphoreCounterValue(Impl->LogicalDevice, Impl->TimelineSemaphore, &Value) != VK_SUCCESS) {
        return 0;
    }
    return Value;
}

void Device::CancelFrame() noexcept {
    if (Impl && Impl->FrameActive) {
        FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];
        (void)vkEndCommandBuffer(Frame.CommandBuffer);
        if (Impl->SwapchainImageAcquired && Impl->LogicalDevice != VK_NULL_HANDLE) {
            (void)vkQueueWaitIdle(Impl->GraphicsQueue);
            vkDestroySemaphore(Impl->LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
            VkSemaphoreCreateInfo BinarySemaphoreInfo{};
            BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            (void)vkCreateSemaphore(Impl->LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore);
            Impl->SwapchainImageAcquired = false;
            Impl->SwapchainNeedsRecreate = true;
        }
        Impl->FrameActive = false;
        for (DeferredDeletionEntry& Item : Impl->PendingDeletions) {
            Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, Impl->NextTimelineValue);
        }
        for (DeferredBindlessFreeEntry& Item : Impl->PendingBindlessFrees) {
            Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, Impl->NextTimelineValue);
        }
    }
}

bool Device::IsFrameActive() const noexcept {
    return Impl && Impl->FrameActive;
}

u32 Device::GetCurrentFrameSlot() const noexcept {
    return Impl ? Impl->CurrentFrameSlot : 0u;
}

u64 Device::GetSafeRetireTimelineValue() const noexcept {
    return Impl ? Impl->GetSafeRetireTimelineValue() : 0ULL;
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
    const ValidationStats Value = GetValidationStats();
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
        {"bindless_free_texture_slots", Impl->FreeBindlessTextureSlots.size()},
        {"bindless_registered_buffers", Impl->NextBindlessBufferSlot},
        {"bindless_free_buffer_slots", Impl->FreeBindlessBufferSlots.size()},
        {"bindless_registered_cubemaps", Impl->NextBindlessCubemapSlot},
        {"bindless_registered_shadow_arrays", Impl->NextBindlessShadowArraySlot},
        {"pending_deferred_deletions", GetPendingDeletionCount()},
        {"total_garbage_collected", Impl->TotalGarbageCollected},
        {"device",
         {
             {"name", Impl->Properties.DeviceName},
             {"vendor_id", Impl->Properties.VendorId},
             {"device_id", Impl->Properties.DeviceId},
             {"api_version",
              std::to_string(Impl->Properties.ApiVersionMajor) + "." +
                  std::to_string(Impl->Properties.ApiVersionMinor) + "." +
                  std::to_string(Impl->Properties.ApiVersionPatch)},
             {"discrete_gpu", Impl->Properties.IsDiscreteGpu},
             {"software_rasterizer", Impl->Properties.IsSoftwareRasterizer},
             {"dynamic_rendering", Impl->Properties.SupportsDynamicRendering},
             {"synchronization2", Impl->Properties.SupportsSynchronization2},
             {"bindless", Impl->Properties.SupportsBindless},
             {"buffer_device_address", Impl->Properties.SupportsBufferDeviceAddress},
             {"draw_indirect_count", Impl->Properties.SupportsDrawIndirectCount},
             {"multi_draw_indirect", Impl->Properties.SupportsMultiDrawIndirect},
             {"sampler_anisotropy", Impl->Properties.SupportsSamplerAnisotropy},
             {"depth_clamp", Impl->Properties.SupportsDepthClamp},
             {"wireframe", Impl->Properties.SupportsWireframe},
             {"timestamp_queries", Impl->Properties.SupportsTimestampQueries},
             {"timestamp_period_nanos", Impl->Properties.TimestampPeriodNs},
         }},
        {"validation",
         {
             {"error_count", Value.ErrorCount},
             {"warning_count", Value.WarningCount},
             {"info_count", Value.InfoCount},
         }},
    };
}

}  // namespace plana::rhi
