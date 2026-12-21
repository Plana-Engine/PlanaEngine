#include "plana/render/GpuAssetCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GpuAssetCacheState.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"

namespace plana::render {

namespace {

constexpr u32 CheckerTextureDimension = 512;

f32 SrgbToLinear(u8 Value) noexcept {
    const f32 C = static_cast<f32>(Value) / 255.0f;
    return C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
}

u8 LinearToSrgb(f32 Linear) noexcept {
    const f32 L = std::clamp(Linear, 0.0f, 1.0f);
    const f32 C = L <= 0.0031308f ? L * 12.92f : 1.055f * std::pow(L, 1.0f / 2.4f) - 0.055f;
    return static_cast<u8>(std::lround(C * 255.0f));
}

std::vector<std::vector<u8>> BuildCheckerMipChain() {
    constexpr u32 SquareTexels = CheckerTextureDimension / interop::CheckerSquaresPerUv;
    std::vector<f32> Linear(static_cast<usize>(CheckerTextureDimension) * CheckerTextureDimension);
    for (u32 Py = 0; Py < CheckerTextureDimension; ++Py) {
        for (u32 Px = 0; Px < CheckerTextureDimension; ++Px) {
            const bool Bright = (((Px / SquareTexels) + (Py / SquareTexels)) % 2u) == 0u;
            Linear[static_cast<usize>(Py) * CheckerTextureDimension + Px] = SrgbToLinear(Bright ? 245u : 172u);
        }
    }

    std::vector<std::vector<u8>> Mips;
    u32 Dimension = CheckerTextureDimension;
    while (true) {
        std::vector<u8>& Pixels = Mips.emplace_back(static_cast<usize>(Dimension) * Dimension * 4u, 255u);
        for (usize Index = 0; Index < Linear.size(); ++Index) {
            const u8 Value = LinearToSrgb(Linear[Index]);
            Pixels[Index * 4u + 0u] = Value;
            Pixels[Index * 4u + 1u] = Value;
            Pixels[Index * 4u + 2u] = Value;
        }
        if (Dimension == 1u) {
            break;
        }
        const u32 Half = Dimension / 2u;
        std::vector<f32> Next(static_cast<usize>(Half) * Half);
        for (u32 Py = 0; Py < Half; ++Py) {
            for (u32 Px = 0; Px < Half; ++Px) {
                const usize Source = static_cast<usize>(Py) * 2u * Dimension + static_cast<usize>(Px) * 2u;
                Next[static_cast<usize>(Py) * Half + Px] = 0.25f *
                    (Linear[Source] + Linear[Source + 1u] + Linear[Source + Dimension] +
                     Linear[Source + Dimension + 1u]);
            }
        }
        Linear = std::move(Next);
        Dimension = Half;
    }
    return Mips;
}

}  // namespace

template <typename MeshPredicate, typename MaterialPredicate, typename TexturePredicate>
u32 GpuAssetCache::ImplState::RetireWhere(
    MeshPredicate RetireMesh,
    MaterialPredicate RetireMaterial,
    TexturePredicate RetireTexture
) {
    u32 Retired = 0;
    Retired += static_cast<u32>(std::erase_if(MeshesByPath, [&](const auto& Entry) {
        if (!RetireMesh(Entry.second)) {
            return false;
        }
        RetireMeshRanges(Entry.second);
        return true;
    }));
    Retired += static_cast<u32>(std::erase_if(MaterialsByPath, [&](const auto& Entry) {
        if (!RetireMaterial(Entry.second)) {
            return false;
        }
        RetireMaterialSlot(Entry.second);
        return true;
    }));
    Retired += static_cast<u32>(std::erase_if(TexturesByPath, [&](const auto& Entry) {
        if (!RetireTexture(Entry.second)) {
            return false;
        }
        RetireTextureResources(Entry.second);
        return true;
    }));
    return Retired;
}

GpuAssetCache::GpuAssetCache()
    : Impl(std::make_unique<ImplState>()) {}

GpuAssetCache::~GpuAssetCache() {
    Shutdown();
}

bool GpuAssetCache::ImplState::CreateArenaBuffers() {
    VertexBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(InitialMaxVertices) * sizeof(asset::PbrStaticVertex),
            .Usage = VertexArenaUsage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrVertexArena",
        }
    );
    ExtraVertexBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(InitialMaxExtraVertices) * sizeof(asset::ExtraMeshVertex),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalExtraVertexArena",
        }
    );
    SkinVertexBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(InitialMaxSkinVertices) * sizeof(asset::SkinnedVertexBinary),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalSkinVertexArena",
        }
    );
    MorphDeltaBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(InitialMaxMorphDeltas) * sizeof(asset::MorphDeltaVertexBinary),
            .Usage =
                rhi::BufferUsage::Storage | rhi::BufferUsage::StagingSource | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalMorphDeltaArena",
        }
    );
    IndexBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(InitialMaxIndices) * sizeof(u32),
            .Usage = IndexArenaUsage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrIndexArena",
        }
    );
    MaterialBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(MaxMaterials) * sizeof(GpuMaterialData),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrMaterialTable",
        }
    );

    if (!VertexBuffer.IsValid() || !ExtraVertexBuffer.IsValid() || !SkinVertexBuffer.IsValid() ||
        !MorphDeltaBuffer.IsValid() || !IndexBuffer.IsValid() || !MaterialBuffer.IsValid()) {
        return false;
    }

    VertexBindlessIndex = Device->RegisterBindlessStorageBuffer(VertexBuffer);
    IndexBindlessIndex = Device->RegisterBindlessStorageBuffer(IndexBuffer);
    ExtraVertexBindlessIndex = Device->RegisterBindlessStorageBuffer(ExtraVertexBuffer);
    SkinVertexBindlessIndex = Device->RegisterBindlessStorageBuffer(SkinVertexBuffer);
    MorphDeltaBindlessIndex = Device->RegisterBindlessStorageBuffer(MorphDeltaBuffer);
    MaterialBindlessIndex = Device->RegisterBindlessStorageBuffer(MaterialBuffer);
    return true;
}

