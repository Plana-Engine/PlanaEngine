#include "plana/render/GpuAssetCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

#include "GpuAssetCacheState.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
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

GpuAssetCache::GpuAssetCache()
    : Impl(std::make_unique<ImplState>()) {}

GpuAssetCache::~GpuAssetCache() {
    Shutdown();
}

bool GpuAssetCache::ImplState::CreateMaterialBuffer() {
    MaterialBuffer = Device->CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = static_cast<u64>(MaxMaterials) * sizeof(GpuMaterialData),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "GlobalPbrMaterialTable",
        }
    );
    MaterialBindlessIndex = Device->RegisterBindlessStorageBuffer(MaterialBuffer);
    return MaterialBindlessIndex != rhi::Device::InvalidBindlessIndex;
}

core::Result<void> GpuAssetCache::ImplState::CreateBuiltinTextures() {
    struct SinglePixelTexture {
        SampledTexture& Target;
        const char* Name;
        std::array<u8, 4> Rgba;
        rhi::Format PixelFormat;
    };
    const std::array<SinglePixelTexture, 4> SinglePixelTextures = {{
        {White, "DefaultWhiteTexture", {255, 255, 255, 255}, rhi::Format::RGBA8Srgb},
        {Black, "DefaultBlackTexture", {0, 0, 0, 255}, rhi::Format::RGBA8Srgb},
        {FlatNormal, "DefaultFlatNormalTexture", {128, 128, 255, 255}, rhi::Format::RGBA8Unorm},
        {NeutralOrm, "DefaultOrmTexture", {255, 255, 255, 255}, rhi::Format::RGBA8Unorm},
    }};
    for (const SinglePixelTexture& Each : SinglePixelTextures) {
        const rhi::TextureUploadSlice Pixel{.Pixels = Each.Rgba.data(), .SizeBytes = Each.Rgba.size()};
        const core::Result<SampledTexture> Created = CreateSampledTexture(
            rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = Each.PixelFormat,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = Each.Name,
            },
            {&Pixel, 1}
        );
        if (!Created) {
            return core::Fail(Created.error().WithContext(Each.Name));
        }
        Each.Target = *Created;
    }

    const std::vector<std::vector<u8>> CheckerMips = BuildCheckerMipChain();
    std::vector<rhi::TextureUploadSlice> CheckerSlices;
    for (usize Mip = 0; Mip < CheckerMips.size(); ++Mip) {
        CheckerSlices.push_back(
            rhi::TextureUploadSlice{
                .MipLevel = static_cast<u32>(Mip),
                .Pixels = CheckerMips[Mip].data(),
                .SizeBytes = CheckerMips[Mip].size(),
            }
        );
    }
    const core::Result<SampledTexture> Created = CreateSampledTexture(
        rhi::TextureDescription{
            .Width = CheckerTextureDimension,
            .Height = CheckerTextureDimension,
            .MipLevels = static_cast<u32>(CheckerMips.size()),
            .PixelFormat = rhi::Format::RGBA8Srgb,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "PbrCheckerTexture",
        },
        CheckerSlices
    );
    if (!Created) {
        return core::Fail(Created.error().WithContext("PbrCheckerTexture"));
    }
    Checker = *Created;
    return {};
}

void GpuAssetCache::ImplState::AddBuiltinMaterials() {
    GpuMaterialData Solid{};
    Solid.PbrFactors = core::Vec4{0.05f, 0.55f, 1.0f, 0.5f};
    Solid.AlbedoBindlessIndex = White.BindlessIndex;
    Solid.NormalBindlessIndex = FlatNormal.BindlessIndex;
    Solid.OrmBindlessIndex = NeutralOrm.BindlessIndex;
    Solid.EmissiveBindlessIndex = Black.BindlessIndex;
    Solid.CustomBindlessIndex = White.BindlessIndex;

    MaterialTable.assign(BuiltinMaterialCount, Solid);
    MaterialTable[CheckerMaterialIndex].AlbedoBindlessIndex = Checker.BindlessIndex;
    MaterialTable[GridMaterialIndex].AlbedoBindlessIndex = Checker.BindlessIndex;
    MaterialTable[GridMaterialIndex].MaterialFlags = interop::MaterialFlagWorldGrid;
    MaterialCustomShaderPaths.assign(BuiltinMaterialCount, {});
}

