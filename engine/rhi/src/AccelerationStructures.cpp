#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

// Stands in for InactiveInstanceTransform on Lavapipe: Mesa 26.2.4 counts only the active instances but numbers all of
// them, so every inactive one leaves an instance at the end of the list without its data, and a ray to it crashes.
constexpr std::array<f32, 12>
    OutOfReachTransform{1e-3f, 0.0f, 0.0f, 0.0f, 0.0f, 1e-3f, 0.0f, -1e5f, 0.0f, 0.0f, 1e-3f, 0.0f};

[[nodiscard]] VkDeviceAddress GetBufferAddress(const DeviceImplState& State, BufferHandle Handle) noexcept {
    const BufferObject* Structure = State.Buffers.Find(Handle);
    return Structure != nullptr ? Structure->DeviceAddress : 0;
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
    Triangles.vertexData.deviceAddress = GetBufferAddress(State, Description.VertexBuffer);
    Triangles.vertexStride = Description.VertexStrideBytes;
    Triangles.maxVertex = Description.VertexBufferCount - 1u;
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
    // A structure that moves is refitted every frame, which costs more than its rays gain from a better one.
    Info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    if (AllowRefit) {
        Info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
            VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    }
    Info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    Info.geometryCount = static_cast<u32>(Geometries.size());
    Info.pGeometries = Geometries.data();
    return Info;
}

[[nodiscard]] bool CreateStructureWithBuffers(
    DeviceImplState& State,
    AccelerationStructureObject& Structure,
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
    Structure.StorageBuffer = CreateBufferWithUsage(
        State,
        BufferDescription{
            .SizeBytes = Sizes.accelerationStructureSize,
            .Usage = BufferUsage::ShaderDeviceAddress,
            .Memory = MemoryUsage::GpuOnly,
            .DebugName = DebugName + "Storage",
        },
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    );
    Structure.ScratchBuffer = CreateBufferWithUsage(
        State,
        BufferDescription{
            .SizeBytes = std::max(Sizes.buildScratchSize, Sizes.updateScratchSize) + State.ScratchAlignmentBytes,
            .Usage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress,
            .Memory = MemoryUsage::GpuOnly,
            .DebugName = DebugName + "Scratch",
        },
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    );
    const BufferObject* Storage = State.Buffers.Find(Structure.StorageBuffer);
    if (Storage == nullptr || State.Buffers.Find(Structure.ScratchBuffer) == nullptr) {
        return false;
    }

    VkAccelerationStructureCreateInfoKHR CreateInfo{};
    CreateInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    CreateInfo.buffer = Storage->Buffer;
    CreateInfo.size = Sizes.accelerationStructureSize;
    CreateInfo.type = Type;
    if (vkCreateAccelerationStructureKHR(State.LogicalDevice, &CreateInfo, nullptr, &Structure.Structure) !=
        VK_SUCCESS) {
        PLANA_LOG_ERROR("vkCreateAccelerationStructureKHR failed ({})", DebugName);
        Structure.Structure = VK_NULL_HANDLE;
        return false;
    }
    SetDebugName(State, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, Structure.Structure, DebugName);
    VkAccelerationStructureDeviceAddressInfoKHR AddressInfo{};
    AddressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddressInfo.accelerationStructure = Structure.Structure;
    Structure.Address = vkGetAccelerationStructureDeviceAddressKHR(State.LogicalDevice, &AddressInfo);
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

void DestroyOwnedBuffers(Device& Owner, const AccelerationStructureObject& Structure) {
    Owner.DestroyBuffer(Structure.StorageBuffer);
    Owner.DestroyBuffer(Structure.ScratchBuffer);
    for (BufferHandle Buffer : Structure.InstanceBuffers) {
        Owner.DestroyBuffer(Buffer);
    }
}

}  // namespace

