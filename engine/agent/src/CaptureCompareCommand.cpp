#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "RecordingMetadata.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// Far under what one pixel of an image can show.
constexpr f64 CameraTolerance = 1e-4;
// Two captures of one unchanged moment differ by less than this.
constexpr i32 VisibleChannelDelta = 8;

[[nodiscard]] bool NearlyEqual(const core::Json& Left, const core::Json& Right, f64 Tolerance) {
    if (Left.IsNumber() && Right.IsNumber()) {
        return std::abs(Left.AsF64().value_or(0.0) - Right.AsF64().value_or(0.0)) <= Tolerance;
    }
    if (Left.IsArray() && Right.IsArray()) {
        return std::ranges::equal(
            Left.Elements(),
            Right.Elements(),
            [Tolerance](const core::Json& First, const core::Json& Second) {
                return NearlyEqual(First, Second, Tolerance);
            }
        );
    }
    if (Left.IsObject() && Right.IsObject()) {
        return Left.Size() == Right.Size() && std::ranges::all_of(Left.Members(), [&](const auto& Member) {
                   const core::Json* const Other = Right.Find(Member.first);
                   return Other != nullptr && NearlyEqual(Member.second, *Other, Tolerance);
               });
    }
    return Left == Right;
}

// What must be the same for a difference between the two pictures to come from the edit alone. Each line says how to
// capture 'after' again.
[[nodiscard]] std::vector<std::string> FindUnlikeConditions(
    const core::Json& Before,
    const core::Json& After,
    const render::ImageRgba8& BeforeImage,
    const render::ImageRgba8& AfterImage
) {
    std::vector<std::string> Unlike;
    const auto CheckSame = [&](std::string_view Name, const core::Json& Left, const core::Json& Right) {
        if (!(Left == Right)) {
            Unlike.push_back(
                std::format("{}: {} vs {}", Name, core::ToCompactJsonText(Left), core::ToCompactJsonText(Right))
            );
        }
    };
    if (BeforeImage.Width != AfterImage.Width || BeforeImage.Height != AfterImage.Height) {
        Unlike.push_back(
            std::format(
                "image size: {}x{} vs {}x{}",
                BeforeImage.Width,
                BeforeImage.Height,
                AfterImage.Width,
                AfterImage.Height
            )
        );
    }
    CheckSame("scene", Before["scene"], After["scene"]);
    CheckSame("fixed_tick_hz", Before["fixed_tick_hz"], After["fixed_tick_hz"]);
    CheckSame(
        "visualization_mode",
        Before["tuning"]["render"]["visualization_mode"],
        After["tuning"]["render"]["visualization_mode"]
    );

    const f64 TickHz = std::max(Before["fixed_tick_hz"].AsF64().value_or(60.0), 1.0);
    const std::optional<f64> BeforeSec = Before["time_sec"].AsF64();
    const std::optional<f64> AfterSec = After["time_sec"].AsF64();
    if (!BeforeSec.has_value() || !AfterSec.has_value()) {
        Unlike.emplace_back("time_sec: a capture does not say its game time; take it again with render_capture");
    } else if (std::abs(*BeforeSec - *AfterSec) > 0.5 / TickHz) {
        Unlike.push_back(
            std::format(
                "time_sec: {:.3f} vs {:.3f} s of game time; sim_stop (keeps your edits), then sim_step frames={}, "
                "then render_capture",
                *BeforeSec,
                *AfterSec,
                std::llround(*BeforeSec * TickHz)
            )
        );
    } else {
        CheckSame("sequences", Before["sequences"], After["sequences"]);
    }

    if (!Before["drawn_camera"].IsObject() || !After["drawn_camera"].IsObject()) {
        Unlike.emplace_back(
            "camera: a capture does not say where it was drawn from; take it again with render_capture"
        );
    } else if (
        !NearlyEqual(Before["drawn_camera"], After["drawn_camera"], CameraTolerance) ||
        Before.Contains("view") != After.Contains("view")
    ) {
        Unlike.push_back(
            Before.Contains("view")
                ? "camera: pass render_capture the same view: " + core::ToCompactJsonText(Before["view"])
                : std::format(
                      "camera: drawn from {} vs {}; pass both captures the same view to hold it still",
                      core::ToCompactJsonText(Before["drawn_camera"]["position"]),
                      core::ToCompactJsonText(After["drawn_camera"]["position"])
                  )
        );
    }
    return Unlike;
}

