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

// Everything recorded before a frame must be visible to all that runs after it, whatever it wrote.
void RecordFullBarrier(VkCommandBuffer Command) {
    const VkMemoryBarrier2 Barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
    };
    const VkDependencyInfo Dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &Barrier,
    };
    vkCmdPipelineBarrier2(Command, &Dependency);
}

// Null when Vulkan refuses it.
[[nodiscard]] VkCommandBuffer GetOpenPreFrameCommands(DeviceImplState& State) {
    if (State.OpenPreFrameBatch.has_value()) {
        return State.PreFrameBatches[*State.OpenPreFrameBatch].Command;
    }
    const u64 CompletedTimelineValue = State.GetCompletedTimelineValue();
    auto Free = std::ranges::find_if(State.PreFrameBatches, [&](const PreFrameBatch& Batch) {
        return Batch.RetireTimelineValue <= CompletedTimelineValue;
    });
    if (Free == State.PreFrameBatches.end()) {
        PreFrameBatch Batch{};
        if (!CreateCommands(State, Batch.Pool, Batch.Command)) {
            vkDestroyCommandPool(State.LogicalDevice, Batch.Pool, nullptr);
            return VK_NULL_HANDLE;
        }
        Free = State.PreFrameBatches.insert(State.PreFrameBatches.end(), Batch);
    }
    if (vkResetCommandPool(State.LogicalDevice, Free->Pool, 0) != VK_SUCCESS || !BeginOneTimeCommands(Free->Command)) {
        return VK_NULL_HANDLE;
    }
    State.OpenPreFrameBatch = static_cast<usize>(std::distance(State.PreFrameBatches.begin(), Free));
    return Free->Command;
}

// Ends the open batch, which then goes out with the next submit. Null when nothing was recorded.
[[nodiscard]] VkCommandBuffer ClosePreFrameBatch(DeviceImplState& State) {
    if (!State.OpenPreFrameBatch.has_value()) {
        return VK_NULL_HANDLE;
    }
    PreFrameBatch& Batch = State.PreFrameBatches[*State.OpenPreFrameBatch];
    State.OpenPreFrameBatch.reset();
    State.OpenPreFrameStagingBytes = 0;
    Batch.RetireTimelineValue = State.NextTimelineValue + 1ULL;
    if (vkEndCommandBuffer(Batch.Command) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkEndCommandBuffer failed for the work before a frame; its uploads are lost");
        return VK_NULL_HANDLE;
    }
    return Batch.Command;
}

// Submits the work recorded before the frame and then the frame, after all work submitted before them, and moves the
// timeline one step on. FrameCommand is null when only the work before it goes out. ToPresent is the swapchain image
// the frame draws to, if any.
[[nodiscard]] bool SubmitCommands(
    DeviceImplState& State,
    VkCommandBuffer FrameCommand,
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

    std::vector<VkCommandBufferSubmitInfo> Commands;
    for (VkCommandBuffer Command : {ClosePreFrameBatch(State), FrameCommand}) {
        if (Command != VK_NULL_HANDLE) {
            Commands.push_back({.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = Command});
        }
    }
    const VkSubmitInfo2 Submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = static_cast<u32>(Waits.size()),
        .pWaitSemaphoreInfos = Waits.data(),
        .commandBufferInfoCount = static_cast<u32>(Commands.size()),
        .pCommandBufferInfos = Commands.data(),
        .signalSemaphoreInfoCount = static_cast<u32>(Signals.size()),
        .pSignalSemaphoreInfos = Signals.data(),
    };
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

bool Device::RecordBeforeFrame(const std::function<void(CommandList&)>& RecordFunction) {
    PLANA_PROFILE_SCOPE("Rhi::RecordBeforeFrame");
    if (!IsInitialized() || Impl->DeviceLost || !RecordFunction) {
        return false;
    }
    VkCommandBuffer Native = GetOpenPreFrameCommands(*Impl);
    if (Native == VK_NULL_HANDLE) {
        return false;
    }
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
    vkResetFences(Impl->LogicalDevice, 1, &Frame.InFlightFence);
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
        if (Impl->OpenPreFrameBatch.has_value() && !Impl->FrameActive && !Impl->DeviceLost) {
            Impl->DeviceLost = !SubmitCommands(*Impl, VK_NULL_HANDLE, VK_NULL_HANDLE, nullptr);
        }
        vkDeviceWaitIdle(Impl->LogicalDevice);
        HarvestFrameTimestamps(*Impl, Impl->Frames[Impl->LastSubmittedFrameSlot]);
        CollectGarbage();
    }
}

u64 Device::GetWaitIdleCount() const noexcept {
    return Impl->WaitIdleCount;
}

u64 Device::GetUploadCount() const noexcept {
    return Impl->UploadCount;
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
        Pending.RetireTimelineValue = std::min(Pending.RetireTimelineValue, Impl->GetSafeRetireTimelineValue());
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
