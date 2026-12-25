#include "plana/cooker/FaceShadowMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>

namespace plana::cooker {

namespace {

// Painted edges never match to the pixel. More than this share of texels lit again at a later angle is a mistake.
constexpr f32 MaxRelitRatio = 0.005f;
constexpr f32 BehindAngleDeg = 180.0f;

// Squared distances along one row or column (Felzenszwalb and Huttenlocher, Distance Transforms of Sampled Functions).
void TransformLine(std::vector<f32>& Line, std::vector<usize>& Sites, std::vector<f32>& Bounds, std::vector<f32>& Out) {
    const auto Square = [](usize Value) {
        return static_cast<f32>(Value) * static_cast<f32>(Value);
    };
    usize Last = 0;
    Sites[0] = 0;
    Bounds[0] = -std::numeric_limits<f32>::max();
    for (usize Index = 1; Index < Line.size(); ++Index) {
        const auto CrossingWith = [&](usize Site) {
            return ((Line[Index] + Square(Index)) - (Line[Site] + Square(Site))) /
                   (2.0f * static_cast<f32>(Index - Site));
        };
        f32 Crossing = CrossingWith(Sites[Last]);
        while (Last > 0u && Crossing <= Bounds[Last]) {
            --Last;
            Crossing = CrossingWith(Sites[Last]);
        }
        ++Last;
        Sites[Last] = Index;
        Bounds[Last] = Crossing;
    }
    usize Current = 0;
    for (usize Index = 0; Index < Line.size(); ++Index) {
        while (Current < Last && Bounds[Current + 1u] < static_cast<f32>(Index)) {
            ++Current;
        }
        const usize Site = Sites[Current];
        Out[Index] = Square(Index > Site ? Index - Site : Site - Index) + Line[Site];
    }
    Line.swap(Out);
}

// Distance in texels from the middle of every texel to the edge of the nearest one whose Mask is Target. Without any it is longer than the image.
std::vector<f32> DistanceTo(const std::vector<u8>& Mask, u8 Target, usize Width, usize Height) {
    const f32 Far = static_cast<f32>((Width * Width) + (Height * Height));
    std::vector<f32> Distances(Mask.size());
    std::ranges::transform(Mask, Distances.begin(), [&](u8 Value) {
        return Value == Target ? 0.0f : Far;
    });
    const usize Longest = std::max(Width, Height);
    std::vector<usize> Sites(Longest);
    std::vector<f32> Bounds(Longest);
    std::vector<f32> Line;
    std::vector<f32> Out;
    const auto TransformAll = [&](usize LineCount, usize LineStep, usize Length, usize Step) {
        Line.resize(Length);
        Out.resize(Length);
        for (usize LineIndex = 0; LineIndex < LineCount; ++LineIndex) {
            for (usize Index = 0; Index < Length; ++Index) {
                Line[Index] = Distances[(LineIndex * LineStep) + (Index * Step)];
            }
            TransformLine(Line, Sites, Bounds, Out);
            for (usize Index = 0; Index < Length; ++Index) {
                Distances[(LineIndex * LineStep) + (Index * Step)] = Line[Index];
            }
        }
    };
    TransformAll(Width, 1u, Height, Width);
    TransformAll(Height, Width, Width, 1u);
    for (f32& Distance : Distances) {
        Distance = std::max(std::sqrt(Distance) - 0.5f, 0.0f);
    }
    return Distances;
}

core::Result<void> CheckImages(std::span<const FaceShadowImage> Images) {
    if (Images.size() < 2u) {
        return core::Fail(core::ErrorCode::InvalidData, "face shadows need at least 2 images");
    }
    const DecodedImageRgba& First = Images.front().Image;
    f32 PreviousAngleDeg = 0.0f;
    for (const FaceShadowImage& Shadow : Images) {
        if (!(Shadow.LightAngleDeg > PreviousAngleDeg && Shadow.LightAngleDeg < BehindAngleDeg)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "face shadow '{}' is at {} degrees: angles must grow from image to image, between 0 and 180",
                    Shadow.Name,
                    Shadow.LightAngleDeg
                )
            );
        }
        PreviousAngleDeg = Shadow.LightAngleDeg;
        const DecodedImageRgba& Image = Shadow.Image;
        if (Image.Width != First.Width || Image.Height != First.Height ||
            Image.PixelsRgba8.size() != usize{Image.Width} * Image.Height * 4u || Image.PixelsRgba8.empty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "face shadow '{}' is {} x {}: every image must be an 8-bit one as large as the first ({} x {})",
                    Shadow.Name,
                    Image.Width,
                    Image.Height,
                    First.Width,
                    First.Height
                )
            );
        }
    }
    return {};
}

}  // namespace

