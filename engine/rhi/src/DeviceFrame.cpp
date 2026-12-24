#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/Platform.h"

namespace plana::rhi {

namespace {

void HarvestFrameTimestamps(DeviceImplState& State, FrameSyncSlot& Frame) {
    if (!Frame.HasUnreadTimestamps) {
        return;
    }
    Frame.HasUnreadTimestamps = false;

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
    if (Result != VK_SUCCESS) {
        return;
    }

    const f64 NsPerTick = static_cast<f64>(State.Properties.TimestampPeriodNs);
    const auto ToMs = [NsPerTick](u64 StartTick, u64 EndTick) noexcept -> f64 {
        return EndTick <= StartTick ? 0.0 : static_cast<f64>(EndTick - StartTick) * NsPerTick * 1.0e-6;
    };

    State.LastGpuFrameTimeMs = ToMs(Ticks[0], Ticks[1]);
    PLANA_PROFILE_PLOT("GpuFrameMs", State.LastGpuFrameTimeMs);
    State.LastGpuPassTimings.clear();
    State.LastGpuPassTimings.reserve(Frame.TimestampScopes.size());
    for (const TimestampScopeRecord& Scope : Frame.TimestampScopes) {
        State.LastGpuPassTimings.push_back(
            GpuPassTiming{
                .Name = Scope.Name,
                .DurationMs = ToMs(Ticks[Scope.StartQuery], Ticks[Scope.EndQuery]),
            }
        );
    }
}

// Vulkan can take back an acquired image only by presenting it, so a frame that never submits gets a new semaphore and
// swapchain instead.
void AbandonAcquiredSwapchainImage(DeviceImplState& State) {
    if (!State.AcquiredSwapchainImage.has_value()) {
        return;
    }
    vkQueueWaitIdle(State.GraphicsQueue);
    VkSemaphore& ImageAvailable = State.CurrentFrame().ImageAvailableSemaphore;
    vkDestroySemaphore(State.LogicalDevice, ImageAvailable, nullptr);
    ImageAvailable = CreateBinarySemaphore(State);
    if (ImageAvailable == VK_NULL_HANDLE) {
        PLANA_LOG_ERROR("vkCreateSemaphore failed while abandoning a swapchain image");
    }
    State.AcquiredSwapchainImage.reset();
    State.SwapchainNeedsRecreate = true;
}

[[nodiscard]] bool BeginOneTimeCommands(VkCommandBuffer Command) {
    const VkCommandBufferBeginInfo BeginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    return vkBeginCommandBuffer(Command, &BeginInfo) == VK_SUCCESS;
}

[[nodiscard]] VkSemaphoreSubmitInfo MakeSemaphoreSubmit(
    VkSemaphore Semaphore,
    VkPipelineStageFlags2 Stages,
    u64 TimelineValue = 0
) {
    return VkSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = Semaphore,
        .value = TimelineValue,
        .stageMask = Stages,
    };
}

// Runs the commands after all work submitted before them and moves the timeline one step on. ToPresent is the
// swapchain image they draw to, if any.
[[nodiscard]] bool SubmitCommands(
    DeviceImplState& State,
    VkCommandBuffer Command,
    VkFence Fence,
    const SwapchainImage* ToPresent
) {
    const u64 TimelineValue = State.NextTimelineValue + 1ULL;
    std::vector<VkSemaphoreSubmitInfo> Waits = {
        MakeSemaphoreSubmit(State.TimelineSemaphore, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, State.NextTimelineValue),
    };
    std::vector<VkSemaphoreSubmitInfo> Signals = {
        MakeSemaphoreSubmit(State.TimelineSemaphore, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, TimelineValue),
    };
    if (ToPresent != nullptr) {
        Waits.push_back(MakeSemaphoreSubmit(
            State.CurrentFrame().ImageAvailableSemaphore,
            VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
        ));
        Signals.push_back(MakeSemaphoreSubmit(ToPresent->RenderFinished, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT));
    }

    const VkCommandBufferSubmitInfo CommandSubmit{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = Command,
    };
    const VkSubmitInfo2 Submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = static_cast<u32>(Waits.size()),
        .pWaitSemaphoreInfos = Waits.data(),
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &CommandSubmit,
        .signalSemaphoreInfoCount = static_cast<u32>(Signals.size()),
        .pSignalSemaphoreInfos = Signals.data(),
    };
    vkResetFences(State.LogicalDevice, 1, &Fence);
    if (vkQueueSubmit2(State.GraphicsQueue, 1, &Submit, Fence) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkQueueSubmit2 failed; the device submits no more work");
        State.DeviceLost = true;
        return false;
    }
    State.NextTimelineValue = TimelineValue;
    return true;
}

