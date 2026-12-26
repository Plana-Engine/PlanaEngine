#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <string_view>

#include "GpuAssetCacheState.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Profiler.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"

namespace plana::render {

core::Vec4 ComputeDielectricSpecular(const asset::MaterialBinaryDescription& Description) noexcept {
    f32 F0FromIor = 1.0f;
    if (Description.Ior != 0.0f) {
        const f32 Ior = std::max(Description.Ior, 1.0f);
        const f32 Ratio = (Ior - 1.0f) / (Ior + 1.0f);
        F0FromIor = Ratio * Ratio;
    }
    const f32 SpecularFactor = std::clamp(Description.SpecularFactor, 0.0f, 1.0f);
    const auto Channel = [&](f32 Color) {
        return std::min(F0FromIor * std::max(Color, 0.0f), 1.0f) * SpecularFactor;
    };
    return core::Vec4{
        Channel(Description.SpecularColorFactor[0]),
        Channel(Description.SpecularColorFactor[1]),
        Channel(Description.SpecularColorFactor[2]),
        SpecularFactor,
    };
}

GpuMaterialData GpuAssetCache::ImplState::MakeGpuMaterial(
    asset::AssetManager& Assets,
    const asset::MaterialAssetData& CpuMaterial,
    const asset::MaterialBinaryDescription& Description,
    bool WaitIfLoading
) {
    using enum asset::MaterialTextureSlot;
    const auto Resolve = [&](asset::MaterialTextureSlot Slot, u32 Fallback) {
        return ResolveTextureBindless(Assets, CpuMaterial.TexturePaths[Slot], Fallback, WaitIfLoading);
    };
    const auto ToVec4 = [](const std::array<f32, 4>& Source) {
        return core::Vec4{Source[0], Source[1], Source[2], Source[3]};
    };
    constexpr u32 NoTexture = rhi::Device::InvalidBindlessIndex;
    constexpr f32 MinRoughness = 0.045f;

    GpuMaterialData Gpu{};
    Gpu.AlbedoBindlessIndex = Resolve(Albedo, White.BindlessIndex);
    Gpu.NormalBindlessIndex = Resolve(Normal, FlatNormal.BindlessIndex);
    Gpu.OrmBindlessIndex = Resolve(Orm, NeutralOrm.BindlessIndex);
    // Without a texture the emissive factor stands alone; while a texture loads the material does not glow.
    Gpu.EmissiveBindlessIndex =
        Resolve(Emissive, CpuMaterial.TexturePaths[Emissive].empty() ? White.BindlessIndex : Black.BindlessIndex);
    Gpu.CustomBindlessIndex = Resolve(Custom, White.BindlessIndex);
    Gpu.RampBindlessIndex = Resolve(Ramp, NoTexture);
    Gpu.FaceSdfBindlessIndex = Resolve(FaceSdf, NoTexture);
    Gpu.MatCapBindlessIndex = Resolve(MatCap, NoTexture);
    Gpu.DetailNormalBindlessIndex = Resolve(DetailNormal, NoTexture);
    Gpu.ToonControlBindlessIndex = Resolve(ToonControl, NoTexture);
    Gpu.CustomMaskBindlessIndex = Resolve(CustomMask, NoTexture);

    Gpu.BaseColorFactor = ToVec4(Description.BaseColorFactor);
    Gpu.EmissiveNitsAndNormalScale = core::Vec4{
        Description.EmissiveNits[0],
        Description.EmissiveNits[1],
        Description.EmissiveNits[2],
        Description.NormalScale,
    };
    Gpu.PbrFactors = core::Vec4{
        Description.MetallicFactor,
        std::clamp(Description.RoughnessFactor, MinRoughness, 1.0f),
        Description.OcclusionStrength,
        Description.AlphaCutoff,
    };
    Gpu.DielectricSpecular = ComputeDielectricSpecular(Description);
    Gpu.ClearcoatAndRelief = core::Vec4{
        std::clamp(Description.ClearcoatFactor, 0.0f, 1.0f),
        std::clamp(Description.ClearcoatRoughnessFactor, MinRoughness, 1.0f),
        Description.ReliefDepthM,
        0.0f,
    };
    Gpu.ShadingModel = static_cast<u32>(Description.ShadingModel);
    Gpu.MaterialFlags =
        (Description.AlphaMode == asset::MaterialAlphaMode::Mask ? interop::MaterialFlagAlphaMask : 0u) |
        (Description.DoubleSided != 0 ? interop::MaterialFlagDoubleSided : 0u) |
        (Description.AlphaMode == asset::MaterialAlphaMode::Blend ? interop::MaterialFlagAlphaBlend : 0u);
    Gpu.PartRole = static_cast<u32>(Description.PartRole);
    Gpu.CustomParams = ToVec4(Description.CustomParams);
    Gpu.ShadingShift = Description.ShadingShift;
    Gpu.ToonParams = ToVec4(Description.ToonParams);
    Gpu.ToonFlags = Description.ToonFlags;
    Gpu.ShadeColorFactor = ToVec4(Description.ShadeColorFactor);
    Gpu.OutlineColor = ToVec4(Description.OutlineColor);
    Gpu.DetailUvScale = Description.DetailUvScale;
    Gpu.DetailNormalScale = Description.DetailNormalScale;
    Gpu.WindBend = Description.WindBend;
    Gpu.WindFlutterM = Description.WindFlutterM;
    Gpu.Translucency = std::clamp(Description.Translucency, 0.0f, 1.0f);
    for (usize Layer = 0; Layer < asset::MaxMaterialLayers; ++Layer) {
        if (const std::string& Path = CpuMaterial.LayerMaterialPaths.at(Layer); !Path.empty()) {
            Gpu.LayerMaterials.at(Layer) = ResolveMaterialIndex(Assets, Path, WaitIfLoading);
        }
    }
    return Gpu;
}

void GpuAssetCache::ImplState::RetireMaterial(const CachedGpuMaterial& Material) {
    MaterialTable[Material.TableIndex] = MaterialTable[SolidMaterialIndex];
    MaterialCustomShaderPaths[Material.TableIndex].clear();
    FreeMaterialIndices.push_back(Material.TableIndex);
    MaterialsDirty = true;
}

CachedGpuMaterial* GpuAssetCache::ImplState::FindOrAddMaterial(std::string_view MaterialPath) {
    if (const auto Found = MaterialsByPath.find(MaterialPath); Found != MaterialsByPath.end()) {
        return &Found->second;
    }

    CachedGpuMaterial Added{};
    if (!FreeMaterialIndices.empty()) {
        Added.TableIndex = FreeMaterialIndices.back();
        FreeMaterialIndices.pop_back();
    } else if (MaterialTable.size() < MaxMaterials) {
        Added.TableIndex = static_cast<u32>(MaterialTable.size());
        MaterialTable.emplace_back();
        MaterialCustomShaderPaths.emplace_back();
    } else {
        return nullptr;
    }
    // Looks like plain white until the asset is loaded.
    GpuMaterialData& Placeholder = MaterialTable[Added.TableIndex];
    Placeholder = GpuMaterialData{};
    Placeholder.AlbedoBindlessIndex = White.BindlessIndex;
    Placeholder.NormalBindlessIndex = FlatNormal.BindlessIndex;
    Placeholder.OrmBindlessIndex = NeutralOrm.BindlessIndex;
    Placeholder.EmissiveBindlessIndex = Black.BindlessIndex;
    Placeholder.CustomBindlessIndex = White.BindlessIndex;
    MaterialsDirty = true;
    return &MaterialsByPath.emplace(MaterialPath, std::move(Added)).first->second;
}

u32 GpuAssetCache::ImplState::ResolveMaterialIndex(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    bool WaitIfLoading
) {
    if (MaterialPath.empty()) {
        return SolidMaterialIndex;
    }
    if (MaterialPath == asset::BuiltinCheckerMaterialPath) {
        return CheckerMaterialIndex;
    }
    if (MaterialPath == asset::BuiltinGridMaterialPath) {
        return GridMaterialIndex;
    }

    CachedGpuMaterial* Entry = FindOrAddMaterial(MaterialPath);
    if (Entry == nullptr) {
        return SolidMaterialIndex;
    }
    Entry->LastUseMark = UseMark;
    EnsureLoading(Assets, Entry->CpuLease, WaitIfLoading, [&] {
        return WaitIfLoading ? Assets.LoadMaterialSync(MaterialPath) : Assets.LoadMaterialAsync(MaterialPath);
    });
    const asset::MaterialAssetPtr CpuMaterial = Assets.GetMaterial(Entry->CpuLease.Get());
    if (!CpuMaterial) {
        return Entry->TableIndex;
    }
    Entry->Source = CpuMaterial;
    MaterialCustomShaderPaths[Entry->TableIndex] = CpuMaterial->CustomShaderPath;

    const asset::MaterialBinaryDescription* Description = &CpuMaterial->Description;
    if (MaterialOverrides) {
        if (const auto Found = MaterialOverrides->find(MaterialPath); Found != MaterialOverrides->end()) {
            Description = &Found->second;
        }
    }
    const GpuMaterialData Updated = MakeGpuMaterial(Assets, *CpuMaterial, *Description, WaitIfLoading);
    GpuMaterialData& Stored = MaterialTable[Entry->TableIndex];
    if (!std::ranges::equal(std::as_bytes(std::span(&Stored, 1)), std::as_bytes(std::span(&Updated, 1)))) {
        Stored = Updated;
        MaterialsDirty = true;
    }
    return Entry->TableIndex;
}

u32 GpuAssetCache::ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading) {
    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveMaterial");
    return IsInitialized() ? Impl->ResolveMaterialIndex(Assets, MaterialPath, WaitIfLoading) : 0u;
}

