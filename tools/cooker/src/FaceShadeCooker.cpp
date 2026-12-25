#include "plana/cooker/FaceShadeCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

#include "plana/core/Angle.h"

namespace plana::cooker {

namespace {

constexpr u32 MapSize = 512;

// The average face, in its own millimeters: x toward the light from the middle, y up from the tip of the nose.
constexpr f32 AverageHalfWidth = 60.0f;
constexpr f32 AverageEyeHeight = 28.0f;
constexpr f32 AverageMouthHeight = -22.0f;
constexpr f32 AverageChinHeight = -52.0f;

// Hairline, forehead, brow, eye, cheek, nose tip, nostril, lips, under the lip, chin, neck.
constexpr std::array<f32, 11> EdgeHeights{113, 83, 48, 28, 11, 0, -11, -22, -33, -45, -67};

// The light that stays on the far cheek under the eye: the lid on top and a rounded tip below.
struct CheekLight {
    f32 TopHeight = 0.0f;
    f32 HalfWidth = 0.0f;
    f32 Length = 0.0f;
};

struct ShadeShape {
    f32 LightDegrees = 0.0f;
    std::array<f32, 11> Edge{};
    std::optional<CheekLight> Cheek;
    std::optional<std::array<core::Vec2, 3>> NoseShade;
};

using Triangle = std::array<core::Vec2, 3>;

const std::array<ShadeShape, 12> ShadeShapes{{
    {.LightDegrees = 20, .Edge = {-90, -90, -90, -90, -90, -90, -90, -90, -90, -90, -90}},
    {.LightDegrees = 30,
     .Edge = {-84, -82, -80, -82, -82, -80, -74, -66, -56, -46, -36},
     .NoseShade = Triangle{{{0, -2}, {-3, -8}, {0, -9}}}},
    {.LightDegrees = 45,
     .Edge = {-60, -58, -56, -59, -59, -56, -51, -45, -38, -29, -22},
     .NoseShade = Triangle{{{0, 4}, {-6, -8.7f}, {0, -10.7f}}}},
    {.LightDegrees = 60,
     .Edge = {-50, -46, -42, -48, -52, -50, -44, -35, -27, -19, -12},
     .NoseShade = Triangle{{{0, 9}, {-9.5f, -8.5f}, {-1, -11.2f}}}},
    {.LightDegrees = 73,
     .Edge = {-36, -31, -22, -17, -11, -5, -10, -18, -12, -9, -5},
     .Cheek = CheekLight{.TopHeight = 13, .HalfWidth = 17, .Length = 30}},
    {.LightDegrees = 86,
     .Edge = {-20, -14, -5, -5, -3, 1.5f, -3, -8, -3, -3, 1},
     .Cheek = CheekLight{.TopHeight = 11.5f, .HalfWidth = 13, .Length = 21}},
    {.LightDegrees = 98,
     .Edge = {-4, 2, 10, 6, 3, 6, 2, -1, 5, 2, 5},
     .Cheek = CheekLight{.TopHeight = 9, .HalfWidth = 7, .Length = 9}},
    {.LightDegrees = 108, .Edge = {10, 16, 23, 17, 14, 15, 11, 7.5f, 12, 8, 10}},
    {.LightDegrees = 122, .Edge = {26, 33, 40, 35, 32, 29, 24, 20, 19, 14, 14}},
    {.LightDegrees = 137, .Edge = {44, 48, 52, 47, 41, 37, 33, 31, 27, 20, 18}},
    {.LightDegrees = 152, .Edge = {60, 64, 68, 64, 57, 51, 46, 41, 35, 26, 23}},
    {.LightDegrees = 168, .Edge = {100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100}},
}};

// Above zero on the lit side of the edge of the shade.
[[nodiscard]] f32 DistanceFromEdge(const std::array<f32, 11>& Edge, core::Vec2 Point) {
    const auto Slope = [&Edge](usize Index) {
        const usize Above = Index == 0 ? 0 : Index - 1;
        const usize Below = std::min(Index + 1, Edge.size() - 1);
        return (Edge[Below] - Edge[Above]) / (EdgeHeights[Below] - EdgeHeights[Above]);
    };
    const f32 Height = std::clamp(Point.y, EdgeHeights.back(), EdgeHeights.front());
    usize Upper = 0;
    while (Upper + 2 < Edge.size() && Height < EdgeHeights[Upper + 1]) {
        ++Upper;
    }
    const f32 Span = EdgeHeights[Upper + 1] - EdgeHeights[Upper];
    const f32 T = (Height - EdgeHeights[Upper]) / Span;
    const f32 T2 = T * T;
    const f32 T3 = T2 * T;
    const f32 X = (2.0f * T3 - 3.0f * T2 + 1.0f) * Edge[Upper] + (T3 - 2.0f * T2 + T) * Span * Slope(Upper) +
        (3.0f * T2 - 2.0f * T3) * Edge[Upper + 1] + (T3 - T2) * Span * Slope(Upper + 1);
    const f32 Lean = std::lerp(Slope(Upper), Slope(Upper + 1), T);
    return (Point.x - X) / std::sqrt(1.0f + Lean * Lean);
}

// Above zero inside.
[[nodiscard]] f32 DistanceInside(std::span<const core::Vec2> Polygon, core::Vec2 Point) {
    f32 Nearest = std::numeric_limits<f32>::max();
    bool Inside = false;
    for (usize Index = 0; Index < Polygon.size(); ++Index) {
        const core::Vec2 From = Polygon[Index];
        const core::Vec2 Side = Polygon[(Index + 1) % Polygon.size()] - From;
        const core::Vec2 Offset = Point - From;
        const f32 Along = std::clamp(glm::dot(Offset, Side) / glm::dot(Side, Side), 0.0f, 1.0f);
        Nearest = std::min(Nearest, glm::length(Offset - Side * Along));
        const bool Crosses = (From.y > Point.y) != (From.y + Side.y > Point.y);
        if (Crosses && Point.x < From.x + Side.x * (Point.y - From.y) / Side.y) {
            Inside = !Inside;
        }
    }
    return Inside ? Nearest : -Nearest;
}

[[nodiscard]] std::vector<core::Vec2> OutlineOf(const CheekLight& Light) {
    constexpr u32 Steps = 12;
    constexpr f32 EyeMiddle = -30.0f;
    constexpr f32 LidDip = 2.2f;
    const core::Vec2 Tip{EyeMiddle - Light.HalfWidth * 0.12f, Light.TopHeight - Light.Length};
    const auto Curve = [](core::Vec2 From, core::Vec2 Bend, core::Vec2 To, f32 T) {
        return From * (1.0f - T) * (1.0f - T) + Bend * 2.0f * T * (1.0f - T) + To * T * T;
    };
    const core::Vec2 Outer{EyeMiddle - Light.HalfWidth, Light.TopHeight};
    const core::Vec2 Inner{EyeMiddle + Light.HalfWidth, Light.TopHeight};
    const f32 BendHeight = Light.TopHeight - Light.Length * 0.62f;
    std::vector<core::Vec2> Outline;
    const auto Append = [&](core::Vec2 From, core::Vec2 Bend, core::Vec2 To) {
        for (u32 Step = 0; Step < Steps; ++Step) {
            Outline.push_back(Curve(From, Bend, To, static_cast<f32>(Step) / Steps));
        }
    };
    Append(Outer, {EyeMiddle, Light.TopHeight - 2.0f * LidDip}, Inner);
    Append(Inner, {EyeMiddle + Light.HalfWidth * 0.42f, BendHeight}, Tip);
    Append(Tip, {EyeMiddle - Light.HalfWidth * 0.78f, BendHeight}, Outer);
    return Outline;
}

class AverageFaceShade {
public:
    AverageFaceShade() {
        for (usize Index = 0; Index < ShadeShapes.size(); ++Index) {
            if (const auto& Cheek = ShadeShapes[Index].Cheek) {
                CheekOutlines[Index] = OutlineOf(*Cheek);
            }
        }
    }

