#include "HeadphoneFilters.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

#include "plana/core/ByteIo.h"

namespace plana::audio {

namespace {

struct FileHeader {
    std::array<char, 4> Magic{};
    u32 SampleRate = 0;
    u32 TapCount = 0;
    u32 ElevationCount = 0;
    u32 AzimuthCount = 0;
};

constexpr std::array<char, 4> FileMagic{'P', 'H', 'P', 'F'};
constexpr f32 DelayUnit = 1.0f / 256.0f;
constexpr f32 TapUnit = 1.0f / 8192.0f;
// A filter in the file: its delay, then its taps.
constexpr usize ValuesPerFilter = 1u + EarFilter::TapCount;

void AddScaled(EarFilter& Sum, const EarFilter& Filter, f32 Weight) {
    Sum.DelayFrames += Filter.DelayFrames * Weight;
    for (usize Tap = 0; Tap < EarFilter::TapCount; ++Tap) {
        Sum.Taps[Tap] += Filter.Taps[Tap] * Weight;
    }
}

}  // namespace

core::Result<HeadphoneFilters> HeadphoneFilters::Parse(std::span<const u8> Bytes, u32 SampleRate) {
    const std::optional<FileHeader> Header = core::ReadPod<FileHeader>(Bytes);
    if (!Header || Header->Magic != FileMagic || Header->TapCount != EarFilter::TapCount ||
        Header->ElevationCount < 2u || Header->AzimuthCount == 0u) {
        return core::Fail(core::ErrorCode::InvalidData, "not a headphone filter file of this engine version");
    }
    if (Header->SampleRate != SampleRate) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("headphone filters are for {} Hz, the mixer runs at {} Hz", Header->SampleRate, SampleRate)
        );
    }
    const u64 FilterCount = u64{Header->ElevationCount} * Header->AzimuthCount;
    std::vector<i16> Values;
    if (!core::ReadPodArray(Bytes.subspan(sizeof(FileHeader)), Values) ||
        Values.size() != FilterCount * ValuesPerFilter) {
        return core::Fail(core::ErrorCode::InvalidData, "headphone filter file is cut short or too long");
    }
    HeadphoneFilters Parsed;
    Parsed.ElevationCount = Header->ElevationCount;
    Parsed.AzimuthCount = Header->AzimuthCount;
    Parsed.Filters.resize(static_cast<usize>(FilterCount));
    for (usize Index = 0; Index < Parsed.Filters.size(); ++Index) {
        const std::span<const i16> Source = std::span(Values).subspan(Index * ValuesPerFilter, ValuesPerFilter);
        EarFilter& Filter = Parsed.Filters[Index];
        Filter.DelayFrames = static_cast<f32>(Source[0]) * DelayUnit;
        if (Filter.DelayFrames < 0.0f || Filter.DelayFrames > MaxDelayFrames) {
            return core::Fail(core::ErrorCode::InvalidData, "headphone filter file has a delay out of range");
        }
        std::ranges::transform(Source.subspan(1), Filter.Taps.begin(), [](i16 Value) {
            return static_cast<f32>(Value) * TapUnit;
        });
    }
    return Parsed;
}

EarHrtfFilters HeadphoneFilters::At(const core::Vec3& Direction) const {
    const f32 Length = std::min(glm::length(Direction), 1.0f);
    EarHrtfFilters Ears{};
    Ears.Left.Taps[0] = 1.0f - Length;
    Ears.Right.Taps[0] = 1.0f - Length;
    if (Length > 0.0f) {
        const f32 ElevationDeg = glm::degrees(std::atan2(Direction.y, std::hypot(Direction.x, Direction.z)));
        const f32 AzimuthDeg = glm::degrees(std::atan2(-Direction.x, -Direction.z));
        AddScaled(Ears.Left, LeftEarAt(AzimuthDeg, ElevationDeg), Length);
        AddScaled(Ears.Right, LeftEarAt(-AzimuthDeg, ElevationDeg), Length);
    }
    return Ears;
}

EarFilter HeadphoneFilters::LeftEarAt(f32 AzimuthDeg, f32 ElevationDeg) const {
    const f32 Row = (ElevationDeg + 90.0f) / 180.0f * static_cast<f32>(ElevationCount - 1u);
    const f32 Column = (AzimuthDeg + 360.0f) / 360.0f * static_cast<f32>(AzimuthCount);
    const u32 LowRow = std::min(static_cast<u32>(Row), ElevationCount - 2u);
    const u32 LowColumn = static_cast<u32>(Column);
    const f32 RowBlend = Row - static_cast<f32>(LowRow);
    const f32 ColumnBlend = Column - static_cast<f32>(LowColumn);
    const auto FilterAt = [&](u32 AtRow, u32 AtColumn) -> const EarFilter& {
        return Filters[(usize{AtRow} * AzimuthCount) + (AtColumn % AzimuthCount)];
    };
    EarFilter Blended{};
    AddScaled(Blended, FilterAt(LowRow, LowColumn), (1.0f - RowBlend) * (1.0f - ColumnBlend));
    AddScaled(Blended, FilterAt(LowRow, LowColumn + 1u), (1.0f - RowBlend) * ColumnBlend);
    AddScaled(Blended, FilterAt(LowRow + 1u, LowColumn), RowBlend * (1.0f - ColumnBlend));
    AddScaled(Blended, FilterAt(LowRow + 1u, LowColumn + 1u), RowBlend * ColumnBlend);
    return Blended;
}

}  // namespace plana::audio
