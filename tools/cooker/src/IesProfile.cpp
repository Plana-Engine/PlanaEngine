#include "plana/cooker/IesProfile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <string>

namespace plana::cooker {

namespace {

constexpr u32 BakedVerticalTexels = 128;
constexpr u32 BakedHorizontalTexels = 64;
constexpr f32 PhotometricTypeC = 1.0f;

bool IsNumberSeparator(char Character) {
    return Character == ' ' || Character == '\t' || Character == '\r' || Character == '\n' || Character == ',';
}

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
        if (Parsed.ec != std::errc{} || !std::isfinite(Value)) {
            return std::nullopt;
        }
        Offset += static_cast<usize>(Parsed.ptr - Begin);
        return Value;
    }

    // How many numbers a list holds; nothing when the text is too short to hold that many.
    [[nodiscard]] std::optional<usize> ToCount(f32 Value) const {
        if (!(Value >= 0.0f && Value <= static_cast<f32>(Text.size()))) {
            return std::nullopt;
        }
        return static_cast<usize>(Value);
    }

    bool ReadInto(std::vector<f32>& Out, usize Count) {
        Out.clear();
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

f32 FoldHorizontalAngle(const IesProfile& Profile, f32 HorizontalDeg) {
    const f32 Last = Profile.HorizontalAnglesDeg.back();
    f32 Angle = HorizontalDeg - 360.0f * std::floor(HorizontalDeg / 360.0f);
    if (Last <= 90.0f) {
        Angle = std::fmod(Angle, 180.0f);
        return Angle > 90.0f ? 180.0f - Angle : Angle;
    }
    if (Profile.HorizontalAnglesDeg.front() == 90.0f && Last == 270.0f) {
        if (Angle < 90.0f) {
            return 180.0f - Angle;
        }
        return Angle > 270.0f ? 540.0f - Angle : Angle;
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

// Reads the lamp tilt block that TILT=INCLUDE puts before the header; the bake does not use it.
[[nodiscard]] core::Result<void> SkipTilt(std::string_view Tilt, NumberReader& Numbers) {
    if (Tilt == "NONE") {
        return {};
    }
    if (Tilt != "INCLUDE") {
        return core::Fail(IesError(std::format("TILT={} names a separate tilt file, which is not read", Tilt)));
    }
    const std::optional<f32> Geometry = Numbers.Next();
    const std::optional<f32> Listed = Numbers.Next();
    const std::optional<usize> PairCount = Listed ? Numbers.ToCount(*Listed) : std::nullopt;
    std::vector<f32> Pairs;
    if (!Geometry || !PairCount || !Numbers.ReadInto(Pairs, *PairCount * 2)) {
        return core::Fail(IesError("TILT=INCLUDE data is cut short"));
    }
    return {};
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
    if (core::Result<void> Skipped = SkipTilt(Tilt, Numbers); !Skipped) {
        return core::Fail(std::move(Skipped).error());
    }

    std::vector<f32> Header;
    if (!Numbers.ReadInto(Header, 13)) {
        return core::Fail(IesError("the header numbers after TILT are cut short"));
    }
    const f32 CandelaMultiplier = Header[2];
    const f32 PhotometricType = Header[5];
    if (PhotometricType != PhotometricTypeC) {
        return core::Fail(
            IesError(std::format("photometric type {} is not supported (only type C, 1)", PhotometricType))
        );
    }
    const std::optional<usize> Vertical = Numbers.ToCount(Header[3]);
    const std::optional<usize> Horizontal = Numbers.ToCount(Header[4]);
    if (!Vertical || !Horizontal || *Vertical < 2 || *Horizontal < 1) {
        return core::Fail(IesError(
            std::format(
                "{} vertical and {} horizontal angles; needs at least 2 and 1, and all of them in the file",
                Header[3],
                Header[4]
            )
        ));
    }

    IesProfile Profile{};
    if (!Numbers.ReadInto(Profile.VerticalAnglesDeg, *Vertical) ||
        !Numbers.ReadInto(Profile.HorizontalAnglesDeg, *Horizontal) ||
        !Numbers.ReadInto(Profile.Candela, *Vertical * *Horizontal)) {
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
