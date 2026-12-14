#include "Reverb.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace plana::audio {

namespace {

// Freeverb's delay lengths in samples at 44.1 kHz; each channel past the first adds a small spread so the channels
// do not ring together.
constexpr std::array<u32, 4> CombTuning = {1116u, 1188u, 1277u, 1356u};
constexpr std::array<u32, 2> AllPassTuning = {556u, 441u};
constexpr u32 ChannelSpread = 23u;
constexpr f32 TuningRateHz = 44100.0f;
// How much each comb's loop takes off the highs (a darker tail, as in a real room).
constexpr f32 Damping = 0.3f;
constexpr f32 AllPassFeedback = 0.5f;
// Scales the input so four combs in parallel do not build up past the dry level.
constexpr f32 InputGain = 0.03f;

usize ScaledLength(u32 Samples, u32 SampleRate) {
    return std::max<usize>(
        1u,
        static_cast<usize>(std::lround(static_cast<f32>(Samples) * static_cast<f32>(SampleRate) / TuningRateHz))
    );
}

}  // namespace

Reverb::Reverb(u32 InSampleRate, u32 InChannels)
    : SampleRate(InSampleRate)
    , Channels(InChannels) {
    ChannelStates.resize(Channels);
    for (u32 ChannelIndex = 0; ChannelIndex < Channels; ++ChannelIndex) {
        Channel& State = ChannelStates[ChannelIndex];
        const u32 Spread = ChannelIndex * ChannelSpread;
        for (const u32 Tuning : CombTuning) {
            State.Combs.push_back(Comb{.Buffer = std::vector<f32>(ScaledLength(Tuning + Spread, SampleRate), 0.0f)});
        }
        for (const u32 Tuning : AllPassTuning) {
            State.AllPasses.push_back(
                AllPass{.Buffer = std::vector<f32>(ScaledLength(Tuning + Spread, SampleRate), 0.0f)}
            );
        }
    }
    UpdateFeedback();
}

void Reverb::SetParams(f32 InDecaySec, f32 InWetGain) {
    DecaySec = std::max(InDecaySec, 0.05f);
    WetGain = std::max(InWetGain, 0.0f);
    UpdateFeedback();
}

void Reverb::UpdateFeedback() {
    // A loop of D seconds falls 60 dB in DecaySec when each pass keeps 10^(-3 D / DecaySec).
    for (Channel& State : ChannelStates) {
        for (Comb& Loop : State.Combs) {
            const f32 LoopSec = static_cast<f32>(Loop.Buffer.size()) / static_cast<f32>(SampleRate);
            Loop.Feedback = std::pow(10.0f, -3.0f * LoopSec / DecaySec);
        }
    }
}

void Reverb::Process(const f32* In, f32* Out, u32 FrameCount) {
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        for (u32 ChannelIndex = 0; ChannelIndex < Channels; ++ChannelIndex) {
            const usize Sample = (usize{Frame} * Channels) + ChannelIndex;
            const f32 Dry = In != nullptr ? In[Sample] : 0.0f;
            Channel& State = ChannelStates[ChannelIndex];
            f32 Tail = 0.0f;
            for (Comb& Loop : State.Combs) {
                const f32 Delayed = Loop.Buffer[Loop.Index];
                Loop.Filtered = (Delayed * (1.0f - Damping)) + (Loop.Filtered * Damping);
                Loop.Buffer[Loop.Index] = (Dry * InputGain) + (Loop.Filtered * Loop.Feedback);
                Loop.Index = (Loop.Index + 1u) % Loop.Buffer.size();
                Tail += Delayed;
            }
            for (AllPass& Pass : State.AllPasses) {
                const f32 Delayed = Pass.Buffer[Pass.Index];
                Pass.Buffer[Pass.Index] = Tail + (Delayed * AllPassFeedback);
                Pass.Index = (Pass.Index + 1u) % Pass.Buffer.size();
                Tail = Delayed - Tail;
            }
            Out[Sample] = Dry + (WetGain * Tail);
        }
    }
}

}  // namespace plana::audio