core::Result<DecodedImageRgba> BuildFaceShadowMap(std::span<const FaceShadowImage> Images) {
    if (core::Result<void> Checked = CheckImages(Images); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const usize Width = Images.front().Image.Width;
    const usize Height = Images.front().Image.Height;
    const usize TexelCount = Width * Height;

    // The images split the turn of the light into steps. In the step where a texel turns dark, how near it is to the
    // edge before and after says when.
    std::vector<f32> LimitDeg(TexelCount, 0.0f);
    std::vector<u8> LitBefore(TexelCount, 1u);
    std::vector<f32> InsideBefore;
    f32 AngleBefore = 0.0f;
    for (usize Step = 0; Step <= Images.size(); ++Step) {
        const bool IsLast = Step == Images.size();
        const f32 AngleDeg = IsLast ? BehindAngleDeg : Images[Step].LightAngleDeg;
        std::vector<u8> Lit(TexelCount, 0u);
        if (!IsLast) {
            usize RelitCount = 0;
            for (usize Texel = 0; Texel < TexelCount; ++Texel) {
                const bool IsWhite = Images[Step].Image.PixelsRgba8[Texel * 4u] >= 128u;
                RelitCount += IsWhite && LitBefore[Texel] == 0u ? 1u : 0u;
                Lit[Texel] = IsWhite && LitBefore[Texel] != 0u ? 1u : 0u;
            }
            if (static_cast<f32>(RelitCount) > MaxRelitRatio * static_cast<f32>(TexelCount)) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "face shadow '{}' lights {:.1f}% of the image again that '{}' has in shadow: a shadow may only "
                        "grow with the angle",
                        Images[Step].Name,
                        100.0 * static_cast<f64>(RelitCount) / static_cast<f64>(TexelCount),
                        Images[Step - 1u].Name
                    )
                );
            }
        }
        const bool HasEdge = std::ranges::contains(Lit, u8{1u});
        if (Step == 0u && !HasEdge) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("face shadow '{}' is all black: the first image shows where light is left", Images[0].Name)
            );
        }
        const std::vector<f32> Outside = DistanceTo(Lit, 1u, Width, Height);
        // Toward an image with no light left there is no other edge, so the texel farthest inside turns dark last.
        f32 Farthest = 0.0f;
        for (usize Texel = 0; Texel < TexelCount; ++Texel) {
            if (LitBefore[Texel] != 0u && Lit[Texel] == 0u) {
                Farthest = std::max(Farthest, HasEdge ? Outside[Texel] : InsideBefore[Texel]);
            }
        }
        for (usize Texel = 0; Texel < TexelCount; ++Texel) {
            if (LitBefore[Texel] == 0u || Lit[Texel] != 0u) {
                continue;
            }
            f32 Ratio = 0.0f;
            if (Step == 0u) {
                Ratio = 1.0f - (Outside[Texel] / Farthest);
            } else if (!HasEdge) {
                Ratio = InsideBefore[Texel] / Farthest;
            } else {
                Ratio = InsideBefore[Texel] / (InsideBefore[Texel] + Outside[Texel]);
            }
            LimitDeg[Texel] = std::lerp(AngleBefore, AngleDeg, Ratio);
        }
        InsideBefore = DistanceTo(Lit, 0u, Width, Height);
        LitBefore = std::move(Lit);
        AngleBefore = AngleDeg;
    }

    DecodedImageRgba Map{.Width = Images.front().Image.Width, .Height = Images.front().Image.Height};
    Map.PixelsRgba8.assign(TexelCount * 4u, 0u);
    for (usize Texel = 0; Texel < TexelCount; ++Texel) {
        const f32 LimitRad = LimitDeg[Texel] * std::numbers::pi_v<f32> / 180.0f;
        Map.PixelsRgba8[Texel * 4u] = static_cast<u8>(std::lround((0.5f - (0.5f * std::cos(LimitRad))) * 255.0f));
        Map.PixelsRgba8[(Texel * 4u) + 3u] = 255u;
    }
    return Map;
}

}  // namespace plana::cooker
