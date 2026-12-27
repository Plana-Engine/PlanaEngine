#include "plana/cooker/HairShadeCooker.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

namespace plana::cooker {

namespace {

constexpr u32 MapSize = 1024;
constexpr f32 NeutralBias = 0.5f;

// Ridges side by side around a circle, each with its own width and height.
class LockRing {
public:
    LockRing(u32 LockCount, u32 Seed)
        : Edges(LockCount)
        , Heights(LockCount) {
        std::mt19937 Random(Seed);
        const auto Draw = [&Random](f32 Low, f32 High) {
            return std::lerp(Low, High, static_cast<f32>(Random() >> 8u) / static_cast<f32>(1u << 24u));
        };
        for (u32 Lock = 0; Lock < LockCount; ++Lock) {
            Edges[Lock] = (static_cast<f32>(Lock) + Draw(0.0f, 0.6f)) / static_cast<f32>(LockCount);
            Heights[Lock] = Draw(0.35f, 1.0f);
        }
    }

    // From 0 between two locks to the lock's height in its middle.
    [[nodiscard]] f32 HeightAt(f32 AroundRatio) const {
        const auto Next = static_cast<usize>(std::ranges::upper_bound(Edges, AroundRatio) - Edges.begin());
        const usize Lock = (Next + Edges.size() - 1u) % Edges.size();
        const f32 From = Next == 0u ? Edges.back() - 1.0f : Edges[Lock];
        const f32 To = Next == Edges.size() ? Edges.front() + 1.0f : Edges[Next];
        const f32 Across = (AroundRatio - From) / (To - From);
        return (1.0f - std::abs(2.0f * Across - 1.0f)) * Heights[Lock];
    }

private:
    std::vector<f32> Edges;
    std::vector<f32> Heights;
};

}  // namespace

core::Result<DecodedImageRgba> DrawHairShade(u32 LockCount, std::span<const UvVertex> Triangles) {
    if (Triangles.empty() || LockCount == 0u) {
        return core::Fail(core::ErrorCode::InvalidData, "hair needs triangles and at least one lock");
    }
    core::Vec3 MiddleM{0.0f};
    f32 CrownM = std::numeric_limits<f32>::lowest();
    for (const UvVertex& Vertex : Triangles) {
        MiddleM += Vertex.PositionM / static_cast<f32>(Triangles.size());
        CrownM = std::max(CrownM, Vertex.PositionM.y);
    }

    constexpr f32 WideShare = 0.65f;
    const LockRing Wide(LockCount, 1u);
    const LockRing Fine(LockCount * 3u, 2u);
    TexelPositions Texels = FindTexelPositions(Triangles, MapSize);
    std::vector<f32> Values(Texels.Used.size(), 0.0f);
    f32 Sum = 0.0f;
    u32 UsedCount = 0;
    for (usize Texel = 0; Texel < Values.size(); ++Texel) {
        if (Texels.Used[Texel] != 0) {
            const core::Vec3 FromMiddleM = Texels.PositionsM[Texel] - MiddleM;
            const f32 AroundRatio = std::atan2(FromMiddleM.x, FromMiddleM.z) / (2.0f * std::numbers::pi_v<f32>)+0.5f;
            Values[Texel] = std::lerp(Fine.HeightAt(AroundRatio), Wide.HeightAt(AroundRatio), WideShare);
            Sum += Values[Texel];
            ++UsedCount;
        }
    }
    const f32 Mean = Sum / static_cast<f32>(std::max(UsedCount, 1u));
    for (usize Texel = 0; Texel < Values.size(); ++Texel) {
        // The locks meet at the crown.
        constexpr f32 FullBelowCrownM = 0.09f;
        const f32 Fade = std::clamp((CrownM - Texels.PositionsM[Texel].y) / FullBelowCrownM, 0.0f, 1.0f);
        constexpr f32 Strength = 0.5f;
        Values[Texel] = Texels.Used[Texel] != 0 ? NeutralBias + (Values[Texel] - Mean) * Fade * Strength : NeutralBias;
    }
    PadIslands(Values, Texels.Used, MapSize);

    DecodedImageRgba Image{.Width = MapSize, .Height = MapSize};
    Image.PixelsRgba8.reserve(Values.size() * 4u);
    for (const f32 Value : Values) {
        // Outside these the material reads the bias as always in shade or always lit.
        const auto Bias = static_cast<u8>(std::lround(std::clamp(Value, 0.1f, 0.9f) * 255.0f));
        Image.PixelsRgba8.insert(Image.PixelsRgba8.end(), {255, Bias, 128, 255});
    }
    return Image;
}

}  // namespace plana::cooker