void ListChangedValues(
    const std::string& Path,
    const core::Json& Before,
    const core::Json& After,
    core::Json& OutChanged
) {
    if (Before.IsObject() && After.IsObject()) {
        for (const auto& [Name, Value] : Before.Members()) {
            ListChangedValues(std::format("{}.{}", Path, Name), Value, After[Name], OutChanged);
        }
        return;
    }
    if (!(Before == After)) {
        OutChanged[Path] = {{"before", Before}, {"after", After}};
    }
}

// Not a reason to refuse: these may be the edit itself.
[[nodiscard]] core::Json ListChangedSettings(const core::Json& Before, const core::Json& After) {
    core::Json Changed = core::Json::MakeObject();
    ListChangedValues("tuning", Before["tuning"], After["tuning"], Changed);
    ListChangedValues("build", Before["build"], After["build"], Changed);
    for (const std::string_view Component : {"Exposure", "DepthOfField"}) {
        ListChangedValues(
            "camera." + std::string(Component),
            Before["camera"]["components"][Component],
            After["camera"]["components"][Component],
            Changed
        );
    }
    return Changed;
}

struct PixelRect {
    u32 X = 0;
    u32 Y = 0;
    u32 Width = 0;
    u32 Height = 0;
};

struct VisibleChange {
    u64 Pixels = 0;
    i32 LargestDelta = 0;  // of one channel, also under what counts as visible
    PixelRect Rect;
};

[[nodiscard]] VisibleChange FindVisibleChange(const render::ImageRgba8& Before, const render::ImageRgba8& After) {
    u32 Left = Before.Width;
    u32 Top = Before.Height;
    u32 Right = 0;
    u32 Bottom = 0;
    VisibleChange Change;
    for (u32 Y = 0; Y < Before.Height; ++Y) {
        for (u32 X = 0; X < Before.Width; ++X) {
            const usize Pixel = (static_cast<usize>(Y) * Before.Width + X) * 4u;
            i32 Delta = 0;
            for (usize Channel = 0; Channel < 3u; ++Channel) {
                Delta = std::max(
                    Delta,
                    std::abs(
                        static_cast<i32>(Before.Pixels[Pixel + Channel]) -
                        static_cast<i32>(After.Pixels[Pixel + Channel])
                    )
                );
            }
            Change.LargestDelta = std::max(Change.LargestDelta, Delta);
            if (Delta < VisibleChannelDelta) {
                continue;
            }
            ++Change.Pixels;
            Left = std::min(Left, X);
            Top = std::min(Top, Y);
            Right = std::max(Right, X + 1u);
            Bottom = std::max(Bottom, Y + 1u);
        }
    }
    if (Change.Pixels > 0u) {
        Change.Rect = PixelRect{.X = Left, .Y = Top, .Width = Right - Left, .Height = Bottom - Top};
    }
    return Change;
}

// The changed part with some of what is around it, at least a quarter of the image a side.
[[nodiscard]] PixelRect ChooseShownPart(const VisibleChange& Change, const render::ImageRgba8& Image) {
    if (Change.Pixels == 0u) {
        return PixelRect{.Width = Image.Width, .Height = Image.Height};
    }
    const auto Widen = [](u32 Start, u32 Length, u32 Limit) {
        const u32 Shown = std::min(std::max({Length + Length / 4u, Limit / 4u, 1u}), Limit);
        const u32 Margin = (Shown - std::min(Length, Shown)) / 2u;
        const u32 First = std::min(Start - std::min(Start, Margin), Limit - Shown);
        return std::pair{First, Shown};
    };
    const auto [X, Width] = Widen(Change.Rect.X, Change.Rect.Width, Image.Width);
    const auto [Y, Height] = Widen(Change.Rect.Y, Change.Rect.Height, Image.Height);
    return PixelRect{.X = X, .Y = Y, .Width = Width, .Height = Height};
}