AccelerationStructureHandle Device::CreateBottomLevelAccelerationStructure(const BottomLevelDescription& Description) {
    const auto HasTriangles = [&Description](const BottomLevelGeometry& Geometry) {
        return Geometry.IndexCount >= 3u && Geometry.FirstVertex < Description.VertexBufferCount;
    };
    if (!IsInitialized() || !Impl->Properties.SupportsRayQuery || Description.Geometries.empty() ||
        !std::ranges::all_of(Description.Geometries, HasTriangles) || Description.VertexStrideBytes < 12u ||
        Impl->Buffers.Find(Description.VertexBuffer) == nullptr ||
        Impl->Buffers.Find(Description.IndexBuffer) == nullptr) {
        return {};
    }
    AccelerationStructureObject Structure{};
    Structure.BottomLevel = Description;
    const std::vector<VkAccelerationStructureGeometryKHR> Geometries = MakeTriangleGeometries(*Impl, Description);
    std::vector<u32> TriangleCounts;
    TriangleCounts.reserve(Description.Geometries.size());
    for (const BottomLevelGeometry& Geometry : Description.Geometries) {
        TriangleCounts.push_back(Geometry.IndexCount / 3u);
    }
    if (!CreateStructureWithBuffers(
            *Impl,
            Structure,
            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, Geometries, Description.AllowRefit),
            TriangleCounts,
            Description.DebugName.empty() ? std::string("BottomLevel") : Description.DebugName
        )) {
        DestroyOwnedBuffers(*this, Structure);
        return {};
    }
    return Impl->AccelerationStructures.Add(std::move(Structure));
}

AccelerationStructureHandle Device::CreateTopLevelAccelerationStructure(u32 MaxInstances, std::string_view DebugName) {
    if (!IsInitialized() || !Impl->Properties.SupportsRayQuery || MaxInstances == 0u) {
        return {};
    }
    const std::string Name = DebugName.empty() ? std::string("TopLevel") : std::string(DebugName);
    AccelerationStructureObject Structure{};
    Structure.IsTopLevel = true;
    Structure.MaxInstances = MaxInstances;
    bool Created = true;
    for (u32 Index = 0; Index < Structure.InstanceBuffers.size(); ++Index) {
        Structure.InstanceBuffers[Index] = CreateBufferWithUsage(
            *Impl,
            BufferDescription{
                .SizeBytes = static_cast<u64>(MaxInstances) * sizeof(VkAccelerationStructureInstanceKHR),
                .Usage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress,
                .Memory = MemoryUsage::CpuToGpu,
                .DebugName = Name + "Instances" + std::to_string(Index),
            },
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
        );
        Created = Created && Impl->Buffers.Find(Structure.InstanceBuffers[Index]) != nullptr;
    }
    const VkAccelerationStructureGeometryKHR Geometry = MakeInstanceGeometry(0);
    const VkAccelerationStructureBuildGeometryInfoKHR BuildInfo =
        MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, {&Geometry, 1u}, false);
    if (!Created ||
        !CreateStructureWithBuffers(
            *Impl,
            Structure,
            VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
            BuildInfo,
            {&MaxInstances, 1u},
            Name
        )) {
        DestroyOwnedBuffers(*this, Structure);
        return {};
    }
    std::ranges::transform(Structure.InstanceBuffers, Structure.BindlessInstances.begin(), [this](BufferHandle Buffer) {
        return RegisterBindlessStorageBuffer(Buffer);
    });
    return Impl->AccelerationStructures.Add(std::move(Structure));
}

void Device::DestroyAccelerationStructure(AccelerationStructureHandle Handle) {
    const std::optional<AccelerationStructureObject> Structure = Impl->AccelerationStructures.Take(Handle);
    if (!Structure.has_value()) {
        return;
    }
    Retire(*Impl, *Structure);
    for (const u32 Index : Structure->BindlessInstances) {
        if (Index != InvalidBindlessIndex) {
            UnregisterBindlessStorageBuffer(Index);
        }
    }
    DestroyOwnedBuffers(*this, *Structure);
}

void Device::MoveBottomLevelVertices(AccelerationStructureHandle BottomLevel, std::span<const u32> FirstVertices) {
    AccelerationStructureObject* Structure = Impl->AccelerationStructures.Find(BottomLevel);
    if (Structure == nullptr || Structure->BottomLevel.Geometries.size() != FirstVertices.size()) {
        return;
    }
    for (usize Index = 0; Index < FirstVertices.size(); ++Index) {
        Structure->BottomLevel.Geometries[Index].FirstVertex = FirstVertices[Index];
    }
}

u32 Device::GetInstanceBufferBindlessIndex(AccelerationStructureHandle TopLevel) const {
    const AccelerationStructureObject* Structure = Impl->AccelerationStructures.Find(TopLevel);
    return Structure != nullptr
        ? Structure->BindlessInstances[Impl->CurrentFrameSlot % Structure->BindlessInstances.size()]
        : InvalidBindlessIndex;
}