bool GpuAssetCache::ImplState::CreateDefaultTextures() {
    auto Make1x1Texture =
        [&](std::array<u8, 4> Rgba, rhi::Format PixelFormat, const char* Name, u32& OutBindless) -> rhi::TextureHandle {
        const rhi::TextureHandle Texture = Device->CreateTexture(
            rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = PixelFormat,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = Name,
            }
        );
        if (!Texture.IsValid() ||
            !Device->UploadTextureData(Texture, Rgba.data(), Rgba.size(), rhi::ResourceState::ShaderRead)) {
            return {};
        }
        OutBindless = Device->RegisterBindlessTexture(Texture, MaterialSampler);
        return Texture;
    };

    DefaultWhiteTexture =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Srgb, "DefaultWhiteTexture", DefaultWhiteBindless);
    DefaultBlackTexture =
        Make1x1Texture({0, 0, 0, 255}, rhi::Format::RGBA8Srgb, "DefaultBlackTexture", DefaultBlackBindless);
    DefaultFlatNormalTexture = Make1x1Texture(
        {128, 128, 255, 255},
        rhi::Format::RGBA8Unorm,
        "DefaultFlatNormalTexture",
        DefaultFlatNormalBindless
    );
    DefaultOrmTexture =
        Make1x1Texture({255, 255, 255, 255}, rhi::Format::RGBA8Unorm, "DefaultOrmTexture", DefaultOrmBindless);

    const std::vector<std::vector<u8>> CheckerMips = BuildCheckerMipChain();
    CheckerTexture = Device->CreateTexture(
        rhi::TextureDescription{
            .Width = CheckerTextureDimension,
            .Height = CheckerTextureDimension,
            .MipLevels = static_cast<u32>(CheckerMips.size()),
            .PixelFormat = rhi::Format::RGBA8Srgb,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "PbrCheckerTexture",
        }
    );
    std::vector<rhi::TextureUploadSlice> CheckerSlices;
    CheckerSlices.reserve(CheckerMips.size());
    for (usize Mip = 0; Mip < CheckerMips.size(); ++Mip) {
        CheckerSlices.push_back(
            rhi::TextureUploadSlice{
                .MipLevel = static_cast<u32>(Mip),
                .Pixels = CheckerMips[Mip].data(),
                .SizeBytes = CheckerMips[Mip].size(),
            }
        );
    }
    if (!CheckerTexture.IsValid() ||
        !Device->UploadTextureSubresources(CheckerTexture, CheckerSlices, rhi::ResourceState::ShaderRead)) {
        return false;
    }
    CheckerBindless = Device->RegisterBindlessTexture(CheckerTexture, MaterialSampler);
    return true;
}

