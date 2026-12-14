#pragma once

#include <vector>

#include "plana/core/Types.h"

namespace plana::audio {

// A small Schroeder reverb (the comb and all-pass layout of Freeverb, four combs and two all-passes per channel): the
// room tail AudioEngine adds to the effects bus. Runs on the mixing thread; set its parameters between mixes.
class Reverb {
public:
    Reverb(u32 InSampleRate, u32 InChannels);

    // DecaySec: how long the tail takes to fall by 60 dB. WetGain: how loud the tail plays next to the dry sound.
    void SetParams(f32 DecaySec, f32 WetGain);
    [[nodiscard]] f32 GetDecaySec() const noexcept {
        return DecaySec;
    }
    [[nodiscard]] f32 GetWetGain() const noexcept {
        return WetGain;
    }

    // Out = In + the tail, interleaved frames of the channel count it was made with. In and Out may be the same; a null
    // In is silence (the tail still rings out).
    void Process(const f32* In, f32* Out, u32 FrameCount);

private:
    struct Comb {
        std::vector<f32> Buffer;
        usize Index = 0;
        f32 Feedback = 0.0f;
        f32 Filtered = 0.0f;
    };
    struct AllPass {
        std::vector<f32> Buffer;
        usize Index = 0;
    };
    struct Channel {
        std::vector<Comb> Combs;
        std::vector<AllPass> AllPasses;
    };

    void UpdateFeedback();

    u32 SampleRate = 48000;
    u32 Channels = 2;
    f32 DecaySec = 1.0f;
    f32 WetGain = 0.0f;
    std::vector<Channel> ChannelStates;
};

}  // namespace plana::audio