    // The light angle at which the point falls into shade.
    [[nodiscard]] f32 FindLimitDegrees(core::Vec2 Point) const {
        f32 Previous = FindLight(0, Point);
        for (usize Index = 1; Index < ShadeShapes.size(); ++Index) {
            const f32 Light = FindLight(Index, Point);
            if (Light <= 0.0f) {
                const f32 Ratio = std::max(Previous, 0.0f) / (std::max(Previous, 0.0f) - Light + 1e-4f);
                return std::lerp(ShadeShapes[Index - 1].LightDegrees, ShadeShapes[Index].LightDegrees, Ratio);
            }
            Previous = Light;
        }
        return ShadeShapes.back().LightDegrees;
    }

private:
    [[nodiscard]] f32 FindLight(usize Index, core::Vec2 Point) const {
        const ShadeShape& Shape = ShadeShapes[Index];
        f32 Light = DistanceFromEdge(Shape.Edge, Point);
        if (Shape.NoseShade) {
            Light = std::min(Light, -DistanceInside(*Shape.NoseShade, Point));
        }
        if (Shape.Cheek) {
            Light = std::max(Light, DistanceInside(CheekOutlines[Index], Point));
        }
        return Light;
    }

    std::array<std::vector<core::Vec2>, 12> CheekOutlines;
};

struct FaceTexels {
    std::vector<core::Vec3> PositionsM = std::vector<core::Vec3>(usize{MapSize} * MapSize);
    std::vector<u8> Used = std::vector<u8>(usize{MapSize} * MapSize);
};

// Moves a point of the model's face to the same feature of the average face.
class FaceFit {
public:
    FaceFit(const FaceShadeLandmarks& InLandmarks, const FaceTexels& Texels)
        : Landmarks(InLandmarks) {
        const f32 EyeToNose = Landmarks.EyeHeightM - Landmarks.NoseTipHeightM;
        for (usize Texel = 0; Texel < Texels.Used.size(); ++Texel) {
            const core::Vec3& PositionM = Texels.PositionsM[Texel];
            if (Texels.Used[Texel] == 0) {
                continue;
            }
            if (std::abs(PositionM.y - Landmarks.EyeHeightM) < EyeToNose * 0.5f) {
                HalfWidthM = std::max(HalfWidthM, std::abs(PositionM.x));
            }
            if (std::abs(PositionM.y - Landmarks.NoseTipHeightM) < EyeToNose * 0.25f) {
                NoseForwardM = std::max(NoseForwardM, glm::dot(PositionM, core::Axis::Forward));
            }
        }
    }