void GpuAssetCache::ImplState::ResetBuiltinMaterials() {
    MaterialCpuTable.clear();
    MaterialCustomShaderPaths.clear();
    FreeMaterialSlots.clear();
    GpuMaterialData SolidMaterial{};
    SolidMaterial.PbrFactors = core::Vec4{0.05f, 0.55f, 1.0f, 0.5f};
    SolidMaterial.AlbedoBindlessIndex = DefaultWhiteBindless;
    SolidMaterial.NormalBindlessIndex = DefaultFlatNormalBindless;
    SolidMaterial.OrmBindlessIndex = DefaultOrmBindless;
    SolidMaterial.EmissiveBindlessIndex = DefaultBlackBindless;
    SolidMaterial.CustomBindlessIndex = DefaultWhiteBindless;
    DefaultSolidMaterialIndex = 0;
    MaterialCpuTable.push_back(SolidMaterial);
    MaterialCustomShaderPaths.emplace_back();

    GpuMaterialData CheckerMaterial = SolidMaterial;
    CheckerMaterial.AlbedoBindlessIndex = CheckerBindless;
    DefaultCheckerMaterialIndex = 1;
    MaterialCpuTable.push_back(CheckerMaterial);
    MaterialCustomShaderPaths.emplace_back();

    GpuMaterialData GridMaterial = CheckerMaterial;
    GridMaterial.MaterialFlags = interop::MaterialFlagWorldGrid;
    DefaultGridMaterialIndex = 2;
    MaterialCpuTable.push_back(GridMaterial);
    MaterialCustomShaderPaths.emplace_back();
    MaterialsDirty = true;
}

