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

void GpuAssetCache::ImplState::RetireMaterialSlot(const CachedGpuMaterial& Material) {
    const u32 SlotIndex = Material.MaterialSlotIndex;
    if (SlotIndex >= BuiltinMaterialCount && SlotIndex < MaterialCpuTable.size()) {
        MaterialCpuTable[SlotIndex] = MaterialCpuTable[0];
        if (SlotIndex < MaterialCustomShaderPaths.size()) {
            MaterialCustomShaderPaths[SlotIndex].clear();
        }
        FreeMaterialSlots.push_back(SlotIndex);
        MaterialsDirty = true;
    }
}

u32 GpuAssetCache::ImplState::ResolveMaterialIndex(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    bool WaitIfLoading
) {
    if (MaterialPath.empty()) {
        return DefaultSolidMaterialIndex;
    }
    if (MaterialPath == asset::BuiltinCheckerMaterialPath) {
        return DefaultCheckerMaterialIndex;
    }
    if (MaterialPath == asset::BuiltinGridMaterialPath) {
        return DefaultGridMaterialIndex;
    }

    const std::string Key(MaterialPath);
    auto It = MaterialsByPath.find(Key);
    if (It == MaterialsByPath.end()) {
        if (FreeMaterialSlots.empty() && MaterialCpuTable.size() >= MaxMaterials) {
            return DefaultSolidMaterialIndex;
        }
        CachedGpuMaterial NewMaterial{};
        NewMaterial.CpuLease = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.LoadMaterialAsync(Key);

        GpuMaterialData Placeholder{};
        Placeholder.AlbedoBindlessIndex = DefaultWhiteBindless;
        Placeholder.NormalBindlessIndex = DefaultFlatNormalBindless;
        Placeholder.OrmBindlessIndex = DefaultOrmBindless;
        Placeholder.EmissiveBindlessIndex = DefaultBlackBindless;
        Placeholder.CustomBindlessIndex = DefaultWhiteBindless;

        if (!FreeMaterialSlots.empty()) {
            NewMaterial.MaterialSlotIndex = FreeMaterialSlots.back();
            FreeMaterialSlots.pop_back();
            MaterialCpuTable[NewMaterial.MaterialSlotIndex] = Placeholder;
            if (NewMaterial.MaterialSlotIndex < MaterialCustomShaderPaths.size()) {
                MaterialCustomShaderPaths[NewMaterial.MaterialSlotIndex].clear();
            }
        } else {
            NewMaterial.MaterialSlotIndex = static_cast<u32>(MaterialCpuTable.size());
            MaterialCpuTable.push_back(Placeholder);
            MaterialCustomShaderPaths.emplace_back();
        }
        MaterialsDirty = true;

        It = MaterialsByPath.emplace(Key, std::move(NewMaterial)).first;
    } else {
        const asset::AssetLoadState State = It->second.CpuLease.IsValid() ? Assets.GetState(It->second.CpuLease.Get())
                                                                          : asset::AssetLoadState::Unloaded;
        if (State == asset::AssetLoadState::Unloaded) {
            It->second.CpuLease = WaitIfLoading ? Assets.LoadMaterialSync(Key) : Assets.LoadMaterialAsync(Key);
        } else if (WaitIfLoading && State == asset::AssetLoadState::Loading) {
            Assets.Wait(It->second.CpuLease.Get());
        }
    }

    CachedGpuMaterial& Entry = It->second;
    Entry.LastUseMark = UseMark;
    const asset::MaterialAssetPtr CpuMaterial = Assets.GetMaterial(Entry.CpuLease.Get());
    if (!CpuMaterial) {
        return Entry.MaterialSlotIndex;
    }

    Entry.AlbedoPath = CpuMaterial->AlbedoTexturePath;
    Entry.NormalPath = CpuMaterial->NormalTexturePath;
    Entry.OrmPath = CpuMaterial->OrmTexturePath;
    Entry.EmissivePath = CpuMaterial->EmissiveTexturePath;
    Entry.CustomPath = CpuMaterial->CustomTexturePath;
    Entry.RampPath = CpuMaterial->RampTexturePath;
    Entry.FaceSdfPath = CpuMaterial->FaceSdfTexturePath;
    Entry.MatCapPath = CpuMaterial->MatCapTexturePath;
    Entry.DetailNormalPath = CpuMaterial->DetailNormalTexturePath;
    Entry.ToonControlPath = CpuMaterial->ToonControlTexturePath;
    Entry.CustomShaderPath = CpuMaterial->CustomShaderPath;
    if (Entry.MaterialSlotIndex < MaterialCustomShaderPaths.size()) {
        MaterialCustomShaderPaths[Entry.MaterialSlotIndex] = Entry.CustomShaderPath;
    }

    const u32 AlbedoIndex = ResolveTextureBindless(Assets, Entry.AlbedoPath, DefaultWhiteBindless, WaitIfLoading);
    const u32 NormalIndex = ResolveTextureBindless(Assets, Entry.NormalPath, DefaultFlatNormalBindless, WaitIfLoading);
    const u32 OrmIndex = ResolveTextureBindless(Assets, Entry.OrmPath, DefaultOrmBindless, WaitIfLoading);
    const u32 EmissiveFallback = Entry.EmissivePath.empty() ? DefaultWhiteBindless : DefaultBlackBindless;
    const u32 EmissiveIndex = ResolveTextureBindless(Assets, Entry.EmissivePath, EmissiveFallback, WaitIfLoading);
    const u32 CustomIndex = ResolveTextureBindless(Assets, Entry.CustomPath, DefaultWhiteBindless, WaitIfLoading);
    const auto ResolveOptional = [&](const std::string& Path) {
        return Path.empty() ? rhi::Device::InvalidBindlessIndex
                            : ResolveTextureBindless(Assets, Path, rhi::Device::InvalidBindlessIndex, WaitIfLoading);
    };
    const u32 RampIndex = ResolveOptional(Entry.RampPath);
    const u32 FaceSdfIndex = ResolveOptional(Entry.FaceSdfPath);
    const u32 MatCapIndex = ResolveOptional(Entry.MatCapPath);
    const u32 DetailNormalIndex = ResolveOptional(Entry.DetailNormalPath);
    const u32 ToonControlIndex = ResolveOptional(Entry.ToonControlPath);

    const asset::MaterialBinaryDescription* Override = nullptr;
    if (MaterialOverrides) {
        const auto Found = MaterialOverrides->find(MaterialPath);
        Override = (Found != MaterialOverrides->end()) ? &Found->second : nullptr;
    }
    const asset::MaterialBinaryDescription& Description = (Override != nullptr) ? *Override : CpuMaterial->Description;

    GpuMaterialData Updated{};
    Updated.BaseColorFactor = core::Vec4{
        Description.BaseColorFactor[0],
        Description.BaseColorFactor[1],
        Description.BaseColorFactor[2],
        Description.BaseColorFactor[3],
    };
    Updated.EmissiveAndNormalScale = core::Vec4{
        Description.EmissiveFactor[0],
        Description.EmissiveFactor[1],
        Description.EmissiveFactor[2],
        Description.NormalScale,
    };
    Updated.PbrFactors = core::Vec4{
        Description.MetallicFactor,
        std::clamp(Description.RoughnessFactor, 0.045f, 1.0f),
        Description.OcclusionStrength,
        Description.AlphaCutoff,
    };
    Updated.AlbedoBindlessIndex = AlbedoIndex;
    Updated.NormalBindlessIndex = NormalIndex;
    Updated.OrmBindlessIndex = OrmIndex;
    Updated.EmissiveBindlessIndex = EmissiveIndex;
    Updated.CustomBindlessIndex = CustomIndex;
    Updated.ShadingModel = static_cast<u32>(Description.ShadingModel);
    Updated.MaterialFlags =
        (Description.AlphaMode == asset::MaterialAlphaMode::Mask ? interop::MaterialFlagAlphaMask : 0u) |
        (Description.DoubleSided != 0 ? interop::MaterialFlagDoubleSided : 0u) |
        (Description.AlphaMode == asset::MaterialAlphaMode::Blend ? interop::MaterialFlagAlphaBlend : 0u);
    Updated.PartRole = static_cast<u32>(Description.PartRole);
    const auto ToVec4 = [](const std::array<f32, 4>& Source) {
        return core::Vec4{Source[0], Source[1], Source[2], Source[3]};
    };
    Updated.CustomParams = ToVec4(Description.CustomParams);
    Updated.ToonParams = ToVec4(Description.ToonParams);
    Updated.ShadeColorFactor = ToVec4(Description.ShadeColorFactor);
    Updated.OutlineColor = ToVec4(Description.OutlineColor);
    Updated.RampBindlessIndex = RampIndex;
    Updated.FaceSdfBindlessIndex = FaceSdfIndex;
    Updated.MatCapBindlessIndex = MatCapIndex;
    Updated.ToonFlags = Description.ToonFlags;
    Updated.DielectricSpecular = ComputeDielectricSpecular(Description);
    Updated.ClearcoatParams = core::Vec4{
        std::clamp(Description.ClearcoatFactor, 0.0f, 1.0f),
        std::clamp(Description.ClearcoatRoughnessFactor, 0.045f, 1.0f),
        0.0f,
        0.0f,
    };
    Updated.DetailNormalBindlessIndex = DetailNormalIndex;
    Updated.DetailUvScale = Description.DetailUvScale;
    Updated.DetailNormalScale = Description.DetailNormalScale;
    Updated.ToonControlBindlessIndex = ToonControlIndex;

    GpuMaterialData& Destination = MaterialCpuTable[Entry.MaterialSlotIndex];
    if (!std::ranges::equal(std::as_bytes(std::span(&Destination, 1)), std::as_bytes(std::span(&Updated, 1)))) {
        Destination = Updated;
        MaterialsDirty = true;
    }

    return Entry.MaterialSlotIndex;
}

