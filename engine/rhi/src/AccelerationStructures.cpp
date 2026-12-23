#include <algorithm>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

[[nodiscard]] u64 AlignUp(u64 Value, u64 Alignment) noexcept {
    return ((Value + Alignment - 1ULL) / Alignment) * Alignment;
}

[[nodiscard]] VkDeviceAddress GetBufferAddress(const DeviceImplState& State, BufferHandle Handle) noexcept {
    const BufferSlot* Slot = State.FindBuffer(Handle);
    return Slot != nullptr ? Slot->DeviceAddress : 0;
}

[[nodiscard]] VkDeviceAddress GetAlignedScratchAddress(const DeviceImplState& State, BufferHandle Scratch) noexcept {
    const VkDeviceAddress Address = GetBufferAddress(State, Scratch);
    return Address == 0 ? 0 : AlignUp(Address, State.ScratchAlignmentBytes);
}

[[nodiscard]] VkAccelerationStructureGeometryKHR MakeTriangleGeometry(
    const DeviceImplState& State,
    const BottomLevelDescription& Description,
    const BottomLevelGeometry& Geometry
) noexcept {
    VkAccelerationStructureGeometryKHR Result{};
    Result.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    Result.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    Result.flags = Geometry.Opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
    VkAccelerationStructureGeometryTrianglesDataKHR& Triangles = Result.geometry.triangles;
    Triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    Triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    Triangles.vertexData.deviceAddress = GetBufferAddress(State, Description.VertexBuffer) + Geometry.VertexOffsetBytes;
    Triangles.vertexStride = Description.VertexStrideBytes;
    Triangles.maxVertex = Geometry.VertexCount > 0u ? Geometry.VertexCount - 1u : 0u;
    Triangles.indexType = VK_INDEX_TYPE_UINT32;
    Triangles.indexData.deviceAddress = GetBufferAddress(State, Description.IndexBuffer) + Geometry.IndexOffsetBytes;
    return Result;
}

[[nodiscard]] std::vector<VkAccelerationStructureGeometryKHR> MakeTriangleGeometries(
    const DeviceImplState& State,
    const BottomLevelDescription& Description
) {
    std::vector<VkAccelerationStructureGeometryKHR> Result;
    Result.reserve(Description.Geometries.size());
    for (const BottomLevelGeometry& Geometry : Description.Geometries) {
        Result.push_back(MakeTriangleGeometry(State, Description, Geometry));
    }
    return Result;
}

[[nodiscard]] VkAccelerationStructureGeometryKHR MakeInstanceGeometry(VkDeviceAddress InstanceAddress) noexcept {
    VkAccelerationStructureGeometryKHR Result{};
    Result.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    Result.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    Result.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    Result.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    Result.geometry.instances.arrayOfPointers = VK_FALSE;
    Result.geometry.instances.data.deviceAddress = InstanceAddress;
    return Result;
}

[[nodiscard]] VkAccelerationStructureBuildGeometryInfoKHR MakeBuildInfo(
    VkAccelerationStructureTypeKHR Type,
    std::span<const VkAccelerationStructureGeometryKHR> Geometries,
    bool AllowRefit
) noexcept {
    VkAccelerationStructureBuildGeometryInfoKHR Info{};
    Info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    Info.type = Type;
    Info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    Info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    if (AllowRefit) {
        Info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    }
    Info.geometryCount = static_cast<u32>(Geometries.size());
    Info.pGeometries = Geometries.data();
    return Info;
}

[[nodiscard]] bool CreateStructureStorage(
    DeviceImplState& State,
    AccelerationStructureSlot& Slot,
    VkAccelerationStructureTypeKHR Type,
    const VkAccelerationStructureBuildGeometryInfoKHR& BuildInfo,
    std::span<const u32> PrimitiveCounts,
    const std::string& DebugName
) {
    VkAccelerationStructureBuildSizesInfoKHR Sizes{};
    Sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(
        State.LogicalDevice,
        VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &BuildInfo,
        PrimitiveCounts.data(),
        &Sizes
    );
    Slot.StorageBuffer = CreateBufferWithUsage(
        State,
        BufferDescription{
            .SizeBytes = Sizes.accelerationStructureSize,
            .Usage = BufferUsage::ShaderDeviceAddress,
            .Memory = MemoryUsage::GpuOnly,
            .DebugName = DebugName + "Storage",
        },
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    );
    Slot.ScratchBuffer = CreateBufferWithUsage(
        State,
        BufferDescription{
            .SizeBytes = Sizes.buildScratchSize + State.ScratchAlignmentBytes,
            .Usage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress,
            .Memory = MemoryUsage::GpuOnly,
            .DebugName = DebugName + "Scratch",
        },
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    );
    const BufferSlot* Storage = State.FindBuffer(Slot.StorageBuffer);
    if (Storage == nullptr || State.FindBuffer(Slot.ScratchBuffer) == nullptr) {
        return false;
    }

    VkAccelerationStructureCreateInfoKHR CreateInfo{};
    CreateInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    CreateInfo.buffer = Storage->Buffer;
    CreateInfo.size = Sizes.accelerationStructureSize;
    CreateInfo.type = Type;
    if (vkCreateAccelerationStructureKHR(State.LogicalDevice, &CreateInfo, nullptr, &Slot.Structure) != VK_SUCCESS) {
        PLANA_LOG_ERROR("vkCreateAccelerationStructureKHR failed ({})", DebugName);
        Slot.Structure = VK_NULL_HANDLE;
        return false;
    }
    VkAccelerationStructureDeviceAddressInfoKHR AddressInfo{};
    AddressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddressInfo.accelerationStructure = Slot.Structure;
    Slot.Address = vkGetAccelerationStructureDeviceAddressKHR(State.LogicalDevice, &AddressInfo);
    return true;
}