bool GpuAssetCache::ImplState::UploadProceduralGeometry() {
    const ProceduralGeometryAtlas Atlas = BuildProceduralGeometryAtlas();
    std::vector<asset::PbrStaticVertex> ProceduralVertices(Atlas.Vertices.size());
    for (usize Index = 0; Index < Atlas.Vertices.size(); ++Index) {
        const StaticMeshVertex& Source = Atlas.Vertices[Index];
        const core::Vec3 Normal =
            glm::length(Source.Normal) > 1e-5f ? glm::normalize(Source.Normal) : core::Vec3{0.0f, 1.0f, 0.0f};
        const core::Vec3 Axis =
            (std::abs(Normal.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        const core::Vec3 Tangent = glm::normalize(glm::cross(Axis, Normal));
        ProceduralVertices[Index].Position = {Source.Position.x, Source.Position.y, Source.Position.z};
        ProceduralVertices[Index].Normal = {Normal.x, Normal.y, Normal.z};
        ProceduralVertices[Index].Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f};
        ProceduralVertices[Index].Uv0 = {Source.Uv.x, Source.Uv.y};
    }

    u32 ProceduralVertexOffset = 0;
    u32 ProceduralIndexOffset = 0;
    (void)VertexArena.Allocate(static_cast<u32>(ProceduralVertices.size()), ProceduralVertexOffset);
    (void)IndexArena.Allocate(static_cast<u32>(Atlas.Indices.size()), ProceduralIndexOffset);

    if (!Device->UploadBufferData(
            VertexBuffer,
            ProceduralVertices.data(),
            ProceduralVertices.size() * sizeof(asset::PbrStaticVertex),
            static_cast<usize>(ProceduralVertexOffset) * sizeof(asset::PbrStaticVertex)
        ) ||
        !Device->UploadBufferData(
            IndexBuffer,
            Atlas.Indices.data(),
            Atlas.Indices.size() * sizeof(u32),
            static_cast<usize>(ProceduralIndexOffset) * sizeof(u32)
        )) {
        return false;
    }

    constexpr std::array<f32, RenderMeshKindCount> ProceduralRadii = {0.9f, 0.6f, 0.75f, 1.05f, 0.75f, 0.75f, 0.9f};
    for (usize KindIndex = 0; KindIndex < RenderMeshKindCount; ++KindIndex) {
        const MeshSlice& Slice = Atlas.Slices[KindIndex];
        GpuSubmeshDrawSlice ProceduralSlice{
            .FirstIndex = ProceduralIndexOffset + Slice.FirstIndex,
            .IndexCount = Slice.IndexCount,
            .BaseVertex = static_cast<i32>(ProceduralVertexOffset) + Slice.VertexOffset,
            .ExtraVertexBase = 0,
            .MaterialIndex = DefaultCheckerMaterialIndex,
            .VertexFlags = 0,
            .LodCount = 1,
            .LocalSphereCenter = core::Vec3{0.0f, 0.0f, 0.0f},
            .LocalSphereRadius = ProceduralRadii[KindIndex],
        };
        ProceduralSlice.Lods[0] = GpuLodDrawRange{
            .FirstIndex = ProceduralSlice.FirstIndex,
            .IndexCount = ProceduralSlice.IndexCount,
            .ScreenError = 0.0f,
        };
        ProceduralSlices[KindIndex] = ProceduralSlice;
    }
    return true;
}

bool GpuAssetCache::Initialize(
    rhi::Device& InDevice,
    rhi::SamplerHandle MaterialSampler,
    usize MaxUploadBytesPerFrame
) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Device = &InDevice;
    Impl->MaterialSampler = MaterialSampler;
    Impl->MaxUploadBytesPerFrame = std::max<usize>(65536u, MaxUploadBytesPerFrame);
    Impl->FrameUploadedBytes = 0;
    Impl->LastFrameUploadedBytes = 0;
    Impl->TotalUploadedBytes = 0;

    Impl->VertexArena.Reset(ImplState::InitialMaxVertices);
    Impl->ExtraArena.Reset(ImplState::InitialMaxExtraVertices);
    Impl->SkinArena.Reset(ImplState::InitialMaxSkinVertices);
    Impl->MorphArena.Reset(ImplState::InitialMaxMorphDeltas);
    Impl->IndexArena.Reset(ImplState::InitialMaxIndices);

    if (!Impl->CreateArenaBuffers() || !Impl->CreateDefaultTextures()) {
        Shutdown();
        return false;
    }

    Impl->ResetBuiltinMaterials();

    if (!Impl->UploadProceduralGeometry()) {
        Shutdown();
        return false;
    }

    Impl->Initialized = true;
    SyncMaterialBuffer();
    return true;
}

void GpuAssetCache::SetMaterialSampler(rhi::SamplerHandle MaterialSampler) {
    if (Impl->MaterialSampler == MaterialSampler) {
        return;
    }
    Impl->MaterialSampler = MaterialSampler;
    // The texture descriptors below are rewritten in place, and frames in flight still read them.
    Impl->Device->WaitIdle();
    for (const auto& [Key, Entry] : Impl->TexturesByPath) {
        if (Entry.Uploaded && !Entry.IsCubemap) {
            Impl->Device->UpdateBindlessTexture(Entry.BindlessIndex, Entry.GpuTexture, MaterialSampler);
        }
    }
    Impl->Device->UpdateBindlessTexture(Impl->CheckerBindless, Impl->CheckerTexture, MaterialSampler);
}