    [[nodiscard]] bool FindsFace() const {
        return HalfWidthM > 0.0f && NoseForwardM > std::numeric_limits<f32>::lowest();
    }

    [[nodiscard]] f32 GetHalfWidthM() const {
        return HalfWidthM;
    }

    [[nodiscard]] core::Vec2 ToAverageFace(core::Vec3 PositionM) const {
        const f32 Scale = AverageHalfWidth / HalfWidthM;
        const f32 TowardLight = -glm::dot(PositionM, core::Axis::Right) * Scale;
        const f32 BehindNose = (NoseForwardM - glm::dot(PositionM, core::Axis::Forward)) * Scale;
        // The side of the head goes on past what the front view shows.
        constexpr f32 CheekBehindNose = 37.0f;
        const f32 AroundSide = std::max(BehindNose - CheekBehindNose, 0.0f) *
            std::clamp((std::abs(TowardLight) - 40.0f) / 12.0f, 0.0f, 1.0f);
        return {TowardLight + std::copysign(AroundSide, TowardLight), ToAverageHeight(PositionM.y)};
    }

private:
    [[nodiscard]] f32 ToAverageHeight(f32 HeightM) const {
        const f32 FromNoseM = HeightM - Landmarks.NoseTipHeightM;
        if (FromNoseM >= 0.0f) {
            return FromNoseM * AverageEyeHeight / (Landmarks.EyeHeightM - Landmarks.NoseTipHeightM);
        }
        const f32 MouthM = Landmarks.MouthHeightM - Landmarks.NoseTipHeightM;
        if (FromNoseM >= MouthM) {
            return FromNoseM * AverageMouthHeight / MouthM;
        }
        return AverageMouthHeight +
            (HeightM - Landmarks.MouthHeightM) * (AverageChinHeight - AverageMouthHeight) /
            (Landmarks.ChinHeightM - Landmarks.MouthHeightM);
    }