void RecordMemoryBarrier(
    VkCommandBuffer Command,
    VkPipelineStageFlags2 SourceStages,
    VkAccessFlags2 SourceAccess,
    VkPipelineStageFlags2 DestinationStages,
    VkAccessFlags2 DestinationAccess
) {
    VkMemoryBarrier2 Barrier{};
    Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    Barrier.srcStageMask = SourceStages;
    Barrier.srcAccessMask = SourceAccess;
    Barrier.dstStageMask = DestinationStages;
    Barrier.dstAccessMask = DestinationAccess;
    VkDependencyInfo Dependency{};
    Dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    Dependency.memoryBarrierCount = 1;
    Dependency.pMemoryBarriers = &Barrier;
    vkCmdPipelineBarrier2(Command, &Dependency);
}

[[nodiscard]] AccelerationStructureHandle StoreAccelerationStructure(
    DeviceImplState& State,
    AccelerationStructureSlot Slot
) {
    u32 SlotIndex = 0;
    if (!State.FreeAccelerationStructureIndices.empty()) {
        SlotIndex = State.FreeAccelerationStructureIndices.back();
        State.FreeAccelerationStructureIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(State.AccelerationStructures.size());
        State.AccelerationStructures.emplace_back();
    }
    AccelerationStructureSlot& Stored = State.AccelerationStructures[SlotIndex];
    const u32 Generation = Stored.Generation;
    Stored = std::move(Slot);
    Stored.Generation = Generation;
    Stored.Alive = true;
    return AccelerationStructureHandle{.Index = SlotIndex, .Generation = Generation};
}

}  // namespace

AccelerationStructureHandle Device::CreateBottomLevelAccelerationStructure(const BottomLevelDescription& Description) {
    const auto HasTriangles = [](const BottomLevelGeometry& Geometry) {
        return Geometry.IndexCount >= 3u && Geometry.VertexCount > 0u;
    };
    if (!IsInitialized() || !Impl->Properties.SupportsRayQuery || Description.Geometries.empty() ||
        !std::ranges::all_of(Description.Geometries, HasTriangles) || Description.VertexStrideBytes < 12u ||
        Impl->FindBuffer(Description.VertexBuffer) == nullptr || Impl->FindBuffer(Description.IndexBuffer) == nullptr) {
        return {};
    }
    AccelerationStructureSlot Slot{};
    Slot.BottomLevel = Description;
    const std::vector<VkAccelerationStructureGeometryKHR> Geometries = MakeTriangleGeometries(*Impl, Description);
    std::vector<u32> TriangleCounts;
    TriangleCounts.reserve(Description.Geometries.size());
    for (const BottomLevelGeometry& Geometry : Description.Geometries) {
        TriangleCounts.push_back(Geometry.IndexCount / 3u);
    }
    if (!CreateStructureStorage(
            *Impl,
            Slot,
            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, Geometries, Description.AllowRefit),
            TriangleCounts,
            Description.DebugName.empty() ? std::string("BottomLevel") : Description.DebugName
        )) {
        DestroyBuffer(Slot.StorageBuffer);
        DestroyBuffer(Slot.ScratchBuffer);
        return {};
    }
    return StoreAccelerationStructure(*Impl, std::move(Slot));
}