void Device::SetSceneAccelerationStructure(AccelerationStructureHandle TopLevel) {
    const AccelerationStructureObject* Structure = Impl->AccelerationStructures.Find(TopLevel);
    if (Structure == nullptr || !Structure->IsTopLevel) {
        return;
    }
    VkWriteDescriptorSetAccelerationStructureKHR StructureInfo{};
    StructureInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    StructureInfo.accelerationStructureCount = 1;
    StructureInfo.pAccelerationStructures = &Structure->Structure;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.pNext = &StructureInfo;
    Write.dstSet = Impl->BindlessSet;
    Write.dstBinding = DeviceImplState::SceneAccelerationStructureBinding;
    Write.dstArrayElement = 0;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(Impl->LogicalDevice, 1, &Write, 0, nullptr);
}

void CommandList::BuildBottomLevelAccelerationStructures(std::span<const BottomLevelBuild> Builds) {
    PLANA_ASSERT(IsValid(), "CommandList is not valid");
    if (Builds.empty()) {
        return;
    }
    const DeviceImplState& State = *OwnerDevice->Impl;
    struct ListedBuild {
        const AccelerationStructureObject* Structure = nullptr;
        bool Refit = false;
    };
    std::vector<ListedBuild> Listed;
    Listed.reserve(Builds.size());
    usize GeometryCount = 0;
    for (const BottomLevelBuild& Build : Builds) {
        const AccelerationStructureObject* Structure = State.AccelerationStructures.Find(Build.BottomLevel);
        if (Structure != nullptr && !Structure->IsTopLevel) {
            Listed.push_back({.Structure = Structure, .Refit = Build.Refit});
            GeometryCount += Structure->BottomLevel.Geometries.size();
        }
    }
    // The build infos point into both lists, so these never grow past what is reserved here.
    std::vector<VkAccelerationStructureGeometryKHR> Geometries;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> Ranges;
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> Infos;
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> RangePointers;
    Geometries.reserve(GeometryCount);
    Ranges.reserve(GeometryCount);
    Infos.reserve(Listed.size());
    RangePointers.reserve(Listed.size());
    for (const auto& [Structure, Refit] : Listed) {
        const usize First = Geometries.size();
        for (const BottomLevelGeometry& Geometry : Structure->BottomLevel.Geometries) {
            Geometries.push_back(MakeTriangleGeometry(State, Structure->BottomLevel, Geometry));
            Ranges.push_back(
                VkAccelerationStructureBuildRangeInfoKHR{
                    .primitiveCount = Geometry.IndexCount / 3u,
                    .firstVertex = Geometry.FirstVertex,
                }
            );
        }
        VkAccelerationStructureBuildGeometryInfoKHR& Info = Infos.emplace_back(MakeBuildInfo(
            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            std::span(Geometries).subspan(First),
            Structure->BottomLevel.AllowRefit
        ));
        if (Refit) {
            Info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
            Info.srcAccelerationStructure = Structure->Structure;
        }
        Info.dstAccelerationStructure = Structure->Structure;
        Info.scratchData.deviceAddress = GetAlignedScratchAddress(State, Structure->ScratchBuffer);
        RangePointers.push_back(Ranges.data() + First);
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
    const AccelerationStructureObject* Structure = State.AccelerationStructures.Find(TopLevel);
    if (Structure == nullptr || !Structure->IsTopLevel) {
        return;
    }
    const BufferHandle InstanceBuffer =
        Structure->InstanceBuffers[State.CurrentFrameSlot % Structure->InstanceBuffers.size()];
    const BufferObject* Records = State.Buffers.Find(InstanceBuffer);
    if (Records == nullptr || Records->MappedData == nullptr) {
        return;
    }
    auto* Mapped = static_cast<VkAccelerationStructureInstanceKHR*>(Records->MappedData);
    u32 Count = 0;
    for (const AccelerationStructureInstance& Instance : Instances) {
        if (Count >= Structure->MaxInstances) {
            break;
        }
        const AccelerationStructureObject* Bottom = State.AccelerationStructures.Find(Instance.BottomLevel);
        VkAccelerationStructureInstanceKHR Record{};
        const std::array<f32, 12>& Transform =
            State.Properties.IsSoftwareRasterizer && std::isnan(Instance.Transform.front()) ? OutOfReachTransform
                                                                                            : Instance.Transform;
        std::memcpy(&Record.transform.matrix[0][0], Transform.data(), sizeof(Record.transform.matrix));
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
    BuildInfo.dstAccelerationStructure = Structure->Structure;
    BuildInfo.scratchData.deviceAddress = GetAlignedScratchAddress(State, Structure->ScratchBuffer);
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
