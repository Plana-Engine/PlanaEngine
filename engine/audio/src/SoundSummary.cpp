#include "plana/audio/SoundSummary.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace plana::audio {

namespace {

constexpr f64 FloorDb = -120.0;
constexpr f64 LevelStepSec = 0.25;
constexpr f64 LowLimitHz = 250.0;
constexpr f64 HighLimitHz = 4000.0;

[[nodiscard]] f64 ToDecibels(f64 Amplitude) {
    return Amplitude > 0.0 ? std::max(FloorDb, 20.0 * std::log10(Amplitude)) : FloorDb;
}

struct StereoEnergy {
    f64 Left = 0.0;
    f64 Right = 0.0;

    void Add(f64 LeftSample, f64 RightSample) {
        Left += LeftSample * LeftSample;
        Right += RightSample * RightSample;
    }
    [[nodiscard]] f64 GetTotal() const {
        return Left + Right;
    }
    [[nodiscard]] f64 GetLoudnessDb(usize Frames) const {
        return Frames > 0u ? ToDecibels(std::sqrt(GetTotal() / (2.0 * static_cast<f64>(Frames)))) : FloorDb;
    }
    [[nodiscard]] f64 GetBalance() const {
        return GetTotal() > 0.0 ? (Right - Left) / GetTotal() : 0.0;
    }
};

// Two one-pole low passes in a row, 12 dB per octave.
class LowPass final {
public:
    LowPass(f64 CutoffHz, u32 SampleRate)
        : Blend(1.0 - std::exp(-2.0 * std::numbers::pi * CutoffHz / static_cast<f64>(SampleRate))) {}

    [[nodiscard]] f64 Filter(f64 Sample) {
        First += Blend * (Sample - First);
        Second += Blend * (First - Second);
        return Second;
    }

private:
    f64 Blend;
    f64 First = 0.0;
    f64 Second = 0.0;
};

void MeasureBands(std::span<const f32> StereoSamples, u32 SampleRate, SoundSummary& Summary) {
    LowPass BelowLow(LowLimitHz, SampleRate);
    LowPass BelowHigh(HighLimitHz, SampleRate);
    f64 Low = 0.0;
    f64 Middle = 0.0;
    f64 High = 0.0;
    for (usize Index = 0; Index + 1u < StereoSamples.size(); Index += 2u) {
        const f64 Mono = 0.5 * (static_cast<f64>(StereoSamples[Index]) + static_cast<f64>(StereoSamples[Index + 1u]));
        const f64 LowPart = BelowLow.Filter(Mono);
        const f64 LowAndMiddle = BelowHigh.Filter(Mono);
        Low += LowPart * LowPart;
        Middle += (LowAndMiddle - LowPart) * (LowAndMiddle - LowPart);
        High += (Mono - LowAndMiddle) * (Mono - LowAndMiddle);
    }
    if (const f64 Total = Low + Middle + High; Total > 0.0) {
        Summary.LowShare = Low / Total;
        Summary.MiddleShare = Middle / Total;
        Summary.HighShare = High / Total;
    }
}

}  // namespace

SoundSummary SummarizeSound(std::span<const f32> StereoSamples, u32 SampleRate) {
    SoundSummary Summary{.PeakDb = FloorDb, .LoudnessDb = FloorDb};
    const usize Frames = StereoSamples.size() / 2u;
    if (Frames == 0u || SampleRate == 0u) {
        return Summary;
    }
    const usize StepFrames = std::max<usize>(1u, static_cast<usize>(LevelStepSec * SampleRate));
    StereoEnergy All;
    f64 Peak = 0.0;
    for (usize Start = 0; Start < Frames; Start += StepFrames) {
        const usize End = std::min(Frames, Start + StepFrames);
        StereoEnergy Step;
        for (usize Frame = Start; Frame < End; ++Frame) {
            const f64 Left = StereoSamples[Frame * 2u];
            const f64 Right = StereoSamples[(Frame * 2u) + 1u];
            Step.Add(Left, Right);
            Peak = std::max({Peak, std::abs(Left), std::abs(Right)});
            Summary.ClippedSamples += (std::abs(Left) > 1.0 ? 1u : 0u) + (std::abs(Right) > 1.0 ? 1u : 0u);
        }
        All.Left += Step.Left;
        All.Right += Step.Right;
        const f64 LoudnessDb = Step.GetLoudnessDb(End - Start);
        if (LoudnessDb <= SilenceDb) {
            Summary.SilentSec += static_cast<f64>(End - Start) / SampleRate;
        }
        Summary.Levels.push_back({
            .StartSec = static_cast<f64>(Start) / SampleRate,
            .LoudnessDb = LoudnessDb,
            .Balance = Step.GetBalance(),
        });
    }
    Summary.PeakDb = ToDecibels(Peak);
    Summary.LoudnessDb = All.GetLoudnessDb(Frames);
    Summary.Balance = All.GetBalance();
    MeasureBands(StereoSamples, SampleRate, Summary);
    return Summary;
}

core::Json SoundSummary::ToJson() const {
    const auto Rounded = [](f64 Value, f64 Steps) {
        return std::round(Value * Steps) / Steps;
    };
    core::Json LevelsJson = core::Json::MakeArray();
    for (const SoundLevel& Level : Levels) {
        LevelsJson.PushBack({
            {"start_sec", Level.StartSec},
            {"loudness_db", Rounded(Level.LoudnessDb, 10.0)},
            {"balance", Rounded(Level.Balance, 100.0)},
        });
    }
    return core::Json{
        {"peak_db", Rounded(PeakDb, 10.0)},
        {"loudness_db", Rounded(LoudnessDb, 10.0)},
        {"balance", Rounded(Balance, 100.0)},
        {"clipped_samples", ClippedSamples},
        {"silent_sec", Rounded(SilentSec, 100.0)},
        {"low_share", Rounded(LowShare, 100.0)},
        {"middle_share", Rounded(MiddleShare, 100.0)},
        {"high_share", Rounded(HighShare, 100.0)},
        {"levels", std::move(LevelsJson)},
    };
}

}  // namespace plana::audio
