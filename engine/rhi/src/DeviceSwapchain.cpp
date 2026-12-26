#include <algorithm>
#include <optional>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

[[nodiscard]] VkExtent2D ChooseExtent(const VkSurfaceCapabilitiesKHR& Capabilities, u32 Width, u32 Height) {
    // Vulkan's mark for a surface that takes the size of its swapchain.
    constexpr u32 AnySize = 0xFFFFFFFFu;
    if (Capabilities.currentExtent.width != AnySize && Capabilities.currentExtent.height != AnySize) {
        return Capabilities.currentExtent;
    }
    return VkExtent2D{
        .width = std::clamp(Width, Capabilities.minImageExtent.width, Capabilities.maxImageExtent.width),
        .height = std::clamp(Height, Capabilities.minImageExtent.height, Capabilities.maxImageExtent.height),
    };
}

// An 8-bit format without sRGB conversion, since the last pass writes sRGB values itself. Otherwise the surface's
// first.
[[nodiscard]] std::optional<VkSurfaceFormatKHR> ChooseSurfaceFormat(const DeviceImplState& State) {
    u32 Count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &Count, nullptr);
    std::vector<VkSurfaceFormatKHR> Formats(Count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(State.PhysicalDevice, State.Surface, &Count, Formats.data());
    if (Formats.empty()) {
        return std::nullopt;
    }

    const auto IsUnorm = [](const VkSurfaceFormatKHR& Candidate) {
        return Candidate.format == VK_FORMAT_B8G8R8A8_UNORM || Candidate.format == VK_FORMAT_R8G8B8A8_UNORM;
    };
    auto Chosen = std::ranges::find_if(Formats, [&](const VkSurfaceFormatKHR& Candidate) {
        return IsUnorm(Candidate) && Candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    });
    if (Chosen == Formats.end()) {
        Chosen = std::ranges::find_if(Formats, IsUnorm);
    }
    return Chosen != Formats.end() ? *Chosen : Formats.front();
}

[[nodiscard]] VkPresentModeKHR ChoosePresentMode(const DeviceImplState& State) {
    if (State.Config.EnableVSync) {
        return VK_PRESENT_MODE_FIFO_KHR;
    }
    u32 Count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(State.PhysicalDevice, State.Surface, &Count, nullptr);
    std::vector<VkPresentModeKHR> Modes(Count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(State.PhysicalDevice, State.Surface, &Count, Modes.data());
    const auto Unlocked = std::ranges::find_if(Modes, [](VkPresentModeKHR Mode) {
        return Mode == VK_PRESENT_MODE_MAILBOX_KHR || Mode == VK_PRESENT_MODE_IMMEDIATE_KHR;
    });
    return Unlocked != Modes.end() ? *Unlocked : VK_PRESENT_MODE_FIFO_KHR;
}

[[nodiscard]] bool ReadSwapchainImages(DeviceImplState& State) {
    u32 Count = 0;
    vkGetSwapchainImagesKHR(State.LogicalDevice, State.Swapchain, &Count, nullptr);
    std::vector<VkImage> Images(Count);
    vkGetSwapchainImagesKHR(State.LogicalDevice, State.Swapchain, &Count, Images.data());

    for (VkImage Image : Images) {
        State.SwapchainImages.push_back(SwapchainImage{.Image = Image, .RenderFinished = CreateBinarySemaphore(State)});
    }
    return std::ranges::none_of(State.SwapchainImages, [](const SwapchainImage& Image) {
        return Image.RenderFinished == VK_NULL_HANDLE;
    });
}

}  // namespace

void DestroySwapchain(DeviceImplState& State) {
    for (const SwapchainImage& Image : State.SwapchainImages) {
        vkDestroySemaphore(State.LogicalDevice, Image.RenderFinished, nullptr);
    }
    State.SwapchainImages.clear();
    if (State.Swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(State.LogicalDevice, State.Swapchain, nullptr);
        State.Swapchain = VK_NULL_HANDLE;
    }
}

core::Result<SwapchainBuild> CreateOrRecreateSwapchain(
    DeviceImplState& State,
    u32 RequestedWidth,
    u32 RequestedHeight
) {
    VkSurfaceCapabilitiesKHR Capabilities{
        .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
    };
    if (const VkResult Read =
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(State.PhysicalDevice, State.Surface, &Capabilities);
        Read != VK_SUCCESS) {
        return core::Fail(MarkDeviceLost(State, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", Read));
    }
    const VkExtent2D Extent = ChooseExtent(Capabilities, RequestedWidth, RequestedHeight);
    if (Extent.width == 0 || Extent.height == 0) {
        State.SwapchainWidth = 0;
        State.SwapchainHeight = 0;
        return SwapchainBuild::TryAgain;
    }
    const std::optional<VkSurfaceFormatKHR> SurfaceFormat = ChooseSurfaceFormat(State);
    if (!SurfaceFormat.has_value()) {
        return core::Fail(core::ErrorCode::Unsupported, "the window surface has no color format");
    }
    const VkPresentModeKHR PresentMode = ChoosePresentMode(State);

    const VkSwapchainCreateInfoKHR CreateInfo{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = State.Surface,
        .minImageCount = ChooseSwapchainImageCount(
            PresentMode == VK_PRESENT_MODE_FIFO_KHR,
            Capabilities.minImageCount,
            Capabilities.maxImageCount,
            DeviceImplState::MaxFramesInFlight
        ),
        .imageFormat = SurfaceFormat->format,
        .imageColorSpace = SurfaceFormat->colorSpace,
        .imageExtent = Extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = Capabilities.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = PresentMode,
        .clipped = VK_TRUE,
        .oldSwapchain = State.Swapchain,
    };
    VkSwapchainKHR NewSwapchain = VK_NULL_HANDLE;
    const VkResult Created = vkCreateSwapchainKHR(State.LogicalDevice, &CreateInfo, nullptr, &NewSwapchain);
    // The old swapchain is retired now, also when making the new one failed.
    DestroySwapchain(State);
    // Drivers answer this when the window changes size between the surface query above and this call.
    if (Created == VK_ERROR_INITIALIZATION_FAILED || Created == VK_ERROR_OUT_OF_DATE_KHR) {
        PLANA_LOG_WARN("The window changed while its swapchain was made; the next frame makes it again");
        State.SwapchainNeedsRecreate = true;
        return SwapchainBuild::TryAgain;
    }
    if (Created != VK_SUCCESS) {
        return core::Fail(MarkDeviceLost(State, "vkCreateSwapchainKHR", Created));
    }

    State.Swapchain = NewSwapchain;
    State.SwapchainWidth = Extent.width;
    State.SwapchainHeight = Extent.height;
    State.SwapchainFormat = FromVkFormat(SurfaceFormat->format);
    if (!ReadSwapchainImages(State)) {
        return core::Fail(MarkDeviceLost(State, "vkCreateSemaphore of a swapchain image", VK_ERROR_OUT_OF_HOST_MEMORY));
    }
    State.SwapchainNeedsRecreate = false;
    return SwapchainBuild::Ready;
}

bool Device::HasSwapchain() const noexcept {
    return Impl->Swapchain != VK_NULL_HANDLE;
}

u32 Device::GetSwapchainWidth() const noexcept {
    return Impl->SwapchainWidth;
}

u32 Device::GetSwapchainHeight() const noexcept {
    return Impl->SwapchainHeight;
}

}  // namespace plana::rhi