    const FaceShadeLandmarks Landmarks;
    f32 HalfWidthM = 0.0f;
    f32 NoseForwardM = std::numeric_limits<f32>::lowest();
};

[[nodiscard]] FaceTexels FindTexelPositions(std::span<const FaceShadeVertex> Triangles) {
    FaceTexels Texels;
    for (usize First = 0; First + 2 < Triangles.size(); First += 3) {
        const std::span<const FaceShadeVertex> Corners = Triangles.subspan(First, 3);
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
        constexpr f32 Last = static_cast<f32>(MapSize - 1);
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

// How far, on average, a texel and its mirror image are from mirrored places on the face.
[[nodiscard]] f32 FindMirrorErrorM(const FaceTexels& Texels) {
    f32 Sum = 0.0f;
    u32 Count = 0;
    for (usize Texel = 0; Texel < Texels.Used.size(); ++Texel) {
        const usize X = Texel % MapSize;
        const usize Mirrored = Texel - X + (MapSize - 1 - X);
        if (Texels.Used[Texel] != 0 && Texels.Used[Mirrored] != 0) {
            Sum += std::abs(Texels.PositionsM[Texel].x + Texels.PositionsM[Mirrored].x);
            ++Count;
        }
    }
    return Count == 0 ? std::numeric_limits<f32>::max() : Sum / static_cast<f32>(Count);
}

// Spreads the values over the edges of the UV islands, where filtering reads past them.
void PadIslands(std::vector<f32>& Values, std::vector<u8>& Used) {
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

}  // namespace

core::Result<DecodedImageRgba> DrawFaceShade(
    const FaceShadeLandmarks& Landmarks,
    std::span<const FaceShadeVertex> Triangles
) {
    if (!(Landmarks.EyeHeightM > Landmarks.NoseTipHeightM && Landmarks.NoseTipHeightM > Landmarks.MouthHeightM &&
          Landmarks.MouthHeightM > Landmarks.ChinHeightM)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "the heights of eye, nose tip, mouth and chin must follow from high to low"
        );
    }
    FaceTexels Texels = FindTexelPositions(Triangles);
    const FaceFit Fit(Landmarks, Texels);
    if (!Fit.FindsFace()) {
        return core::Fail(core::ErrorCode::InvalidData, "no part of the face lies at the given heights");
    }
    if (FindMirrorErrorM(Texels) > Fit.GetHalfWidthM() * 0.1f) {
        return core::Fail(core::ErrorCode::InvalidData, "the UVs of the face must mirror about u = 0.5");
    }

    const AverageFaceShade Shade;
    std::vector<f32> Values(Texels.Used.size(), 0.5f);
    for (usize Texel = 0; Texel < Values.size(); ++Texel) {
        if (Texels.Used[Texel] != 0) {
            const core::Degrees Limit{Shade.FindLimitDegrees(Fit.ToAverageFace(Texels.PositionsM[Texel]))};
            Values[Texel] = 0.5f - 0.5f * std::cos(core::ToRadians(Limit).Value);
        }
    }
    PadIslands(Values, Texels.Used);

    DecodedImageRgba Image{.Width = MapSize, .Height = MapSize};
    Image.PixelsRgba8.reserve(Values.size() * 4u);
    for (const f32 Value : Values) {
        Image.PixelsRgba8.insert(Image.PixelsRgba8.end(), {static_cast<u8>(std::lround(Value * 255.0f)), 0, 0, 255});
    }
    return Image;
}

}  // namespace plana::cooker