bool GpuAssetCache::ImplState::UploadProceduralGeometry() {
    const ProceduralGeometryAtlas Atlas = BuildProceduralGeometryAtlas();
    std::vector<asset::PbrStaticVertex> ProceduralVertices(Atlas.Vertices.size());
    for (usize Index = 0; Index < Atlas.Vertices.size(); ++Index) {
        const StaticMeshVertex& Source = Atlas.Vertices[Index];
        const core::Vec3 Normal = glm::length(Source.Normal) > 1e-5f ? glm::normalize(Source.Normal) : core::Axis::Up;
        const core::Vec3 Axis = (std::abs(Normal.y) < 0.99f) ? core::Axis::Up : core::Axis::Right;
        const core::Vec3 Tangent = glm::normalize(glm::cross(Axis, Normal));
        ProceduralVertices[Index].Position = {Source.Position.x, Source.Position.y, Source.Position.z};
        ProceduralVertices[Index].Normal = {Normal.x, Normal.y, Normal.z};
        ProceduralVertices[Index].Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f};
        ProceduralVertices[Index].Uv0 = {Source.Uv.x, Source.Uv.y};
    }

    ArenaRange VertexRange;
    ArenaRange IndexRange;
    if (!VertexArena.Upload(*Device, std::as_bytes(std::span(ProceduralVertices)), VertexRange) ||
        !IndexArena.Upload(*Device, std::as_bytes(std::span(Atlas.Indices)), IndexRange)) {
        return false;
    }

    constexpr std::array<f32, RenderMeshKindCount> ProceduralRadii = {0.9f, 0.6f, 0.75f, 1.05f, 0.75f, 0.75f, 0.9f};
    for (usize KindIndex = 0; KindIndex < RenderMeshKindCount; ++KindIndex) {
        const MeshSlice& Slice = Atlas.Slices[KindIndex];
        GpuSubmeshDrawSlice ProceduralSlice{
            .FirstIndex = IndexRange.Offset + Slice.FirstIndex,
            .IndexCount = Slice.IndexCount,
            .BaseVertex = static_cast<i32>(VertexRange.Offset) + Slice.VertexOffset,
            .ExtraVertexBase = 0,
            .MaterialIndex = CheckerMaterialIndex,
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

    const bool BuffersCreated = Impl->VertexArena.Create(InDevice) && Impl->IndexArena.Create(InDevice) &&
        Impl->ExtraVertexArena.Create(InDevice) && Impl->SkinVertexArena.Create(InDevice) &&
        Impl->MorphDeltaArena.Create(InDevice) && Impl->CreateMaterialBuffer();
    if (!BuffersCreated || !Impl->UploadProceduralGeometry()) {
        PLANA_LOG_ERROR("The GPU asset cache could not create its buffers");
        Shutdown();
        return false;
    }
    if (const core::Result<void> Created = Impl->CreateBuiltinTextures(); !Created) {
        PLANA_LOG_ERROR("The GPU asset cache could not create its textures: {}", Created.error().Message);
        Shutdown();
        return false;
    }
    Impl->AddBuiltinMaterials();
    Impl->Initialized = true;
    SyncMaterialBuffer();
    return true;
}

void GpuAssetCache::SetMaterialSampler(rhi::SamplerHandle MaterialSampler) {
    if (Impl->MaterialSampler == MaterialSampler) {
        return;
    }
    Impl->MaterialSampler = MaterialSampler;
    Impl->Device->WaitIdle();
    for (const auto& [Path, Entry] : Impl->TexturesByPath) {
        if (!Entry.Gpu.IsCubemap) {
            Impl->Device->UpdateBindlessTexture(Entry.Gpu.BindlessIndex, Entry.Gpu.Texture, MaterialSampler);
        }
    }
    Impl->Device->UpdateBindlessTexture(Impl->Checker.BindlessIndex, Impl->Checker.Texture, MaterialSampler);
}

void GpuAssetCache::Shutdown() {
    if (Impl->Device == nullptr) {
        return;
    }
    rhi::Device& Device = *Impl->Device;
    for (const auto& [Path, Entry] : Impl->TexturesByPath) {
        Impl->DestroySampledTexture(Entry.Gpu);
    }
    for (const SampledTexture* Builtin :
         {&Impl->White, &Impl->Black, &Impl->FlatNormal, &Impl->NeutralOrm, &Impl->Checker}) {
        Impl->DestroySampledTexture(*Builtin);
    }
    for (GpuArena* Arena :
         {&Impl->VertexArena,
          &Impl->IndexArena,
          &Impl->ExtraVertexArena,
          &Impl->SkinVertexArena,
          &Impl->MorphDeltaArena}) {
        Arena->Destroy(Device);
    }
    Device.UnregisterBindlessStorageBuffer(Impl->MaterialBindlessIndex);
    Device.DestroyBuffer(Impl->MaterialBuffer);
    Impl = std::make_unique<ImplState>();
}

bool GpuAssetCache::IsInitialized() const noexcept {
    return Impl->Initialized;
}

void GpuAssetCache::BeginFrameUploads() {
    Impl->LastFrameUploadedBytes = Impl->FrameUploadedBytes;
    Impl->FrameUploadedBytes = 0;
    Impl->FreeRetiredArenaRanges();
}

GpuSubmeshDrawSlice GpuAssetCache::GetProceduralSlice(RenderMeshKind Kind, bool UseCheckerboard) const noexcept {
    const auto Index = static_cast<usize>(Kind);
    GpuSubmeshDrawSlice Slice = Impl->ProceduralSlices[Index < RenderMeshKindCount ? Index : 0u];
    Slice.MaterialIndex = UseCheckerboard ? Impl->CheckerMaterialIndex : Impl->SolidMaterialIndex;
    return Slice;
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
    // A path also keeps what lies under it.
    const auto IsKept = [&](std::string_view Key, u64 LastUseMark) {
        return LastUseMark == Mark || std::ranges::any_of(ReferencedPaths, [Key](std::string_view Path) {
                   return Key.starts_with(Path) && (Key.size() == Path.size() || Key[Path.size()] == '/');
               });
    };
    const auto Keep = [Mark](auto& Entries, const std::string& Path) {
        if (const auto Found = Entries.find(Path); Found != Entries.end()) {
            Found->second.LastUseMark = Mark;
        }
    };

    // A kept mesh keeps its materials and a kept material its textures, so go in that order.
    u32 Released = 0;
    std::erase_if(Impl->MeshesByPath, [&](const auto& Entry) {
        const CachedGpuMesh& Mesh = Entry.second;
        if (IsKept(Entry.first, Mesh.LastUseMark)) {
            for (const std::string& Path : Mesh.MaterialSlotPaths) {
                Keep(Impl->MaterialsByPath, Path);
            }
            return false;
        }
        Impl->RetireMeshRanges(Mesh);
        ++Released;
        return true;
    });
    std::erase_if(Impl->MaterialsByPath, [&](const auto& Entry) {
        const CachedGpuMaterial& Material = Entry.second;
        if (IsKept(Entry.first, Material.LastUseMark)) {
            if (Material.Source != nullptr) {
                for (const std::string* Path :
                     {&Material.Source->AlbedoTexturePath,
                      &Material.Source->NormalTexturePath,
                      &Material.Source->OrmTexturePath,
                      &Material.Source->EmissiveTexturePath,
                      &Material.Source->CustomTexturePath,
                      &Material.Source->RampTexturePath,
                      &Material.Source->FaceSdfTexturePath,
                      &Material.Source->MatCapTexturePath,
                      &Material.Source->DetailNormalTexturePath,
                      &Material.Source->ToonControlTexturePath}) {
                    Keep(Impl->TexturesByPath, *Path);
                }
            }
            return false;
        }
        Impl->RetireMaterial(Material);
        ++Released;
        return true;
    });
    std::erase_if(Impl->TexturesByPath, [&](const auto& Entry) {
        if (IsKept(Entry.first, Entry.second.LastUseMark)) {
            return false;
        }
        Impl->DestroySampledTexture(Entry.second.Gpu);
        ++Released;
        return true;
    });
    return Released;
}

rhi::BufferHandle GpuAssetCache::GetVertexBuffer() const noexcept {
    return Impl->VertexArena.GetBuffer();
}

rhi::BufferHandle GpuAssetCache::GetIndexBuffer() const noexcept {
    return Impl->IndexArena.GetBuffer();
}

rhi::BufferHandle GpuAssetCache::GetExtraVertexBuffer() const noexcept {
    return Impl->ExtraVertexArena.GetBuffer();
}

rhi::BufferHandle GpuAssetCache::GetMaterialBuffer() const noexcept {
    return Impl->MaterialBuffer;
}

u32 GpuAssetCache::GetVertexBindlessIndex() const noexcept {
    return Impl->VertexArena.GetBindlessIndex();
}

u32 GpuAssetCache::GetIndexBindlessIndex() const noexcept {
    return Impl->IndexArena.GetBindlessIndex();
}

u32 GpuAssetCache::GetVertexCapacity() const noexcept {
    return Impl->VertexArena.GetRanges().GetCapacity();
}

u64 GpuAssetCache::GetGeometryRevision() const noexcept {
    return Impl->GeometryRevision;
}

u32 GpuAssetCache::GetExtraVertexBindlessIndex() const noexcept {
    return Impl->ExtraVertexArena.GetBindlessIndex();
}

u32 GpuAssetCache::GetSkinVertexBindlessIndex() const noexcept {
    return Impl->SkinVertexArena.GetBindlessIndex();
}

u32 GpuAssetCache::GetMorphDeltaBindlessIndex() const noexcept {
    return Impl->MorphDeltaArena.GetBindlessIndex();
}

u32 GpuAssetCache::GetMaterialBindlessIndex() const noexcept {
    return Impl->MaterialBindlessIndex;
}

u32 GpuAssetCache::GetDefaultWhiteBindlessIndex() const noexcept {
    return Impl->White.BindlessIndex;
}

std::string_view GpuAssetCache::GetMaterialCustomShaderPath(u32 MaterialIndex) const noexcept {
    return MaterialIndex < Impl->MaterialCustomShaderPaths.size() ? Impl->MaterialCustomShaderPaths[MaterialIndex]
                                                                  : std::string_view{};
}

usize GpuAssetCache::GetLastFrameUploadedBytes() const noexcept {
    return Impl->LastFrameUploadedBytes;
}

core::Json GpuAssetCache::Inspect() const {
    return core::Json{
        {"subsystem", "plana::render::GpuAssetCache"},
        {"initialized", Impl->Initialized},
        {"cached_meshes", Impl->MeshesByPath.size()},
        {"cached_textures", Impl->TexturesByPath.size()},
        {"cached_materials", Impl->MaterialTable.size()},
        {"vertex_arena_used", Impl->VertexArena.GetRanges().GetUsedEnd()},
        {"vertex_arena_capacity", Impl->VertexArena.GetRanges().GetCapacity()},
        {"index_arena_used", Impl->IndexArena.GetRanges().GetUsedEnd()},
        {"index_arena_capacity", Impl->IndexArena.GetRanges().GetCapacity()},
        {"extra_arena_used", Impl->ExtraVertexArena.GetRanges().GetUsedEnd()},
        {"extra_arena_capacity", Impl->ExtraVertexArena.GetRanges().GetCapacity()},
        {"skin_arena_used", Impl->SkinVertexArena.GetRanges().GetUsedEnd()},
        {"skin_arena_capacity", Impl->SkinVertexArena.GetRanges().GetCapacity()},
        {"morph_arena_used", Impl->MorphDeltaArena.GetRanges().GetUsedEnd()},
        {"morph_arena_capacity", Impl->MorphDeltaArena.GetRanges().GetCapacity()},
        {"last_frame_uploaded_bytes", Impl->LastFrameUploadedBytes},
        {"total_uploaded_bytes", Impl->TotalUploadedBytes},
    };
}

}  // namespace plana::render
