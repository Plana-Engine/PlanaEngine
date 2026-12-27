#include "plana/render/LocalShadowAtlas.h"

#include <algorithm>

namespace plana::render {

namespace {

constexpr u32 MinTileDivisor = 16u;

[[nodiscard]] u32 CompactEvenBits(u32 Value) noexcept {
    Value &= 0x55555555u;
    Value = (Value | (Value >> 1u)) & 0x33333333u;
    Value = (Value | (Value >> 2u)) & 0x0F0F0F0Fu;
    Value = (Value | (Value >> 4u)) & 0x00FF00FFu;
    Value = (Value | (Value >> 8u)) & 0x0000FFFFu;
    return Value;
}

}  // namespace

u32 ChooseLocalShadowTileSize(f32 Priority, u32 AtlasResolution) noexcept {
    u32 Divisor = MinTileDivisor;
    if (Priority >= 1.5f) {
        Divisor = 4u;
    } else if (Priority >= 0.5f) {
        Divisor = 8u;
    }
    return std::max(AtlasResolution / Divisor, 1u);
}

u32 ChooseLocalShadowCandidateTileSize(const LocalShadowCandidate& Candidate, u32 AtlasResolution) noexcept {
    const u32 Size = ChooseLocalShadowTileSize(Candidate.Priority, AtlasResolution);
    if (!Candidate.IsPoint) {
        return Size;
    }
    return std::max({Size / 2u, AtlasResolution / MinTileDivisor, 1u});
}

void AppendLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& Tiles
) {
    if (Candidates.empty() || MaxLights == 0u || MaxTiles == 0u || AtlasResolution < MinTileDivisor) {
        return;
    }
    struct Ranked {
        LocalShadowCandidate Candidate;
        u32 Size = 0;
    };
    std::vector<Ranked> Order;
    Order.reserve(Candidates.size());
    for (const LocalShadowCandidate& Candidate : Candidates) {
        Order.push_back(
            Ranked{.Candidate = Candidate, .Size = ChooseLocalShadowCandidateTileSize(Candidate, AtlasResolution)}
        );
    }
    std::ranges::stable_sort(Order, [](const Ranked& Lhs, const Ranked& Rhs) {
        if (Lhs.Size != Rhs.Size) {
            return Lhs.Size > Rhs.Size;
        }
        return Lhs.Candidate.Priority > Rhs.Candidate.Priority;
    });

    const u32 MinTile = AtlasResolution / MinTileDivisor;
    const u32 TotalUnits = MinTileDivisor * MinTileDivisor;
    u32 UsedUnits = 0;
    for (const LocalShadowTile& Tile : Tiles) {
        const u32 Blocks = Tile.Size / MinTile;
        UsedUnits += Blocks * Blocks;
    }
    u32 Lights = 0;
    for (const Ranked& Entry : Order) {
        if (Lights >= MaxLights) {
            break;
        }
        const u32 TileCount = Entry.Candidate.IsPoint ? LocalShadowPointFaceCount : 1u;
        const u32 Blocks = Entry.Size / MinTile;
        const u32 Units = Blocks * Blocks;
        if (UsedUnits + (Units * TileCount) > TotalUnits || Tiles.size() + TileCount > MaxTiles) {
            continue;
        }
        for (u32 Face = 0; Face < TileCount; ++Face) {
            const u32 BlockIndex = UsedUnits / Units;
            Tiles.push_back(
                LocalShadowTile{
                    .LightIndex = Entry.Candidate.LightIndex,
                    .Face = Face,
                    .X = CompactEvenBits(BlockIndex) * Entry.Size,
                    .Y = CompactEvenBits(BlockIndex >> 1u) * Entry.Size,
                    .Size = Entry.Size,
                }
            );
            UsedUnits += Units;
        }
        ++Lights;
    }
}

void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
) {
    OutTiles.clear();
    AppendLocalShadowTiles(Candidates, MaxLights, MaxTiles, AtlasResolution, OutTiles);
}

}  // namespace plana::render
