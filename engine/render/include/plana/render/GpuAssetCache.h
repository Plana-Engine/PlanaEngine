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
    core::Vec4 DielectricSpecular{0.04f, 0.04f, 0.04f, 1.0f};
    core::Vec4 ClearcoatParams{0.0f, 0.0f, 0.0f, 0.0f};
    u32 DetailNormalBindlessIndex = 0xFFFFFFFFu;
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
    u32 ToonControlBindlessIndex = 0xFFFFFFFFu;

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

    // Samples every 2D texture with MaterialSampler from now on; a change waits for the GPU. The sampler must outlive
    // the cache.
    void SetMaterialSampler(rhi::SamplerHandle MaterialSampler);

    [[nodiscard]] GpuSubmeshDrawSlice GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept;
    [[nodiscard]] u32 ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading);
    [[nodiscard]] u32 ResolveTexture(asset::AssetManager& Assets, std::string_view LogicalPath, bool WaitIfLoading);
    [[nodiscard]] bool IsMaterialDoubleSided(u32 MaterialIndex) const noexcept;
    [[nodiscard]] bool IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept;
    [[nodiscard]] const GpuMaterialData* FindMaterialData(u32 MaterialIndex) const noexcept;
    void SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::span<const std::string> FindMeshMorphTargetNames(
        std::string_view MeshLogicalPath
    ) const noexcept;
    [[nodiscard]] std::span<const f32> FindMeshDefaultMorphWeights(std::string_view MeshLogicalPath) const noexcept;

    [[nodiscard]] bool ResolveCookedMesh(
        asset::AssetManager& Assets,
        std::string_view MeshLogicalPath,
        std::string_view MaterialOverridePath,
        bool WaitIfLoading,
        std::vector<GpuSubmeshDrawSlice>& OutSlices
    );

    void SyncMaterialBuffer();

    u32 EvictUnreferenced(const asset::AssetManager& Assets);

    void MarkAllUnused();
    u32 ReleaseUnused(std::span<const std::string> ReferencedPaths);

    [[nodiscard]] rhi::BufferHandle GetVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetIndexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetExtraVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetSkinVertexBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetMorphDeltaBuffer() const noexcept;
    [[nodiscard]] rhi::BufferHandle GetMaterialBuffer() const noexcept;

    [[nodiscard]] u32 GetVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetIndexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetVertexCapacity() const noexcept;
    [[nodiscard]] u64 GetGeometryRevision() const noexcept;
    [[nodiscard]] u32 GetExtraVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetSkinVertexBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetMorphDeltaBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetMaterialBindlessIndex() const noexcept;
    [[nodiscard]] u32 GetDefaultWhiteBindlessIndex() const noexcept;
    [[nodiscard]] std::string_view GetMaterialCustomShaderPath(u32 MaterialIndex) const noexcept;

    [[nodiscard]] usize GetLastFrameUploadedBytes() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
