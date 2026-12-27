#include "TerrainTiles.h"

#include <format>

#include "TerrainMesh.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Profiler.h"

namespace plana::render_extract {

namespace {

[[nodiscard]] std::string MaterialName(std::string_view TerrainName) {
    return std::format("{}/material", TerrainName);
}

[[nodiscard]] std::string WeightsName(std::string_view TerrainName) {
    return std::format("{}/weights", TerrainName);
}

void MakeTiles(
    asset::AssetManager& Assets,
    std::string_view TerrainName,
    const asset::TerrainAssetPtr& Before,
    const asset::TerrainAssetData& After,
    std::vector<DrawnTerrainTile>& Tiles
) {
    PLANA_PROFILE_SCOPE("RenderExtract::MakeTerrainTiles");
    const core::UVec2 TileCount = asset::CountTerrainTiles(After.Header);
    const bool SameSize = Before != nullptr && Before->Header == After.Header;
    if (!SameSize) {
        Tiles.clear();
        Tiles.resize(static_cast<usize>(TileCount.x) * TileCount.y);
    }
    for (u32 Index = 0; Index < Tiles.size(); ++Index) {
        const core::UVec2 Tile{Index % TileCount.x, Index / TileCount.x};
        if (SameSize && IsSameTerrainTile(*Before, After, Tile)) {
            continue;
        }
        const std::string Name = std::format("{}/tile_{}", TerrainName, Index);
        Tiles[Index] = {
            .Name = core::StringId::FromText(Name),
            .Mesh = Assets.RegisterMemoryMesh(Name, MakeTerrainTile(After, Tile, MaterialName(TerrainName))),
        };
    }
}

}  // namespace

void UpdateDrawnTerrain(
    asset::AssetManager& Assets,
    const std::string& Path,
    const landscape::TerrainComponent& Wanted,
    std::string_view TerrainName,
    bool WaitForAssets,
    DrawnTerrain& Drawn
) {
    if (Drawn.Path != Path || !Drawn.Source.HoldsSlot() ||
        Assets.GetState(Drawn.Source.Get()) == asset::AssetLoadState::Unloaded) {
        Drawn.Path = Path;
        Drawn.Source = WaitForAssets ? Assets.LoadTerrainSync(Path) : Assets.LoadTerrainAsync(Path);
    } else if (WaitForAssets) {
        Assets.Wait(Drawn.Source.Get());
    }
    if (!Drawn.Material.HoldsSlot() || Drawn.MadeFrom.Layers != Wanted.Layers) {
        Drawn.Material = Assets.RegisterMemoryMaterial(
            MaterialName(TerrainName),
            MakeTerrainMaterial(Wanted, WeightsName(TerrainName))
        );
    }
    if (Drawn.MadeFrom != Wanted) {
        Drawn.MadeFrom = Wanted;
    }

    asset::TerrainAssetPtr Loaded = Assets.TryGetTerrain(Drawn.Source.Get());
    if (Loaded == nullptr || Loaded == Drawn.Shown) {
        return;
    }
    MakeTiles(Assets, TerrainName, Drawn.Shown, *Loaded, Drawn.Tiles);
    if (Drawn.Shown == nullptr || Drawn.Shown->LayerWeightsRgba8 != Loaded->LayerWeightsRgba8) {
        Drawn.Weights = Assets.RegisterMemoryTexture(WeightsName(TerrainName), MakeTerrainWeightsTexture(*Loaded));
    }
    Drawn.Shown = std::move(Loaded);
}

}  // namespace plana::render_extract
