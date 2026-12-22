#pragma once

#include <vector>

#include "plana/core/Types.h"

namespace plana::audio {

class Reverb {
public:
    Reverb(u32 InSampleRate, u32 InChannels);

    void SetParams(f32 DecaySec, f32 WetGain);
    [[nodiscard]] f32 GetDecaySec() const noexcept {
        return DecaySec;
    }
    [[nodiscard]] f32 GetWetGain() const noexcept {
        return WetGain;
    }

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