void CopyPart(const render::ImageRgba8& Source, const PixelRect& Part, u32 ToX, u32 ToY, render::ImageRgba8& OutSheet) {
    const std::ptrdiff_t RowBytes = static_cast<std::ptrdiff_t>(Part.Width) * 4;
    for (u32 Row = 0; Row < Part.Height; ++Row) {
        const usize From = (static_cast<usize>(Part.Y + Row) * Source.Width + Part.X) * 4u;
        const usize To = (static_cast<usize>(ToY + Row) * OutSheet.Width + ToX) * 4u;
        std::copy_n(
            Source.Pixels.begin() + static_cast<std::ptrdiff_t>(From),
            RowBytes,
            OutSheet.Pixels.begin() + static_cast<std::ptrdiff_t>(To)
        );
    }
}

struct ComparisonSheet {
    render::ImageRgba8 Image;
    bool SideBySide = false;
};

// The same part of the three images next to each other, or below each other when the part is wide.
[[nodiscard]] ComparisonSheet MakeComparisonSheet(
    const std::array<const render::ImageRgba8*, 3>& Images,
    const PixelRect& Part
) {
    constexpr u32 GapPixels = 8;
    const bool SideBySide = Part.Width <= Part.Height * 2u;
    const u32 StepX = SideBySide ? Part.Width + GapPixels : 0u;
    const u32 StepY = SideBySide ? 0u : Part.Height + GapPixels;
    ComparisonSheet Sheet{
        .Image = {.Width = Part.Width + 2u * StepX, .Height = Part.Height + 2u * StepY},
        .SideBySide = SideBySide,
    };
    Sheet.Image.Pixels.resize(static_cast<usize>(Sheet.Image.Width) * Sheet.Image.Height * 4u, 255u);
    for (u32 Index = 0; Index < Images.size(); ++Index) {
        CopyPart(*Images[Index], Part, Index * StepX, Index * StepY, Sheet.Image);
    }
    return Sheet;
}

[[nodiscard]] core::Json ToJson(const PixelRect& Rect) {
    return core::Json{{"x", Rect.X}, {"y", Rect.Y}, {"width", Rect.Width}, {"height", Rect.Height}};
}

