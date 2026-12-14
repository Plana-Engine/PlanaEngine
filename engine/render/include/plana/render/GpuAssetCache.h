#pragma once

#include <array>
#include <memory>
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

// Matches GpuMaterialData in engine/render/shaders/PbrCommon.slang (208 bytes = 13 * 16B).
struct GpuMaterialData {
    core::Vec4 BaseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 EmissiveAndNormalScale{0.0f, 0.0f, 0.0f, 1.0f};
    core::Vec4 PbrFactors{0.0f, 0.85f, 1.0f, 0.5f};
    u32 AlbedoBindlessIndex = 0;
    u32 NormalBindlessIndex = 0;
    u32 OrmBindlessIndex = 0;
    u32 EmissiveBindlessIndex = 0;
    u32 CustomBindlessIndex = 0;
    u32 ShadingModel = 0;
    u32 MaterialFlags = 0;
    u32 PartRole = 0;
    core::Vec4 CustomParams{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 ToonParams{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ShadeColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 OutlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    u32 RampBindlessIndex = 0xFFFFFFFFu;
    u32 FaceSdfBindlessIndex = 0xFFFFFFFFu;
    u32 MatCapBindlessIndex = 0xFFFFFFFFu;
    u32 ToonFlags = 0;
    // Lit PBR: rgb = dielectric F0 (from IOR and KHR_materials_specular), a = dielectric F90 (specular factor).
    core::Vec4 DielectricSpecular{0.04f, 0.04f, 0.04f, 1.0f};
    // Lit PBR: x = clearcoat factor, y = clearcoat roughness, zw = reserved.
    core::Vec4 ClearcoatParams{0.0f, 0.0f, 0.0f, 0.0f};
    // Lit PBR: tiling detail normal map (0xFFFFFFFF = none), its UV scale and normal strength.
    u32 DetailNormalBindlessIndex = 0xFFFFFFFFu;
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
    u32 Reserved0 = 0;

    constexpr bool operator==(const GpuMaterialData&) const noexcept = default;
};
static_assert(sizeof(GpuMaterialData) == 208, "GpuMaterialData must be 208 bytes");

// GpuMaterialData::DielectricSpecular for a Lit PBR material: F0 = min(((Ior - 1) / (Ior + 1))^2 * SpecularColor, 1)
// * SpecularFactor and F90 = SpecularFactor (glTF KHR_materials_ior + KHR_materials_specular).
[[nodiscard]] core::Vec4 ComputeDielectricSpecular(const asset::MaterialBinaryDescription& Description) noexcept;

struct GpuLodDrawRange {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    f32 ScreenError = 0.0f;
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

// GPU-side cache consuming CPU-loaded assets from plana::asset::AssetManager.
// Owns the Unified Geometry Arena (Vertex + ExtraAttribute + Index buffers) for single-call
// GPU-Driven DrawIndexedIndirectCount, Bindless Texture & Material tables, budgeted per-frame
// async uploads, and RHI Deferred Deletion retirement on asset eviction.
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

    // Resolves procedural shape slice in the unified geometry arena.
    [[nodiscard]] GpuSubmeshDrawSlice GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept;
    [[nodiscard]] u32 ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading);
    // Bindless index of the cooked texture at LogicalPath (loading and uploading it on first use when WaitIfLoading),
    // or rhi::Device::InvalidBindlessIndex while it is not resident or when it does not exist.
    [[nodiscard]] u32 ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitIfLoading);
    [[nodiscard]] bool IsMaterialDoubleSided(u32 MaterialIndex) const noexcept;
    [[nodiscard]] bool IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept;
    // Read-only view of the resolved GPU material (shading model, Toon part role & flags).
    [[nodiscard]] const GpuMaterialData* FindMaterialData(u32 MaterialIndex) const noexcept;
    // Material values to use instead of the cooked ones from now on (RenderScene::MaterialOverrides; null = none).
    void SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::span<const std::string> FindMeshMorphTargetNames(
        std::string_view MeshLogicalPath
    ) const noexcept;
    [[nodiscard]] std::span<const f32> FindMeshDefaultMorphWeights(std::string_view MeshLogicalPath) const noexcept;

    // Requests/uploads cooked mesh + referenced materials/textures from AssetManager.
    // Returns true and populates OutSlices once geometry is resident in VRAM (returns false while
    // still streaming asynchronously unless WaitIfLoading == true).
    [[nodiscard]] bool ResolveCookedMesh(
        asset::AssetManager& Assets,
        std::string_view MeshLogicalPath,
        std::string_view MaterialOverridePath,
        bool WaitIfLoading,
        std::vector<GpuSubmeshDrawSlice>& OutSlices
    );

    // Flushes dirty GPU material table entries before rendering.
    void SyncMaterialBuffer();

    // Retires GPU textures, Bindless slots, and geometry ranges whose CPU AssetManager handles
    // were unloaded.
    u32 EvictUnreferenced(const asset::AssetManager& Assets);

    // Starts a use scan: what the Resolve* calls touch from here on counts as used. A new scene marks before its first
    // frame and releases after it, so the meshes, materials and textures only the old scene used leave VRAM.
    void MarkAllUnused();
    // Frees every mesh, material and texture that is neither touched by a Resolve* call since MarkAllUnused nor named
    // by ReferencedPaths (a path keeps itself and what lies under it: a model keeps its submeshes), nor used by a kept
    // mesh or material, and releases its asset lease (AssetManager::CollectUnreferenced then drops the CPU copy).
    // Returns how many were freed.
    u32 ReleaseUnused(std::span<const std::string> ReferencedPaths);

    [[nodiscard]] rhi::BufferHandle GetVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetIndexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetExtraVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetSkinVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetMorphDeltaBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetMaterialBuffer() const noexcept;

    // The vertex (PbrStaticVertex) and index (u32) arenas as storage buffers, for shaders that read the triangle a ray
    // hit; every arena buffer is also ray tracing build input.
    [[nodiscard]] u32 GetVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetIndexBindlessIndex() const noexcept;
    // Vertices the vertex arena holds (an upper bound for any mesh's index values from its base vertex).
    [[nodiscard]] u32 GetVertexCapacity() const noexcept;
    // Changes whenever freed mesh geometry returns to the arenas, so a range may later hold another mesh: anything
    // keyed by arena ranges (ray tracing structures) must be rebuilt.
    [[nodiscard]] u64 GetGeometryRevision() const noexcept;
    [[nodiscard]] u32 GetExtraVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetSkinVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetMorphDeltaBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetMaterialBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetDefaultWhiteBindlessIndex() const noexcept;

    [[nodiscard]] usize GetLastFrameUploadedBytes() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