void GpuAssetCache::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    rhi::Device& Device = *Impl->Device;
    for (auto& [Key, Entry] : Impl->TexturesByPath) {
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            if (Entry.IsCubemap) {
                Device.UnregisterBindlessCubemap(Entry.BindlessIndex);
            } else {
                Device.UnregisterBindlessTexture(Entry.BindlessIndex);
            }
        }
        if (Entry.GpuTexture.IsValid()) {
            Device.DestroyTexture(Entry.GpuTexture);
        }
    }
    Impl->TexturesByPath.clear();
    Impl->MaterialsByPath.clear();
    Impl->FreeMaterialSlots.clear();
    Impl->MeshesByPath.clear();
    Impl->PendingArenaFrees.clear();

    auto CleanupDefaultTexture = [&](rhi::TextureHandle& Texture, u32& Bindless) {
        if (Bindless != rhi::Device::InvalidBindlessIndex) {
            Device.UnregisterBindlessTexture(Bindless);
            Bindless = rhi::Device::InvalidBindlessIndex;
        }
        if (Texture.IsValid()) {
            Device.DestroyTexture(Texture);
            Texture = {};
        }
    };

    CleanupDefaultTexture(Impl->DefaultWhiteTexture, Impl->DefaultWhiteBindless);
    CleanupDefaultTexture(Impl->DefaultBlackTexture, Impl->DefaultBlackBindless);
    CleanupDefaultTexture(Impl->DefaultFlatNormalTexture, Impl->DefaultFlatNormalBindless);
    CleanupDefaultTexture(Impl->DefaultOrmTexture, Impl->DefaultOrmBindless);
    CleanupDefaultTexture(Impl->CheckerTexture, Impl->CheckerBindless);

    for (u32* Slot : {&Impl->VertexBindlessIndex, &Impl->IndexBindlessIndex}) {
        if (*Slot != rhi::Device::InvalidBindlessIndex) {
            Device.UnregisterBindlessStorageBuffer(*Slot);
            *Slot = rhi::Device::InvalidBindlessIndex;
        }
    }
    if (Impl->ExtraVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->ExtraVertexBindlessIndex);
        Impl->ExtraVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->SkinVertexBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->SkinVertexBindlessIndex);
        Impl->SkinVertexBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MorphDeltaBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->MorphDeltaBindlessIndex);
        Impl->MorphDeltaBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Impl->MaterialBindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessStorageBuffer(Impl->MaterialBindlessIndex);
        Impl->MaterialBindlessIndex = rhi::Device::InvalidBindlessIndex;
    }

    Device.DestroyBuffer(Impl->VertexBuffer);
    Device.DestroyBuffer(Impl->ExtraVertexBuffer);
    Device.DestroyBuffer(Impl->SkinVertexBuffer);
    Device.DestroyBuffer(Impl->MorphDeltaBuffer);
    Device.DestroyBuffer(Impl->IndexBuffer);
    Device.DestroyBuffer(Impl->MaterialBuffer);
    Impl->VertexBuffer = {};
    Impl->ExtraVertexBuffer = {};
    Impl->SkinVertexBuffer = {};
    Impl->MorphDeltaBuffer = {};
    Impl->IndexBuffer = {};
    Impl->MaterialBuffer = {};

    Impl->Device = nullptr;
    Impl->Initialized = false;
}

bool GpuAssetCache::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void GpuAssetCache::BeginFrameUploads() {
    if (Impl) {
        Impl->LastFrameUploadedBytes = Impl->FrameUploadedBytes;
        Impl->FrameUploadedBytes = 0;
        Impl->DrainCompletedArenaFrees();
    }
}