// False while the window is minimized.
[[nodiscard]] bool FitSwapchainToWindow(Device& Owner, const DeviceImplState& State) {
    const u32 Width = State.Config.TargetPlatform->GetWindowWidth();
    const u32 Height = State.Config.TargetPlatform->GetWindowHeight();
    if (Width == 0 || Height == 0) {
        return false;
    }
    if (!State.SwapchainNeedsRecreate && Width == State.SwapchainWidth && Height == State.SwapchainHeight) {
        return true;
    }
    return Owner.ResizeSwapchain(Width, Height) && State.SwapchainWidth != 0 && State.SwapchainHeight != 0;
}

[[nodiscard]] bool AcquireSwapchainImage(DeviceImplState& State) {
    u32 ImageIndex = 0;
    const VkResult Result = vkAcquireNextImageKHR(
        State.LogicalDevice,
        State.Swapchain,
        UINT64_MAX,
        State.CurrentFrame().ImageAvailableSemaphore,
        VK_NULL_HANDLE,
        &ImageIndex
    );
    if (Result == VK_ERROR_OUT_OF_DATE_KHR || Result == VK_SUBOPTIMAL_KHR) {
        State.SwapchainNeedsRecreate = true;
    }
    if (Result != VK_SUCCESS && Result != VK_SUBOPTIMAL_KHR) {
        return false;
    }
    State.AcquiredSwapchainImage = ImageIndex;
    State.AcquiredImageReadyToPresent = false;
    return true;
}

// Queries 0 and 1 are the start and the end of the frame; the scopes come after them.
void BeginFrameTimestamps(const DeviceImplState& State, FrameSyncSlot& Frame) {
    Frame.TimestampScopes.clear();
    Frame.OpenTimestampScope.reset();
    Frame.HasUnreadTimestamps = false;
    if (State.Properties.SupportsTimestampQueries) {
        vkCmdResetQueryPool(Frame.CommandBuffer, Frame.TimestampPool, 0, FrameSyncSlot::MaxTimestampQueries);
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Frame.TimestampPool, 0);
        Frame.NextTimestampQuery = 2;
    }
}

[[nodiscard]] bool Present(DeviceImplState& State, const SwapchainImage& Image, u32 ImageIndex) {
    const VkPresentInfoKHR PresentInfo{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &Image.RenderFinished,
        .swapchainCount = 1,
        .pSwapchains = &State.Swapchain,
        .pImageIndices = &ImageIndex,
    };
    const VkResult Result = vkQueuePresentKHR(State.GraphicsQueue, &PresentInfo);
    if (Result == VK_ERROR_OUT_OF_DATE_KHR || Result == VK_SUBOPTIMAL_KHR) {
        State.SwapchainNeedsRecreate = true;
        return true;
    }
    return Result == VK_SUCCESS;
}

}  // namespace

VkSemaphore CreateBinarySemaphore(const DeviceImplState& State) {
    const VkSemaphoreCreateInfo SemaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore Semaphore = VK_NULL_HANDLE;
    return vkCreateSemaphore(State.LogicalDevice, &SemaphoreInfo, nullptr, &Semaphore) == VK_SUCCESS ? Semaphore
                                                                                                     : VK_NULL_HANDLE;
}

