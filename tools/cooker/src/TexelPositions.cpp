#include "plana/cooker/TexelPositions.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace plana::cooker {

TexelPositions FindTexelPositions(std::span<const UvVertex> Triangles, u32 MapSize) {
    const usize TexelCount = usize{MapSize} * MapSize;
    TexelPositions Texels{.PositionsM = std::vector<core::Vec3>(TexelCount), .Used = std::vector<u8>(TexelCount)};
    for (usize First = 0; First + 2 < Triangles.size(); First += 3) {
        const std::span<const UvVertex> Corners = Triangles.subspan(First, 3);
        std::array<core::Vec2, 3> Uv{};
        for (usize Corner = 0; Corner < 3; ++Corner) {
            Uv[Corner] = Corners[Corner].Uv * static_cast<f32>(MapSize) - 0.5f;
        }
        const auto Cross = [](core::Vec2 A, core::Vec2 B) {
            return A.x * B.y - A.y * B.x;
        };
        const f32 Area = Cross(Uv[1] - Uv[0], Uv[2] - Uv[0]);
        if (std::abs(Area) < 1e-6f) {
            continue;
        }
        const core::Vec2 Low = glm::min(Uv[0], glm::min(Uv[1], Uv[2]));
        const core::Vec2 High = glm::max(Uv[0], glm::max(Uv[1], Uv[2]));
        const f32 Last = static_cast<f32>(MapSize - 1);
        const auto FirstX = static_cast<u32>(std::clamp(std::ceil(Low.x), 0.0f, Last));
        const auto FirstY = static_cast<u32>(std::clamp(std::ceil(Low.y), 0.0f, Last));
        for (u32 Y = FirstY; Y < MapSize && static_cast<f32>(Y) <= High.y; ++Y) {
            for (u32 X = FirstX; X < MapSize && static_cast<f32>(X) <= High.x; ++X) {
                const core::Vec2 Point{static_cast<f32>(X), static_cast<f32>(Y)};
                const f32 Second = Cross(Point - Uv[0], Uv[2] - Uv[0]) / Area;
                const f32 Third = Cross(Uv[1] - Uv[0], Point - Uv[0]) / Area;
                if (Second < 0.0f || Third < 0.0f || Second + Third > 1.0f) {
                    continue;
                }
                const usize Texel = usize{Y} * MapSize + X;
                Texels.PositionsM[Texel] = Corners[0].PositionM * (1.0f - Second - Third) +
                    Corners[1].PositionM * Second + Corners[2].PositionM * Third;
                Texels.Used[Texel] = 1;
            }
        }
    }
    return Texels;
}

void PadIslands(std::vector<f32>& Values, std::vector<u8>& Used, u32 MapSize) {
    constexpr u32 Passes = 6;
    for (u32 Pass = 0; Pass < Passes; ++Pass) {
        const std::vector<u8> Before = Used;
        for (usize Texel = 0; Texel < Values.size(); ++Texel) {
            if (Before[Texel] != 0) {
                continue;
            }
            const usize X = Texel % MapSize;
            const usize Y = Texel / MapSize;
            f32 Sum = 0.0f;
            u32 Count = 0;
            const auto Add = [&](bool Exists, usize Neighbor) {
                if (Exists && Before[Neighbor] != 0) {
                    Sum += Values[Neighbor];
                    ++Count;
                }
            };
            Add(X > 0, Texel - 1);
            Add(X + 1 < MapSize, Texel + 1);
            Add(Y > 0, Texel - MapSize);
            Add(Y + 1 < MapSize, Texel + MapSize);
            if (Count > 0) {
                Values[Texel] = Sum / static_cast<f32>(Count);
                Used[Texel] = 1;
            }
        }
    }
}

}  // namespace plana::cooker