GpuSubmeshDrawSlice GpuAssetCache::GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept {
    const auto Index = static_cast<usize>(Kind);
    GpuSubmeshDrawSlice Slice = Impl->ProceduralSlices[Index < RenderMeshKindCount ? Index : 0u];
    Slice.MaterialIndex = UseCheckerboard ? Impl->DefaultCheckerMaterialIndex : Impl->DefaultSolidMaterialIndex;
    return Slice;
}

u32 GpuAssetCache::EvictUnreferenced(const asset::AssetManager& Assets) {
    if (!IsInitialized()) {
        return 0;
    }
    return Impl->RetireWhere(
        [&](const CachedGpuMesh& Mesh) {
            return Assets.GetMeshState(Mesh.CpuLease.Get()) == asset::AssetLoadState::Unloaded;
        },
        [&](const CachedGpuMaterial& Material) {
            return Assets.GetMaterialState(Material.CpuLease.Get()) == asset::AssetLoadState::Unloaded;
        },
        [&](const CachedGpuTexture& Texture) {
            return Assets.GetTextureState(Texture.CpuLease.Get()) == asset::AssetLoadState::Unloaded;
        }
    );
}

void GpuAssetCache::MarkAllUnused() {
    if (IsInitialized()) {
        ++Impl->UseMark;
    }
}

u32 GpuAssetCache::ReleaseUnused(std::span<const std::string> ReferencedPaths) {
    if (!IsInitialized()) {
        return 0;
    }
    const u64 Mark = Impl->UseMark;
    const auto IsReferenced = [&](std::string_view Key) {
        return std::ranges::any_of(ReferencedPaths, [Key](std::string_view Path) {
            return Key.starts_with(Path) && (Key.size() == Path.size() || Key[Path.size()] == '/');
        });
    };
    const auto KeepMaterial = [&](const std::string& Path) {
        if (const auto Found = Impl->MaterialsByPath.find(Path); Found != Impl->MaterialsByPath.end()) {
            Found->second.LastUseMark = Mark;
        }
    };
    const auto KeepTexture = [&](const std::string& Path) {
        if (const auto Found = Impl->TexturesByPath.find(Path); Found != Impl->TexturesByPath.end()) {
            Found->second.LastUseMark = Mark;
        }
    };
    for (auto& [Key, Mesh] : Impl->MeshesByPath) {
        if (Mesh.LastUseMark == Mark || IsReferenced(Key)) {
            Mesh.LastUseMark = Mark;
            std::ranges::for_each(Mesh.MaterialSlotPaths, KeepMaterial);
        }
    }
    for (auto& [Key, Material] : Impl->MaterialsByPath) {
        if (Material.LastUseMark == Mark || IsReferenced(Key)) {
            Material.LastUseMark = Mark;
            for (const std::string* Path :
                 {&Material.AlbedoPath,
                  &Material.NormalPath,
                  &Material.OrmPath,
                  &Material.EmissivePath,
                  &Material.CustomPath,
                  &Material.RampPath,
                  &Material.FaceSdfPath,
                  &Material.MatCapPath,
                  &Material.DetailNormalPath,
                  &Material.ToonControlPath}) {
                KeepTexture(*Path);
            }
        }
    }
    for (auto& [Key, Texture] : Impl->TexturesByPath) {
        if (IsReferenced(Key)) {
            Texture.LastUseMark = Mark;
        }
    }
    return Impl->RetireWhere(
        [Mark](const CachedGpuMesh& Mesh) {
            return Mesh.LastUseMark != Mark;
        },
        [Mark](const CachedGpuMaterial& Material) {
            return Material.LastUseMark != Mark;
        },
        [Mark](const CachedGpuTexture& Texture) {
            return Texture.LastUseMark != Mark;
        }
    );
}

