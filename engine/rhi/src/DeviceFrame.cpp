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
    PLANA_PROFILE_PLOT("GpuFrameMs", State.LastGpuFrameTimeMs);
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

void AbandonAcquiredSwapchainImage(DeviceImplState& State, FrameSyncSlot& Frame) {
    vkQueueWaitIdle(State.GraphicsQueue);
    vkDestroySemaphore(State.LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
    Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo BinarySemaphoreInfo{};
    BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(State.LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore) !=
        VK_SUCCESS) {
        Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
        PLANA_LOG_ERROR("vkCreateSemaphore failed while abandoning a swapchain image");
    }
    State.SwapchainImageAcquired = false;
    State.SwapchainNeedsRecreate = true;
}

// Everything recorded before a frame must be visible to all that runs after it, whatever it wrote.
void RecordFullBarrier(VkCommandBuffer Command) {
    VkMemoryBarrier2 Barrier{};
    Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    Barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    Barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    Barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    Barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo Dependency{};
    Dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    Dependency.memoryBarrierCount = 1;
    Dependency.pMemoryBarriers = &Barrier;
    vkCmdPipelineBarrier2(Command, &Dependency);
}

[[nodiscard]] bool CreatePreFrameBatch(DeviceImplState& State) {
    PreFrameBatch Batch{};
    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.queueFamilyIndex = State.GraphicsQueueFamily;
    if (vkCreateCommandPool(State.LogicalDevice, &PoolInfo, nullptr, &Batch.Pool) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferAllocateInfo AllocateInfo{};
    AllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    AllocateInfo.commandPool = Batch.Pool;
    AllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    AllocateInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(State.LogicalDevice, &AllocateInfo, &Batch.Command) != VK_SUCCESS) {
        vkDestroyCommandPool(State.LogicalDevice, Batch.Pool, nullptr);
        return false;
    }
    State.PreFrameBatches.push_back(Batch);
    return true;
}

[[nodiscard]] bool OpenPreFrameBatch(DeviceImplState& State, u64 CompletedTimelineValue) {
    if (State.OpenPreFrameBatch.has_value()) {
        return true;
    }
    auto Free = std::ranges::find_if(State.PreFrameBatches, [&](const PreFrameBatch& Batch) {
        return Batch.RetireTimelineValue <= CompletedTimelineValue;
    });
    if (Free == State.PreFrameBatches.end()) {
        if (!CreatePreFrameBatch(State)) {
            return false;
        }
        Free = std::prev(State.PreFrameBatches.end());
    }
    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkResetCommandPool(State.LogicalDevice, Free->Pool, 0) != VK_SUCCESS ||
        vkBeginCommandBuffer(Free->Command, &BeginInfo) != VK_SUCCESS) {
        return false;
    }
    State.OpenPreFrameBatch = static_cast<usize>(std::distance(State.PreFrameBatches.begin(), Free));
    return true;
}

// Ends the open batch for the submit that signals TimelineValue; null when nothing was recorded.
[[nodiscard]] VkCommandBuffer ClosePreFrameBatch(DeviceImplState& State, u64 TimelineValue) {
    if (!State.OpenPreFrameBatch.has_value()) {
        return VK_NULL_HANDLE;
    }
    PreFrameBatch& Batch = State.PreFrameBatches[*State.OpenPreFrameBatch];
    State.OpenPreFrameBatch.reset();
    State.OpenPreFrameStagingBytes = 0;
    Batch.RetireTimelineValue = TimelineValue;
    if (vkEndCommandBuffer(Batch.Command) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkEndCommandBuffer failed for the work before a frame; its uploads are lost");
        return VK_NULL_HANDLE;
    }
    return Batch.Command;
}

void SubmitPreFrameBatch(DeviceImplState& State) {
    if (!State.OpenPreFrameBatch.has_value() || State.FrameActive || State.DeviceLost) {
        return;
    }
    const u64 PreviousTimelineValue = State.NextTimelineValue;
    const u64 SignalValue = PreviousTimelineValue + 1ULL;
    const VkCommandBuffer Commands = ClosePreFrameBatch(State, SignalValue);

    VkCommandBufferSubmitInfo CommandSubmit{};
    CommandSubmit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CommandSubmit.commandBuffer = Commands;

    VkSemaphoreSubmitInfo WaitSubmit{};
    WaitSubmit.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    WaitSubmit.semaphore = State.TimelineSemaphore;
    WaitSubmit.value = PreviousTimelineValue;
    WaitSubmit.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSemaphoreSubmitInfo SignalSubmit = WaitSubmit;
    SignalSubmit.value = SignalValue;

    VkSubmitInfo2 Submit{};
    Submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    Submit.waitSemaphoreInfoCount = (PreviousTimelineValue > 0) ? 1u : 0u;
    Submit.pWaitSemaphoreInfos = (PreviousTimelineValue > 0) ? &WaitSubmit : nullptr;
    Submit.commandBufferInfoCount = Commands != VK_NULL_HANDLE ? 1u : 0u;
    Submit.pCommandBufferInfos = &CommandSubmit;
    Submit.signalSemaphoreInfoCount = 1;
    Submit.pSignalSemaphoreInfos = &SignalSubmit;
    State.DeviceLost = vkQueueSubmit2(State.GraphicsQueue, 1, &Submit, VK_NULL_HANDLE) != VK_SUCCESS;
    if (State.DeviceLost) {
        PLANA_LOG_ERROR("vkQueueSubmit2 failed for the work before a frame; the device submits no more work");
        return;
    }
    State.NextTimelineValue = SignalValue;
}

}  // namespace