struct CaptureCompareParams {
    std::string Before;
    std::string After;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureCompareParams>()
                                                           .Field("Before", &CaptureCompareParams::Before)
                                                           .Required()
                                                           .Describe("A render_capture PNG from before the edit")
                                                           .Field("After", &CaptureCompareParams::After)
                                                           .Required()
                                                           .Describe("A render_capture PNG from after it")
                                                           .Field("Path", &CaptureCompareParams::Path)
                                                           .Required()
                                                           .Describe("PNG to write, e.g. 'capture/<name>.png'")
                                                           .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleCaptureCompare(EditorCommandRegistry& Commands, const CaptureCompareParams& Params) {
    struct Capture {
        std::string PhysicalPath;
        core::Json Metadata;
        render::ImageRgba8 Image;
    };
    const auto Load = [&Commands](const std::string& Path) -> core::Result<Capture> {
        core::Result<std::string> Physical = ResolveAgentReadPath(Commands.GetRuntime(), Path);
        if (!Physical) {
            return core::Fail(std::move(Physical).error());
        }
        core::Result<core::Json> Metadata = ReadCaptureMetadata(Commands.GetRuntime(), Path);
        if (!Metadata) {
            return core::Fail(std::move(Metadata).error());
        }
        core::Result<render::ImageRgba8> Image = render::LoadPng(*Physical);
        if (!Image) {
            return core::Fail(std::move(Image).error().WithContext(Path));
        }
        return Capture{
            .PhysicalPath = *std::move(Physical),
            .Metadata = *std::move(Metadata),
            .Image = *std::move(Image),
        };
    };
    const core::Result<Capture> Before = Load(Params.Before);
    if (!Before) {
        return core::Fail(Before.error());
    }
    const core::Result<Capture> After = Load(Params.After);
    if (!After) {
        return core::Fail(After.error());
    }
    const core::Result<std::string> OutputPath = ResolveAgentCapturePngPath(Commands.GetRuntime(), Params.Path);
    if (!OutputPath) {
        return core::Fail(OutputPath.error());
    }
    if (*OutputPath == Before->PhysicalPath || *OutputPath == After->PhysicalPath) {
        return core::Fail(core::ErrorCode::Refused, "path would overwrite one of the two captures");
    }

    const std::vector<std::string> Unlike =
        FindUnlikeConditions(Before->Metadata, After->Metadata, Before->Image, After->Image);
    if (!Unlike.empty()) {
        std::string Message =
            "the two captures were not taken under the same conditions, so their difference would "
            "not show the edit alone. Capture 'after' again with these the same (before vs after):";
        for (const std::string& Line : Unlike) {
            Message += "\n- " + Line;
        }
        return core::Fail(core::ErrorCode::Refused, std::move(Message));
    }

    render::ImageRgba8 Difference{};
    const render::ImageDiffResult Measured =
        render::CompareGoldenImage(After->Image, Before->Image, render::GoldenDiffThresholds{}, &Difference);
    const VisibleChange Change = FindVisibleChange(Before->Image, After->Image);
    const PixelRect Shown = ChooseShownPart(Change, Before->Image);

    const ComparisonSheet Sheet = MakeComparisonSheet({&Before->Image, &After->Image, &Difference}, Shown);
    if (core::Result<void> Saved = render::SavePng(*OutputPath, Sheet.Image); !Saved) {
        return core::Fail(std::move(Saved).error());
    }

    core::Json Response{
        {"path", *OutputPath},
        {"width", Sheet.Image.Width},
        {"height", Sheet.Image.Height},
        {"order",
         Sheet.SideBySide ? "left to right: before, after, difference" : "top to bottom: before, after, difference"},
        {"shown_part", ToJson(Shown)},
        {"changed_pixel_ratio",
         static_cast<f64>(Change.Pixels) / (static_cast<f64>(Before->Image.Width) * Before->Image.Height)},
        {"largest_channel_difference", Change.LargestDelta},
        {"rmse", Measured.Rmse},
        {"ssim", Measured.Ssim},
        {"changed_settings", ListChangedSettings(Before->Metadata, After->Metadata)},
    };
    if (Change.LargestDelta == 0) {
        Response["warning"] =
            "no visible change: the edit did not reach this picture (not applied, hidden or out of "
            "view)";
    } else if (Change.Pixels == 0u) {
        Response["warning"] = std::format(
            "no visible change: the pictures differ by at most {} of 255 a channel, which two captures of one moment "
            "can too; make the edit stronger to see whether it is the cause",
            Change.LargestDelta
        );
    }
    return Response;
}

}  // namespace

std::vector<EditorCommand> ListCaptureCompareCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleCaptureCompare>(
            "capture_compare",
            "See what an edit changed: writes one PNG with the changed part of two render_capture PNGs, before, after "
            "and difference (4x, red = changed). Refuses captures that differ in more than the edit (scene, game "
            "time, camera, image size, visualization mode) and says how to take 'after' again. To judge an edit, look "
            "at the PNG; the numbers only say how much changed, not whether it is better"
        ),
    };
}

}  // namespace plana::agent
