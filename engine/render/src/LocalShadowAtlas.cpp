#include "plana/render/LocalShadowAtlas.h"

#include <algorithm>

namespace plana::render {

namespace {

// Every tile is at least AtlasResolution / MinTileDivisor texels; tiles are packed in Z-order of that grid.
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

void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
) {
    OutTiles.clear();
    if (Candidates.empty() || MaxTiles == 0u || AtlasResolution < MinTileDivisor) {
        return;
    }
    std::vector<LocalShadowCandidate> Ranked(Candidates.begin(), Candidates.end());
    std::ranges::stable_sort(Ranked, [](const LocalShadowCandidate& Lhs, const LocalShadowCandidate& Rhs) {
        return Lhs.Priority > Rhs.Priority;
    });
    if (Ranked.size() > MaxTiles) {
        Ranked.resize(MaxTiles);
    }

    // Sizes only shrink along the ranking, so the used area (in minimum-tile units) is always a multiple of the
    // next tile's area and the next tile starts at the next Z-order block of its own size.
    const u32 MinTile = AtlasResolution / MinTileDivisor;
    const u32 TotalUnits = MinTileDivisor * MinTileDivisor;
    u32 UsedUnits = 0;
    for (const LocalShadowCandidate& Candidate : Ranked) {
        const u32 Size = ChooseLocalShadowTileSize(Candidate.Priority, AtlasResolution);
        const u32 Blocks = Size / MinTile;
        const u32 Units = Blocks * Blocks;
        if (UsedUnits + Units > TotalUnits) {
            break;
        }
        const u32 BlockIndex = UsedUnits / Units;
        OutTiles.push_back(
            LocalShadowTile{
                .LightIndex = Candidate.LightIndex,
                .X = CompactEvenBits(BlockIndex) * Size,
                .Y = CompactEvenBits(BlockIndex >> 1u) * Size,
                .Size = Size,
            }
        );
        UsedUnits += Units;
    }
}

}  // namespace plana::render