bool Device::RecordBeforeFrame(const std::function<void(CommandList&)>& RecordFunction) {
    PLANA_PROFILE_SCOPE("Rhi::RecordBeforeFrame");
    if (!IsInitialized() || Impl->DeviceLost || !RecordFunction ||
        !OpenPreFrameBatch(*Impl, GetCompletedTimelineValue())) {
        return false;
    }
    const VkCommandBuffer Native = Impl->PreFrameBatches[*Impl->OpenPreFrameBatch].Command;
    CommandList Command(*this, Native);
    RecordFunction(Command);
    RecordFullBarrier(Native);
    return true;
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
    CollectGarbage();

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

    vkResetCommandPool(Impl->LogicalDevice, Frame.CommandPool, 0);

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
        Frame.NextTimestampQuery = 2;
    }

    Impl->FrameActive = true;
    OutCommand = CommandList(*this, Frame.CommandBuffer);
    return true;
}

bool Device::EndFrame(CommandList& Command) {
    PLANA_PROFILE_SCOPE("Rhi::EndFrame");
    if (!IsInitialized() || !Impl->FrameActive || !Command.IsValid()) {
        return false;
    }

    FrameSyncSlot& Frame = Impl->Frames[Impl->CurrentFrameSlot];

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

    const u64 PreviousTimelineValue = Impl->NextTimelineValue;
    const u64 TimelineValue = PreviousTimelineValue + 1ULL;

    std::vector<VkCommandBufferSubmitInfo> CommandSubmits;
    for (const VkCommandBuffer Commands : {ClosePreFrameBatch(*Impl, TimelineValue), Frame.CommandBuffer}) {
        if (Commands != VK_NULL_HANDLE) {
            CommandSubmits.push_back({
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                .commandBuffer = Commands,
            });
        }
    }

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
    Submit2.commandBufferInfoCount = static_cast<u32>(CommandSubmits.size());
    Submit2.pCommandBufferInfos = CommandSubmits.data();
    Submit2.signalSemaphoreInfoCount = static_cast<u32>(SignalSemaphores.size());
    Submit2.pSignalSemaphoreInfos = SignalSemaphores.data();

    vkResetFences(Impl->LogicalDevice, 1, &Frame.InFlightFence);
    Impl->DeviceLost = vkQueueSubmit2(Impl->GraphicsQueue, 1, &Submit2, Frame.InFlightFence) != VK_SUCCESS;
    if (Impl->DeviceLost) {
        PLANA_LOG_ERROR("vkQueueSubmit2 failed in EndFrame; the device submits no more work");
        Impl->SwapchainImageAcquired = false;
        Impl->FrameActive = false;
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
        ++Impl->WaitIdleCount;
        SubmitPreFrameBatch(*Impl);
        vkDeviceWaitIdle(Impl->LogicalDevice);
        HarvestFrameTimestamps(*Impl, Impl->Frames[Impl->LastSubmittedFrameSlot]);
        CollectGarbage();
    }
}

u64 Device::GetWaitIdleCount() const noexcept {
    return IsInitialized() ? Impl->WaitIdleCount : 0u;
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
        vkEndCommandBuffer(Frame.CommandBuffer);
        if (Impl->SwapchainImageAcquired && Impl->LogicalDevice != VK_NULL_HANDLE) {
            AbandonAcquiredSwapchainImage(*Impl, Frame);
        }
        Impl->FrameActive = false;
        for (DeferredDeletionEntry& Item : Impl->PendingDeletions) {
            Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, Impl->GetSafeRetireTimelineValue());
        }
        for (DeferredBindlessFreeEntry& Item : Impl->PendingBindlessFrees) {
            Item.RetireTimelineValue = std::min(Item.RetireTimelineValue, Impl->GetSafeRetireTimelineValue());
        }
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
