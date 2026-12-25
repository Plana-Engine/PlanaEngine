#include "GlyphDistanceField.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <numbers>

#include "plana/core/Math.h"

namespace plana::ui {

namespace {

constexpr f32 CoveragePerLevel = 1.0f / 256.0f;
constexpr f32 FullCoverage = 255.0f * CoveragePerLevel;
constexpr f32 FarPixels = 1.0e6f;

struct NearestEdge {
    core::Vec2 Offset{FarPixels, 0.0f};
    f32 Distance = FarPixels;
};

// Where the edge crosses a partly covered pixel: a straight edge across the gradient that leaves this much covered.
f32 DistanceToEdge(core::Vec2 Direction, f32 Coverage) {
    const f32 Major = std::max(std::abs(Direction.x), std::abs(Direction.y));
    const f32 Minor = std::min(std::abs(Direction.x), std::abs(Direction.y));
    if (Minor == 0.0f) {
        return 0.5f - Coverage;
    }
    const f32 CornerCoverage = Minor / Major * 0.5f;
    if (Coverage < CornerCoverage) {
        return (Major + Minor) * 0.5f - std::sqrt(2.0f * Major * Minor * Coverage);
    }
    if (Coverage > 1.0f - CornerCoverage) {
        return std::sqrt(2.0f * Major * Minor * (1.0f - Coverage)) - (Major + Minor) * 0.5f;
    }
    return (0.5f - Coverage) * Major;
}

// The anti-aliased Euclidean distance transform of Gustavson and Strand (2011).
class DistanceTransform {
public:
    DistanceTransform(const GlyphCoverage& Source, u32 SpreadPixels)
        : Width(static_cast<i32>(Source.Width + 2 * SpreadPixels))
        , Height(static_cast<i32>(Source.Height + 2 * SpreadPixels))
        , Covered(static_cast<usize>(Width) * static_cast<usize>(Height), 0.0f)
        , Edges(Covered.size()) {
        for (u32 Row = 0; Row < Source.Height; ++Row) {
            const u8* Pixels = Source.Pixels + static_cast<std::ptrdiff_t>(Row) * Source.RowStride;
            const usize Target = At(static_cast<i32>(SpreadPixels), static_cast<i32>(Row + SpreadPixels));
            for (u32 Column = 0; Column < Source.Width; ++Column) {
                Covered[Target + Column] = static_cast<f32>(Pixels[Column]) * CoveragePerLevel;
            }
        }
        FindEdgePixels();
        SpreadEdges();
    }

    [[nodiscard]] GlyphDistanceField Encode(u32 SpreadPixels) const {
        GlyphDistanceField Field{
            .Pixels = std::vector<u8>(Covered.size()),
            .Width = static_cast<u32>(Width),
            .Height = static_cast<u32>(Height),
        };
        const f32 LevelsPerPixel = 128.0f / static_cast<f32>(SpreadPixels);
        for (usize Index = 0; Index < Covered.size(); ++Index) {
            const f32 Levels = std::floor(Edges[Index].Distance * LevelsPerPixel);
            const f32 Level = Covered[Index] < 0.5f ? 128.0f - Levels : 128.0f + Levels;
            Field.Pixels[Index] = static_cast<u8>(std::clamp(Level, 0.0f, 255.0f));
        }
        return Field;
    }

private:
    [[nodiscard]] usize At(i32 X, i32 Y) const {
        return static_cast<usize>(Y) * static_cast<usize>(Width) + static_cast<usize>(X);
    }

    [[nodiscard]] bool IsEdge(i32 X, i32 Y) const {
        const f32 Coverage = Covered[At(X, Y)];
        if (Coverage < FullCoverage) {
            return Coverage > 0.0f;
        }
        for (const i32 Row : {Y - 1, Y, Y + 1}) {
            const auto First = Covered.begin() + static_cast<std::ptrdiff_t>(At(X - 1, Row));
            if (std::find(First, First + 3, 0.0f) != First + 3) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] core::Vec2 CoverageGradient(i32 X, i32 Y) const {
        const auto Difference = [&](i32 AlongX, i32 AlongY) {
            const auto Step = [&](i32 Side) {
                const usize Ahead = At(X + AlongX + Side * AlongY, Y + AlongY + Side * AlongX);
                const usize Behind = At(X - AlongX + Side * AlongY, Y - AlongY + Side * AlongX);
                return Covered[Ahead] - Covered[Behind];
            };
            return Step(-1) + std::numbers::sqrt2_v<f32> * Step(0) + Step(1);
        };
        return {Difference(1, 0), Difference(0, 1)};
    }

    void FindEdgePixels() {
        for (i32 Y = 1; Y < Height - 1; ++Y) {
            for (i32 X = 1; X < Width - 1; ++X) {
                if (!IsEdge(X, Y)) {
                    continue;
                }
                const core::Vec2 Gradient = CoverageGradient(X, Y);
                const f32 Steepness = std::hypot(Gradient.x, Gradient.y);
                const core::Vec2 Direction = Steepness > 0.0f ? Gradient / Steepness : core::Vec2{0.0f, 0.0f};
                const f32 Distance = DistanceToEdge(Direction, Covered[At(X, Y)]);
                Edges[At(X, Y)] = {
                    .Offset = Direction * Distance,
                    .Distance = Steepness > 0.0f ? std::abs(Distance) : 0.0f,
                };
            }
        }
    }

    void TakeFromNeighbor(i32 X, i32 Y, i32 StepX, i32 StepY) {
        const NearestEdge& Neighbor = Edges[At(X + StepX, Y + StepY)];
        NearestEdge& Current = Edges[At(X, Y)];
        if (Neighbor.Distance - 1.0f >= Current.Distance) {
            return;
        }
        const core::Vec2 Offset = Neighbor.Offset + core::Vec2{static_cast<f32>(StepX), static_cast<f32>(StepY)};
        const f32 Distance = std::sqrt(Offset.x * Offset.x + Offset.y * Offset.y);
        if (Distance < Current.Distance) {
            Current = {.Offset = Offset, .Distance = Distance};
        }
    }

    void SpreadRowFrom(i32 Y, i32 StepY) {
        for (i32 X = 1; X < Width - 1; ++X) {
            TakeFromNeighbor(X, Y, -1, StepY);
            TakeFromNeighbor(X, Y, 0, StepY);
            TakeFromNeighbor(X, Y, 1, StepY);
            TakeFromNeighbor(X, Y, -1, 0);
        }
        for (i32 X = Width - 2; X >= 0; --X) {
            TakeFromNeighbor(X, Y, 1, 0);
        }
    }

    void SpreadEdges() {
        for (i32 Y = 1; Y < Height; ++Y) {
            SpreadRowFrom(Y, -1);
        }
        for (i32 Y = Height - 2; Y >= 0; --Y) {
            SpreadRowFrom(Y, 1);
        }
    }

    i32 Width;
    i32 Height;
    std::vector<f32> Covered;
    std::vector<NearestEdge> Edges;
};

}  // namespace

GlyphDistanceField MakeGlyphDistanceField(const GlyphCoverage& Coverage, u32 SpreadPixels) {
    return DistanceTransform(Coverage, SpreadPixels).Encode(SpreadPixels);
}

}  // namespace plana::ui