const GpuMaterialData* GpuAssetCache::FindMaterialData(u32 MaterialIndex) const noexcept {
    return MaterialIndex < Impl->MaterialTable.size() ? &Impl->MaterialTable[MaterialIndex] : nullptr;
}

bool GpuAssetCache::HasMaterialFlag(u32 MaterialIndex, u32 Flag) const noexcept {
    const GpuMaterialData* Material = FindMaterialData(MaterialIndex);
    return Material != nullptr && (Material->MaterialFlags & Flag) != 0u;
}

bool GpuAssetCache::IsMaterialDoubleSided(u32 MaterialIndex) const noexcept {
    return HasMaterialFlag(MaterialIndex, interop::MaterialFlagDoubleSided);
}

bool GpuAssetCache::IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept {
    return HasMaterialFlag(MaterialIndex, interop::MaterialFlagAlphaBlend);
}

bool GpuAssetCache::IsMaterialAlphaMask(u32 MaterialIndex) const noexcept {
    return HasMaterialFlag(MaterialIndex, interop::MaterialFlagAlphaMask);
}

void GpuAssetCache::SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept {
    Impl->MaterialOverrides = std::move(Overrides);
}

void GpuAssetCache::SyncMaterialBuffer() {
    if (!IsInitialized() || !Impl->MaterialsDirty) {
        return;
    }
    PLANA_PROFILE_SCOPE("GpuAssetCache::SyncMaterialBuffer");
    ++Impl->ContentRevision;
    Impl->MaterialsDirty = !Impl->MaterialBuffer.Upload(
        *Impl->Device,
        Impl->MaterialTable.data(),
        Impl->MaterialTable.size() * sizeof(GpuMaterialData)
    );
}

}  // namespace plana::render
