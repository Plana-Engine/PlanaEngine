#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"
#include "plana/rhi/Device.h"

namespace plana::render {

class GraphBuffer;
struct GpuMaterialData;

[[nodiscard]] core::Vec4 ComputeDielectricSpecular(const asset::MaterialBinaryDescription& Description) noexcept;

// Which way round the triangles of a mesh are drawn. A transform that mirrors turns them over, so it needs Reversed to
// show the outside.
enum class MeshWinding : u8 {
    AsCooked,
    Reversed,
};

struct GpuLodDrawRange {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    // How far the level strays from the full mesh before the object is scaled.
    f32 SimplifyErrorM = 0.0f;
    u32 DeformedVertexCount = 0;  // 0 in a mesh without bones and morph targets.
};

struct GpuSubmeshDrawSlice {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    u32 ExtraVertexBase = 0;
    u32 SkinVertexBase = 0;
    u32 MorphDeltaBase = 0;
    u32 MorphVertexStride = 0;
    u32 MorphTargetCount = 0;
    u32 MaterialIndex = 0;
    u32 VertexFlags = 0;
    u32 LodCount = 1;
    std::array<GpuLodDrawRange, 4> Lods{};
    bool DoubleSided = false;
    bool AlphaBlend = false;
    core::Vec3 LocalSphereCenter{0.0f, 0.0f, 0.0f};
    f32 LocalSphereRadius = 1.0f;
};

class GpuAssetCache {
public:
    GpuAssetCache();
    ~GpuAssetCache();

    GpuAssetCache(const GpuAssetCache&) = delete;
    GpuAssetCache& operator=(const GpuAssetCache&) = delete;

    [[nodiscard]] bool Initialize(
        rhi::Device& InDevice,
        rhi::SamplerHandle MaterialSampler,
        usize MaxUploadBytesPerFrame = 16ULL * 1024ULL * 1024ULL
    );
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void BeginFrameUploads();
    // True when an asset resolved since BeginFrameUploads is still loading or over the frame's upload budget.
    [[nodiscard]] bool HasAssetsLeft() const noexcept;

    void SetMaterialSampler(rhi::SamplerHandle MaterialSampler);

    [[nodiscard]] GpuSubmeshDrawSlice GetProceduralSlice(
        RenderMeshKind Kind,
        bool UseCheckerboard,
        MeshWinding Winding
    ) const noexcept;
    // Puts triangles in the index buffer for good and returns the place of the first index.
    [[nodiscard]] std::optional<u32> UploadIndices(std::span<const u32> Indices);
    [[nodiscard]] u32 ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading);
    u32 ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitIfLoading);
    [[nodiscard]] bool IsMaterialDoubleSided(u32 MaterialIndex) const noexcept;
    [[nodiscard]] bool IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept;
    [[nodiscard]] bool IsMaterialAlphaMask(u32 MaterialIndex) const noexcept;
    [[nodiscard]] const GpuMaterialData* FindMaterialData(u32 MaterialIndex) const noexcept;
    void SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::span<const std::string> FindMeshMorphTargetNames(core::StringId MeshLogicalPath) const noexcept;
    [[nodiscard]] std::span<const f32> FindMeshDefaultMorphWeights(core::StringId MeshLogicalPath) const noexcept;

    // Empty until the mesh is on the GPU. Valid until the same mesh is resolved again.
    [[nodiscard]] std::span<const GpuSubmeshDrawSlice> ResolveCookedMesh(
        asset::AssetManager& Assets,
        core::StringId MeshLogicalPath,
        core::StringId MaterialOverridePath,
        MeshWinding Winding,
        bool WaitIfLoading
    );

    // Where the copies start in the mesh copy buffer; uploads them on their first use. Empty when they do not fit.
    [[nodiscard]] std::optional<u32> ResolveMeshCopies(const std::shared_ptr<const RenderMeshCopies>& Copies);

    void SyncMaterialBuffer();

    void MarkAllUnused();
    u32 ReleaseUnused(std::span<const std::string> ReferencedPaths);

    [[nodiscard]] GraphBuffer& GetVertexBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetIndexBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetExtraVertexBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetSkinVertexBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetMorphDeltaBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetMaterialBuffer() noexcept;
    [[nodiscard]] GraphBuffer& GetMeshCopyBuffer() noexcept;
    // Reserves room in the vertex buffer for this frame's deformed vertices and returns its first vertex. The room is
    // shared by all callers and moves when it grows. Empty when the vertex buffer cannot grow.
    [[nodiscard]] std::optional<u32> ReserveDeformedVertices(u32 VertexCount);

    [[nodiscard]] u32 GetVertexCapacity() const noexcept;
    // Changes when an address inside the vertex or the index buffer may no longer hold what it held.
    [[nodiscard]] u64 GetGeometryRevision() const noexcept;
    // Changes when a mesh, a texture or a material on the GPU may look different.
    [[nodiscard]] u64 GetContentRevision() const noexcept;
    [[nodiscard]] u32 GetDefaultWhiteBindlessIndex() const noexcept;
    [[nodiscard]] std::string_view GetMaterialCustomShaderPath(u32 MaterialIndex) const noexcept;

    [[nodiscard]] usize GetLastFrameUploadedBytes() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] bool HasMaterialFlag(u32 MaterialIndex, u32 Flag) const noexcept;

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
