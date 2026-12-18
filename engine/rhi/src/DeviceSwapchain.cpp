// Device swapchain: creation, recreation on resize, and teardown of its images and views.

#include <algorithm>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

// FIFO queues every presentation. Request only the frame slots we can use, subject to surface limits.
// Unlocked presentation keeps a spare image. A maximum of zero means the surface has no upper bound.
constexpr u32 SwapchainImageCount(bool Fifo, u32 Minimum, u32 Maximum) {
    const u32 Required = std::max(Minimum, DeviceImplState::MaxFramesInFlight);
    const u32 Desired = Fifo ? Required : Required + 1u;
    return Maximum == 0 ? Desired : std::min(Desired, Maximum);
}

static_assert(SwapchainImageCount(true, 2, 0) == 2);
static_assert(SwapchainImageCount(true, 3, 4) == 3);
static_assert(SwapchainImageCount(false, 2, 0) == 3);
static_assert(SwapchainImageCount(false, 2, 2) == 2);

}  // namespace

void DestroySwapchainResources(DeviceImplState& State) {
    if (State.LogicalDevice == VK_NULL_HANDLE) {
        return;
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
    State.SwapchainImageReadyToPresent.clear();

    if (State.Swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(State.LogicalDevice, State.Swapchain, nullptr);
        State.Swapchain = VK_NULL_HANDLE;
    }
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

    const u32 DesiredImageCount =
        SwapchainImageCount(ChosenPresentMode == VK_PRESENT_MODE_FIFO_KHR, Caps.minImageCount, Caps.maxImageCount);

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
        PLANA_LOG_ERROR("vkCreateSwapchainKHR failed");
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
    State.SwapchainImageReadyToPresent.assign(ImageCount, false);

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

bool Device::HasSwapchain() const noexcept {
    return Impl && Impl->Swapchain != VK_NULL_HANDLE;
}

u32 Device::GetSwapchainWidth() const noexcept {
    return Impl ? Impl->SwapchainWidth : 0u;
}

u32 Device::GetSwapchainHeight() const noexcept {
    return Impl ? Impl->SwapchainHeight : 0u;
}

bool Device::ResizeSwapchain(u32 Width, u32 Height) {
    if (!IsInitialized() || Impl->Surface == VK_NULL_HANDLE) {
        return false;
    }
    WaitIdle();
    return CreateOrRecreateSwapchain(*Impl, Width, Height);
}

}  // namespace plana::rhi
