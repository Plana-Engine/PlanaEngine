// Device frame loop: begin/end frame, present, one-off submits, GPU timestamps and timeline waits.

#include <algorithm>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/Platform.h"

namespace plana::rhi {

namespace {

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

// A frame that acquired a swapchain image ends without presenting it: the acquire semaphore is still signaled,
// so wait for the queue, replace that semaphore with a fresh one and recreate the swapchain before the next frame.
void AbandonAcquiredSwapchainImage(DeviceImplState& State, FrameSyncSlot& Frame) {
    (void)vkQueueWaitIdle(State.GraphicsQueue);
    vkDestroySemaphore(State.LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
    Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo BinarySemaphoreInfo{};
    BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(State.LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore) !=
        VK_SUCCESS) {
        Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
        PLANA_LOG_ERROR(Rhi, "vkCreateSemaphore failed while abandoning a swapchain image");
    }
    State.SwapchainImageAcquired = false;
    State.SwapchainNeedsRecreate = true;
}

// An active frame ends without submitting: what it retired waits only for work already submitted.
void RetireFrameResourcesAtSubmittedValue(DeviceImplState& State) {
    for (DeferredDeletionEntry& Item : State.PendingDeletions) {
        Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, State.NextTimelineValue);
    }
    for (DeferredBindlessFreeEntry& Item : State.PendingBindlessFrees) {
        Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, State.NextTimelineValue);
    }
}

// A failed queue submit leaves the fence it reset unsignaled, so a later wait on it would never end: the device stops
// submitting, and BeginFrame and ImmediateSubmit return false from then on.
void MarkDeviceLost(DeviceImplState& State, VkResult SubmitResult) {
    if (!State.DeviceLost) {
        PLANA_LOG_ERROR(Rhi, "vkQueueSubmit2 failed (VkResult {}); no more submits", static_cast<i32>(SubmitResult));
    }
    State.DeviceLost = true;
}

}  // namespace

bool Device::ImmediateSubmit(const std::function<void(CommandList&)>& RecordFunction) {
    PLANA_PROFILE_SCOPE("Rhi::ImmediateSubmit");
    if (!IsInitialized() || Impl->DeviceLost || !RecordFunction) {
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

    // The timeline value advances only once the submit succeeds.
    const u64 PreviousTimelineValue = Impl->NextTimelineValue;
    const u64 SignalValue = PreviousTimelineValue + 1ULL;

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
    const VkResult SubmitResult = vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Impl->ImmediateFence);
    if (SubmitResult != VK_SUCCESS) {
        MarkDeviceLost(*Impl, SubmitResult);
        return false;
    }
    Impl->NextTimelineValue = SignalValue;

    // An open frame command buffer submits after this one: what the frame retired waits for the frame's own value.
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

    const bool WaitOk =
        vkWaitForFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    (void)CollectGarbage();
    return WaitOk;
}

bool Device::BeginFrame(CommandList& OutCommand) {
    PLANA_PROFILE_SCOPE("Rhi::BeginFrame");
    OutCommand = CommandList{};
    if (!IsInitialized() || Impl->DeviceLost || Impl->FrameActive) {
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
            AbandonAcquiredSwapchainImage(*Impl, Frame);
        }
        return false;
    }

    if (Impl->Swapchain != VK_NULL_HANDLE &&
        Impl->AcquiredSwapchainImageIndex < Impl->SwapchainImageReadyToPresent.size()) {
        Impl->SwapchainImageReadyToPresent[Impl->AcquiredSwapchainImageIndex] = false;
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
        !Impl->SwapchainImageReadyToPresent[Impl->AcquiredSwapchainImageIndex]) {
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
        Impl->SwapchainImageReadyToPresent[Impl->AcquiredSwapchainImageIndex] = true;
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
            AbandonAcquiredSwapchainImage(*Impl, Frame);
        }
        Impl->FrameActive = false;
        return false;
    }

    // The timeline value advances only once the submit succeeds.
    const u64 PreviousTimelineValue = Impl->NextTimelineValue;
    const u64 TimelineValue = PreviousTimelineValue + 1ULL;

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
    const VkResult SubmitResult = vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Frame.InFlightFence);
    if (SubmitResult != VK_SUCCESS) {
        MarkDeviceLost(*Impl, SubmitResult);
        if (Impl->SwapchainImageAcquired) {
            AbandonAcquiredSwapchainImage(*Impl, Frame);
        }
        Impl->FrameActive = false;
        RetireFrameResourcesAtSubmittedValue(*Impl);
        return false;
    }
    Impl->NextTimelineValue = TimelineValue;
    Frame.TimelineTargetValue = TimelineValue;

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
            AbandonAcquiredSwapchainImage(*Impl, Frame);
        }
        Impl->FrameActive = false;
        RetireFrameResourcesAtSubmittedValue(*Impl);
    }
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

}  // namespace plana::rhi