rhi::BufferHandle GpuAssetCache::GetVertexBuffer() const noexcept {
    return Impl ? Impl->VertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetIndexBuffer() const noexcept {
    return Impl ? Impl->IndexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetExtraVertexBuffer() const noexcept {
    return Impl ? Impl->ExtraVertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetSkinVertexBuffer() const noexcept {
    return Impl ? Impl->SkinVertexBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetMorphDeltaBuffer() const noexcept {
    return Impl ? Impl->MorphDeltaBuffer : rhi::BufferHandle{};
}

rhi::BufferHandle GpuAssetCache::GetMaterialBuffer() const noexcept {
    return Impl ? Impl->MaterialBuffer : rhi::BufferHandle{};
}

u32 GpuAssetCache::GetVertexBindlessIndex() const noexcept {
    return Impl ? Impl->VertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetIndexBindlessIndex() const noexcept {
    return Impl ? Impl->IndexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetVertexCapacity() const noexcept {
    return Impl ? Impl->VertexArena.GetCapacity() : 0u;
}

u64 GpuAssetCache::GetGeometryRevision() const noexcept {
    return Impl ? Impl->GeometryRevision : 0u;
}

u32 GpuAssetCache::GetExtraVertexBindlessIndex() const noexcept {
    return Impl ? Impl->ExtraVertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetSkinVertexBindlessIndex() const noexcept {
    return Impl ? Impl->SkinVertexBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetMorphDeltaBindlessIndex() const noexcept {
    return Impl ? Impl->MorphDeltaBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetMaterialBindlessIndex() const noexcept {
    return Impl ? Impl->MaterialBindlessIndex : rhi::Device::InvalidBindlessIndex;
}

u32 GpuAssetCache::GetDefaultWhiteBindlessIndex() const noexcept {
    return Impl ? Impl->DefaultWhiteBindless : rhi::Device::InvalidBindlessIndex;
}

std::string_view GpuAssetCache::GetMaterialCustomShaderPath(u32 MaterialIndex) const noexcept {
    if (Impl && MaterialIndex < Impl->MaterialCustomShaderPaths.size()) {
        return Impl->MaterialCustomShaderPaths[MaterialIndex];
    }
    return {};
}

usize GpuAssetCache::GetLastFrameUploadedBytes() const noexcept {
    return Impl ? Impl->LastFrameUploadedBytes : 0u;
}

core::Json GpuAssetCache::Inspect() const {
    if (!Impl) {
        return core::Json{{"subsystem", "plana::render::GpuAssetCache"}, {"initialized", false}};
    }
    return core::Json{
        {"subsystem", "plana::render::GpuAssetCache"},
        {"initialized", Impl->Initialized},
        {"cached_meshes", Impl->MeshesByPath.size()},
        {"cached_textures", Impl->TexturesByPath.size()},
        {"cached_materials", Impl->MaterialCpuTable.size()},
        {"vertex_arena_used", Impl->VertexArena.GetHighWaterMark()},
        {"vertex_arena_capacity", Impl->VertexArena.GetCapacity()},
        {"index_arena_used", Impl->IndexArena.GetHighWaterMark()},
        {"index_arena_capacity", Impl->IndexArena.GetCapacity()},
        {"extra_arena_used", Impl->ExtraArena.GetHighWaterMark()},
        {"extra_arena_capacity", Impl->ExtraArena.GetCapacity()},
        {"skin_arena_used", Impl->SkinArena.GetHighWaterMark()},
        {"skin_arena_capacity", Impl->SkinArena.GetCapacity()},
        {"morph_arena_used", Impl->MorphArena.GetHighWaterMark()},
        {"morph_arena_capacity", Impl->MorphArena.GetCapacity()},
        {"last_frame_uploaded_bytes", Impl->LastFrameUploadedBytes},
        {"total_uploaded_bytes", Impl->TotalUploadedBytes},
    };
}

}  // namespace plana::render