u32 GpuAssetCache::ResolveMaterial(asset::AssetManager& Assets, std::string_view MaterialPath, bool WaitIfLoading) {
    PLANA_PROFILE_SCOPE("GpuAssetCache::ResolveMaterial");
    if (!IsInitialized()) {
        return 0u;
    }
    return Impl->ResolveMaterialIndex(Assets, MaterialPath, WaitIfLoading);
}

bool GpuAssetCache::IsMaterialDoubleSided(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & interop::MaterialFlagDoubleSided) != 0u;
}

bool GpuAssetCache::IsMaterialAlphaBlend(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & interop::MaterialFlagAlphaBlend) != 0u;
}

bool GpuAssetCache::IsMaterialAlphaMask(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return false;
    }
    return (Impl->MaterialCpuTable[MaterialIndex].MaterialFlags & interop::MaterialFlagAlphaMask) != 0u;
}

void GpuAssetCache::SetMaterialOverrides(std::shared_ptr<const MaterialOverrideMap> Overrides) noexcept {
    Impl->MaterialOverrides = std::move(Overrides);
}

const GpuMaterialData* GpuAssetCache::FindMaterialData(u32 MaterialIndex) const noexcept {
    if (!IsInitialized() || MaterialIndex >= Impl->MaterialCpuTable.size()) {
        return nullptr;
    }
    return &Impl->MaterialCpuTable[MaterialIndex];
}

void GpuAssetCache::SyncMaterialBuffer() {
    if (!IsInitialized() || !Impl->MaterialsDirty || Impl->MaterialCpuTable.empty()) {
        return;
    }
    PLANA_PROFILE_SCOPE("GpuAssetCache::SyncMaterialBuffer");
    const bool Uploaded = Impl->MaterialBuffer.Upload(
        *Impl->Device,
        Impl->MaterialCpuTable.data(),
        Impl->MaterialCpuTable.size() * sizeof(GpuMaterialData)
    );
    Impl->MaterialsDirty = !Uploaded;
}

}  // namespace plana::render