AccelerationStructureHandle Device::CreateTopLevelAccelerationStructure(u32 MaxInstances, std::string_view DebugName) {
    if (!IsInitialized() || !Impl->Properties.SupportsRayQuery || MaxInstances == 0u) {
        return {};
    }
    const std::string Name = DebugName.empty() ? std::string("TopLevel") : std::string(DebugName);
    AccelerationStructureSlot Slot{};
    Slot.IsTopLevel = true;
    Slot.MaxInstances = MaxInstances;
    bool Created = true;
    for (u32 Index = 0; Index < Slot.InstanceBuffers.size(); ++Index) {
        Slot.InstanceBuffers[Index] = CreateBufferWithUsage(
            *Impl,
            BufferDescription{
                .SizeBytes = static_cast<u64>(MaxInstances) * sizeof(VkAccelerationStructureInstanceKHR),
                .Usage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress,
                .Memory = MemoryUsage::CpuToGpu,
                .DebugName = Name + "Instances" + std::to_string(Index),
            },
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
        );
        Created = Created && Impl->FindBuffer(Slot.InstanceBuffers[Index]) != nullptr;
    }
    const VkAccelerationStructureGeometryKHR Geometry = MakeInstanceGeometry(0);
    const VkAccelerationStructureBuildGeometryInfoKHR BuildInfo =
        MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, {&Geometry, 1u}, false);
    if (!Created ||
        !CreateStructureStorage(
            *Impl,
            Slot,
            VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
            BuildInfo,
            {&MaxInstances, 1u},
            Name
        )) {
        for (BufferHandle Buffer : Slot.InstanceBuffers) {
            DestroyBuffer(Buffer);
        }
        DestroyBuffer(Slot.StorageBuffer);
        DestroyBuffer(Slot.ScratchBuffer);
        return {};
    }
    std::ranges::transform(Slot.InstanceBuffers, Slot.BindlessInstances.begin(), [this](BufferHandle Buffer) {
        return RegisterBindlessStorageBuffer(Buffer);
    });
    return StoreAccelerationStructure(*Impl, std::move(Slot));
}

void Device::DestroyAccelerationStructure(AccelerationStructureHandle Handle) {
    if (!IsInitialized() || Impl->FindAccelerationStructure(Handle) == nullptr) {
        return;
    }
    AccelerationStructureSlot& Slot = Impl->AccelerationStructures[Handle.Index];

    DeferredDeletionEntry Entry{};
    Entry.RetireTimelineValue = Impl->GetSafeRetireTimelineValue();
    Entry.Kind = DeferredResourceKind::AccelerationStructure;
    Entry.AccelerationStructure = Slot.Structure;
    if (GetCompletedTimelineValue() >= Entry.RetireTimelineValue) {
        DestroyDeferredEntryNow(*Impl, Entry);
    } else {
        Impl->PendingDeletions.push_back(std::move(Entry));
    }
    DestroyBuffer(Slot.StorageBuffer);
    DestroyBuffer(Slot.ScratchBuffer);
    for (usize Index = 0; Index < Slot.InstanceBuffers.size(); ++Index) {
        if (Slot.BindlessInstances[Index] != InvalidBindlessIndex) {
            UnregisterBindlessStorageBuffer(Slot.BindlessInstances[Index]);
        }
        DestroyBuffer(Slot.InstanceBuffers[Index]);
    }

    const u32 NextGeneration = (Slot.Generation + 1u == 0u) ? 1u : Slot.Generation + 1u;
    Slot = AccelerationStructureSlot{};
    Slot.Generation = NextGeneration;
    Impl->FreeAccelerationStructureIndices.push_back(Handle.Index);
}

u32 Device::GetBindlessInstances(AccelerationStructureHandle TopLevel) const {
    const AccelerationStructureSlot* Slot = IsInitialized() ? Impl->FindAccelerationStructure(TopLevel) : nullptr;
    return Slot != nullptr ? Slot->BindlessInstances[Impl->CurrentFrameSlot % Slot->BindlessInstances.size()]
                           : InvalidBindlessIndex;
}

void Device::SetSceneAccelerationStructure(AccelerationStructureHandle TopLevel) {
    const AccelerationStructureSlot* Slot = IsInitialized() ? Impl->FindAccelerationStructure(TopLevel) : nullptr;
    if (Slot == nullptr || !Slot->IsTopLevel) {
        return;
    }
    VkWriteDescriptorSetAccelerationStructureKHR StructureInfo{};
    StructureInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    StructureInfo.accelerationStructureCount = 1;
    StructureInfo.pAccelerationStructures = &Slot->Structure;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.pNext = &StructureInfo;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = 4;
    Write.dstArrayElement = 0;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
}