bool Device::ImmediateSubmit(const std::function<void(CommandList&)>& RecordFunction) {
    PLANA_PROFILE_SCOPE("Rhi::ImmediateSubmit");
    if (!IsInitialized() || Impl->DeviceLost || !RecordFunction) {
        return false;
    }
    if (vkResetCommandPool(Impl->LogicalDevice, Impl->ImmediatePool, 0) != VK_SUCCESS ||
        !BeginOneTimeCommands(Impl->ImmediateCommand)) {
        return false;
    }
    CommandList Command(*this, Impl->ImmediateCommand);
    RecordFunction(Command);
    if (vkEndCommandBuffer(Impl->ImmediateCommand) != VK_SUCCESS ||
        !SubmitCommands(*Impl, Impl->ImmediateCommand, Impl->ImmediateFence, nullptr)) {
        return false;
    }

    // This submit took the timeline value that the open frame would have signaled, so what retired in that frame waits
    // for the next one.
    if (Impl->FrameActive) {
        for (PendingRelease& Pending : Impl->PendingReleases) {
            if (Pending.RetireTimelineValue == Impl->NextTimelineValue) {
                ++Pending.RetireTimelineValue;
            }
        }
    }

    const bool Finished =
        vkWaitForFences(Impl->LogicalDevice, 1, &Impl->ImmediateFence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    CollectGarbage();
    return Finished;
}

bool Device::BeginFrame(CommandList& OutCommand) {
    PLANA_PROFILE_SCOPE("Rhi::BeginFrame");
    OutCommand = CommandList{};
    if (!IsInitialized() || Impl->DeviceLost || Impl->FrameActive) {
        return false;
    }
    if (Impl->Config.EnableSwapchain && !FitSwapchainToWindow(*this, *Impl)) {
        return false;
    }

    FrameSyncSlot& Frame = Impl->CurrentFrame();
    {
        PLANA_PROFILE_SCOPE("Rhi::WaitInFlightFence");
        if (vkWaitForFences(Impl->LogicalDevice, 1, &Frame.InFlightFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
            return false;
        }
    }
    HarvestFrameTimestamps(*Impl, Frame);
    CollectGarbage();

    if (Impl->Swapchain != VK_NULL_HANDLE && !AcquireSwapchainImage(*Impl)) {
        return false;
    }
    vkResetCommandPool(Impl->LogicalDevice, Frame.CommandPool, 0);
    if (!BeginOneTimeCommands(Frame.CommandBuffer)) {
        AbandonAcquiredSwapchainImage(*Impl);
        return false;
    }
    BeginFrameTimestamps(*Impl, Frame);
    Impl->FrameActive = true;
    OutCommand = CommandList(*this, Frame.CommandBuffer);
    return true;
}

bool Device::EndFrame(CommandList& Command) {
    PLANA_PROFILE_SCOPE("Rhi::EndFrame");
    if (!IsInitialized() || !Impl->FrameActive || !Command.IsValid()) {
        return false;
    }

    FrameSyncSlot& Frame = Impl->CurrentFrame();
    const SwapchainImage* ToPresent = nullptr;
    if (Impl->AcquiredSwapchainImage.has_value()) {
        ToPresent = &Impl->SwapchainImages[*Impl->AcquiredSwapchainImage];
        if (!Impl->AcquiredImageReadyToPresent) {
            RecordImageBarrier(
                Frame.CommandBuffer,
                ToPresent->Image,
                FirstColorSubresource,
                SyncAccessInfo{.StageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT},
                MapResourceState(ResourceState::Present, false, false)
            );
        }
    }
    if (Impl->Properties.SupportsTimestampQueries) {
        Command.EndGpuTimestampScope();
        vkCmdWriteTimestamp2(Frame.CommandBuffer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Frame.TimestampPool, 1);
        Frame.HasUnreadTimestamps = true;
    }

    Impl->FrameActive = false;
    if (vkEndCommandBuffer(Frame.CommandBuffer) != VK_SUCCESS) {
        Frame.HasUnreadTimestamps = false;
        AbandonAcquiredSwapchainImage(*Impl);
        return false;
    }
    const std::optional<u32> PresentedImage = std::exchange(Impl->AcquiredSwapchainImage, std::nullopt);
    if (!SubmitCommands(*Impl, Frame.CommandBuffer, Frame.InFlightFence, ToPresent)) {
        Frame.HasUnreadTimestamps = false;
        return false;
    }
    if (ToPresent != nullptr && !Present(*Impl, *ToPresent, *PresentedImage)) {
        return false;
    }
    Impl->LastSubmittedFrameSlot = Impl->CurrentFrameSlot;
    Impl->CurrentFrameSlot = (Impl->CurrentFrameSlot + 1u) % ImplState::MaxFramesInFlight;
    return true;
}

void Device::WaitIdle() {
    if (IsInitialized()) {
        PLANA_PROFILE_SCOPE("Rhi::WaitIdle");
        ++Impl->WaitIdleCount;
        vkDeviceWaitIdle(Impl->LogicalDevice);
        HarvestFrameTimestamps(*Impl, Impl->Frames[Impl->LastSubmittedFrameSlot]);
        CollectGarbage();
    }
}

u64 Device::GetWaitIdleCount() const noexcept {
    return Impl->WaitIdleCount;
}

u64 Device::GetCompletedTimelineValue() const noexcept {
    return Impl->GetCompletedTimelineValue();
}

void Device::CancelFrame() noexcept {
    if (!Impl->FrameActive) {
        return;
    }
    vkEndCommandBuffer(Impl->CurrentFrame().CommandBuffer);
    AbandonAcquiredSwapchainImage(*Impl);
    Impl->FrameActive = false;
    for (PendingRelease& Pending : Impl->PendingReleases) {
        Pending.RetireTimelineValue = std::min(Pending.RetireTimelineValue, Impl->NextTimelineValue);
    }
}

u32 Device::GetCurrentFrameSlot() const noexcept {
    return Impl->CurrentFrameSlot;
}

u64 Device::GetSafeRetireTimelineValue() const noexcept {
    return Impl->GetSafeRetireTimelineValue();
}

f64 Device::GetLastGpuFrameTimeMs() const noexcept {
    return Impl->LastGpuFrameTimeMs;
}

std::span<const GpuPassTiming> Device::GetLastGpuPassTimings() const noexcept {
    return Impl->LastGpuPassTimings;
}

}  // namespace plana::rhi
