#include "plana/cooker/IesProfile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <string>

namespace plana::cooker {

namespace {

constexpr u32 BakedVerticalTexels = 128;
constexpr u32 BakedHorizontalTexels = 64;
// Photometric type 1 in the file: vertical angles from the fixture's aim axis, horizontal angles around it.
constexpr i32 PhotometricTypeC = 1;

bool IsNumberSeparator(char Character) {
    return Character == ' ' || Character == '\t' || Character == '\r' || Character == '\n' || Character == ',';
}

// The numbers after the TILT line, read one at a time.
class NumberReader final {
public:
    explicit NumberReader(std::string_view InText)
        : Text(InText) {}

    std::optional<f32> Next() {
        while (Offset < Text.size() && IsNumberSeparator(Text[Offset])) {
            ++Offset;
        }
        if (Offset >= Text.size()) {
            return std::nullopt;
        }
        f32 Value = 0.0f;
        const char* Begin = Text.data() + Offset;
        const char* End = Text.data() + Text.size();
        const std::from_chars_result Parsed = std::from_chars(Begin, End, Value);
        if (Parsed.ec != std::errc{}) {
            return std::nullopt;
        }
        Offset += static_cast<usize>(Parsed.ptr - Begin);
        return Value;
    }

    bool ReadInto(std::vector<f32>& Out, usize Count) {
        Out.clear();
        Out.reserve(Count);
        for (usize Index = 0; Index < Count; ++Index) {
            const std::optional<f32> Value = Next();
            if (!Value) {
                return false;
            }
            Out.push_back(*Value);
        }
        return true;
    }

private:
    std::string_view Text;
    usize Offset = 0;
};

core::Error IesError(std::string Message) {
    return core::Error{.Code = core::ErrorCode::InvalidData, .Message = "IES profile: " + std::move(Message)};
}

// Index of the last angle at or below Value and the blend toward the next one; Angles is ascending.
std::pair<usize, f32> FindAngleSpan(const std::vector<f32>& Angles, f32 Value) {
    if (Angles.size() == 1 || Value <= Angles.front()) {
        return {0, 0.0f};
    }
    if (Value >= Angles.back()) {
        return {Angles.size() - 1, 0.0f};
    }
    const auto Upper = std::ranges::upper_bound(Angles, Value);
    const usize Index = static_cast<usize>(Upper - Angles.begin()) - 1;
    const f32 Span = Angles[Index + 1] - Angles[Index];
    return {Index, Span > 0.0f ? (Value - Angles[Index]) / Span : 0.0f};
}

// Folds a horizontal angle in 0..360 onto the part of the circle the file lists: one angle (same all around),
// 0..90 (mirrored in both planes), 0..180 (mirrored across 0-180) or the whole circle.
f32 FoldHorizontalAngle(const IesProfile& Profile, f32 HorizontalDeg) {
    const f32 Last = Profile.HorizontalAnglesDeg.back();
    f32 Angle = HorizontalDeg - 360.0f * std::floor(HorizontalDeg / 360.0f);
    if (Last <= 90.0f) {
        Angle = std::fmod(Angle, 180.0f);
        return Angle > 90.0f ? 180.0f - Angle : Angle;
    }
    if (Last <= 180.0f) {
        return Angle > 180.0f ? 360.0f - Angle : Angle;
    }
    return Angle;
}

f32 SampleVerticalColumn(const IesProfile& Profile, usize Horizontal, usize Vertical, f32 Blend) {
    const usize Count = Profile.VerticalAnglesDeg.size();
    const f32 Low = Profile.Candela[Horizontal * Count + Vertical];
    const f32 High = Profile.Candela[Horizontal * Count + std::min(Vertical + 1, Count - 1)];
    return Low + (High - Low) * Blend;
}

}  // namespace

core::Result<IesProfile> ParseIesProfile(std::string_view Text) {
    const usize TiltAt = Text.find("TILT=");
    if (TiltAt == std::string_view::npos) {
        return core::Fail(IesError("no TILT= line"));
    }
    const usize TiltLineEnd = Text.find('\n', TiltAt);
    if (TiltLineEnd == std::string_view::npos) {
        return core::Fail(IesError("nothing after the TILT= line"));
    }
    std::string_view Tilt = Text.substr(TiltAt + 5, TiltLineEnd - TiltAt - 5);
    while (!Tilt.empty() && (Tilt.back() == '\r' || Tilt.back() == ' ')) {
        Tilt.remove_suffix(1);
    }
    NumberReader Numbers{Text.substr(TiltLineEnd + 1)};
    std::vector<f32> Values;
    if (Tilt == "INCLUDE") {
        // Lamp-to-luminaire geometry, pair count, tilt angles, multipliers: lamp tilt is not modeled.
        const std::optional<f32> Geometry = Numbers.Next();
        const std::optional<f32> PairCount = Numbers.Next();
        if (!Geometry || !PairCount || *PairCount < 0.0f ||
            !Numbers.ReadInto(Values, static_cast<usize>(*PairCount) * 2)) {
            return core::Fail(IesError("TILT=INCLUDE data is cut short"));
        }
    } else if (Tilt != "NONE") {
        return core::Fail(IesError("TILT=" + std::string(Tilt) + " names a separate tilt file, which is not read"));
    }

    // Lamp count, lumens per lamp, candela multiplier, vertical and horizontal angle counts, photometric type, unit
    // type, width, length, height, ballast factor, a reserved factor and input watts.
    if (!Numbers.ReadInto(Values, 13)) {
        return core::Fail(IesError("the header numbers after TILT are cut short"));
    }
    const f32 CandelaMultiplier = Values[2];
    const i32 VerticalCount = static_cast<i32>(Values[3]);
    const i32 HorizontalCount = static_cast<i32>(Values[4]);
    const i32 PhotometricType = static_cast<i32>(Values[5]);
    if (PhotometricType != PhotometricTypeC) {
        return core::Fail(
            IesError("photometric type " + std::to_string(PhotometricType) + " is not supported (only type C, 1)")
        );
    }
    if (VerticalCount < 2 || HorizontalCount < 1) {
        return core::Fail(IesError("needs at least 2 vertical angles and 1 horizontal angle"));
    }

    IesProfile Profile{};
    const auto Vertical = static_cast<usize>(VerticalCount);
    const auto Horizontal = static_cast<usize>(HorizontalCount);
    if (!Numbers.ReadInto(Profile.VerticalAnglesDeg, Vertical) ||
        !Numbers.ReadInto(Profile.HorizontalAnglesDeg, Horizontal) ||
        !Numbers.ReadInto(Profile.Candela, Vertical * Horizontal)) {
        return core::Fail(IesError("the angle or candela lists are cut short"));
    }
    if (!std::ranges::is_sorted(Profile.VerticalAnglesDeg) || !std::ranges::is_sorted(Profile.HorizontalAnglesDeg)) {
        return core::Fail(IesError("angles must be listed in ascending order"));
    }
    for (f32& Candela : Profile.Candela) {
        Candela = std::max(Candela * CandelaMultiplier, 0.0f);
    }
    if (std::ranges::max(Profile.Candela) <= 0.0f) {
        return core::Fail(IesError("every candela value is zero"));
    }
    return Profile;
}

f32 SampleIesProfile(const IesProfile& Profile, f32 VerticalDeg, f32 HorizontalDeg) {
    if (VerticalDeg < Profile.VerticalAnglesDeg.front() || VerticalDeg > Profile.VerticalAnglesDeg.back()) {
        return 0.0f;
    }
    const auto [Vertical, VerticalBlend] = FindAngleSpan(Profile.VerticalAnglesDeg, VerticalDeg);
    const auto [Horizontal, HorizontalBlend] =
        FindAngleSpan(Profile.HorizontalAnglesDeg, FoldHorizontalAngle(Profile, HorizontalDeg));
    const usize NextHorizontal = std::min(Horizontal + 1, Profile.HorizontalAnglesDeg.size() - 1);
    const f32 Low = SampleVerticalColumn(Profile, Horizontal, Vertical, VerticalBlend);
    const f32 High = SampleVerticalColumn(Profile, NextHorizontal, Vertical, VerticalBlend);
    return Low + (High - Low) * HorizontalBlend;
}

DecodedImageRgba BakeIesProfileImage(const IesProfile& Profile) {
    DecodedImageRgba Image{};
    Image.Width = BakedVerticalTexels;
    Image.Height = Profile.HorizontalAnglesDeg.size() == 1 ? 1 : BakedHorizontalTexels;
    Image.IsHdrFloat = true;
    Image.PixelsRgba32F.resize(static_cast<usize>(Image.Width) * Image.Height * 4);
    const f32 Peak = std::ranges::max(Profile.Candela);
    for (u32 Row = 0; Row < Image.Height; ++Row) {
        const f32 HorizontalDeg = (static_cast<f32>(Row) + 0.5f) * 360.0f / static_cast<f32>(Image.Height);
        for (u32 Column = 0; Column < Image.Width; ++Column) {
            const f32 VerticalDeg = (static_cast<f32>(Column) + 0.5f) * 180.0f / static_cast<f32>(Image.Width);
            const f32 Value = SampleIesProfile(Profile, VerticalDeg, HorizontalDeg) / Peak;
            const usize Texel = (static_cast<usize>(Row) * Image.Width + Column) * 4;
            Image.PixelsRgba32F[Texel + 0] = Value;
            Image.PixelsRgba32F[Texel + 1] = Value;
            Image.PixelsRgba32F[Texel + 2] = Value;
            Image.PixelsRgba32F[Texel + 3] = 1.0f;
        }
    }
    return Image;
}

}  // namespace plana::cooker