void CommandList::BuildBottomLevelAccelerationStructures(std::span<const BottomLevelBuild> Builds) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (!IsValid() || Builds.empty()) {
        return;
    }
    const DeviceImplState& State = *OwnerDevice->Impl;
    std::vector<std::vector<VkAccelerationStructureGeometryKHR>> Geometries;
    std::vector<std::vector<VkAccelerationStructureBuildRangeInfoKHR>> Ranges;
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> Infos;
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> RangePointers;
    Geometries.reserve(Builds.size());
    Ranges.reserve(Builds.size());
    for (const BottomLevelBuild& Build : Builds) {
        const AccelerationStructureSlot* Slot = State.FindAccelerationStructure(Build.BottomLevel);
        if (Slot == nullptr || Slot->IsTopLevel) {
            continue;
        }
        Geometries.push_back(MakeTriangleGeometries(State, Slot->BottomLevel));
        std::vector<VkAccelerationStructureBuildRangeInfoKHR>& SlotRanges = Ranges.emplace_back();
        for (const BottomLevelGeometry& Geometry : Slot->BottomLevel.Geometries) {
            SlotRanges.push_back(VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = Geometry.IndexCount / 3u});
        }
        VkAccelerationStructureBuildGeometryInfoKHR& Info = Infos.emplace_back(MakeBuildInfo(
            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            Geometries.back(),
            Slot->BottomLevel.AllowRefit
        ));
        if (Build.Refit) {
            Info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
            Info.srcAccelerationStructure = Slot->Structure;
        }
        Info.dstAccelerationStructure = Slot->Structure;
        Info.scratchData.deviceAddress = GetAlignedScratchAddress(State, Slot->ScratchBuffer);
        RangePointers.push_back(SlotRanges.data());
    }
    if (Infos.empty()) {
        return;
    }
    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    RecordMemoryBarrier(
        Command,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_WRITE_BIT,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR
    );
    vkCmdBuildAccelerationStructuresKHR(Command, static_cast<u32>(Infos.size()), Infos.data(), RangePointers.data());
}

void CommandList::BuildTopLevelAccelerationStructure(
    AccelerationStructureHandle TopLevel,
    std::span<const AccelerationStructureInstance> Instances
) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    const DeviceImplState& State = *OwnerDevice->Impl;
    const AccelerationStructureSlot* Slot = State.FindAccelerationStructure(TopLevel);
    if (!IsValid() || Slot == nullptr || !Slot->IsTopLevel) {
        return;
    }
    const BufferHandle InstanceBuffer = Slot->InstanceBuffers[State.CurrentFrameSlot % Slot->InstanceBuffers.size()];
    const BufferSlot* Records = State.FindBuffer(InstanceBuffer);
    if (Records == nullptr || Records->AllocationInfo.pMappedData == nullptr) {
        return;
    }
    auto* Mapped = static_cast<VkAccelerationStructureInstanceKHR*>(Records->AllocationInfo.pMappedData);
    u32 Count = 0;
    for (const AccelerationStructureInstance& Instance : Instances) {
        if (Count >= Slot->MaxInstances) {
            break;
        }
        const AccelerationStructureSlot* Bottom = State.FindAccelerationStructure(Instance.BottomLevel);
        VkAccelerationStructureInstanceKHR Record{};
        std::memcpy(&Record.transform.matrix[0][0], Instance.Transform.data(), sizeof(Record.transform.matrix));
        Record.instanceCustomIndex = Instance.CustomIndex & 0xFFFFFFu;
        Record.mask = Instance.Mask;
        Record.instanceShaderBindingTableRecordOffset = 0;
        Record.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        // Without a structure the instance stays in the list, so that every other one keeps its place in it.
        Record.accelerationStructureReference = Bottom != nullptr && !Bottom->IsTopLevel ? Bottom->Address : 0u;
        std::memcpy(&Mapped[Count], &Record, sizeof(Record));
        ++Count;
    }
    vmaFlushAllocation(State.Allocator, Records->Allocation, 0, VK_WHOLE_SIZE);

    auto* Command = static_cast<VkCommandBuffer>(NativeCommand);
    RecordMemoryBarrier(
        Command,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR
    );
    const VkAccelerationStructureGeometryKHR Geometry = MakeInstanceGeometry(Records->DeviceAddress);
    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo =
        MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, {&Geometry, 1u}, false);
    BuildInfo.dstAccelerationStructure = Slot->Structure;
    BuildInfo.scratchData.deviceAddress = GetAlignedScratchAddress(State, Slot->ScratchBuffer);
    VkAccelerationStructureBuildRangeInfoKHR Range{};
    Range.primitiveCount = Count;
    const VkAccelerationStructureBuildRangeInfoKHR* Ranges = &Range;
    vkCmdBuildAccelerationStructuresKHR(Command, 1, &BuildInfo, &Ranges);
    RecordMemoryBarrier(
        Command,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR
    );
}

}  // namespace plana::rhi
