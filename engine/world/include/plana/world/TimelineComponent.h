#pragma once

// Timeline playback. One entity carries a TimelineComponent that plays cooked animation clips (VMD motions
// baked by tools/cooker) on bound entities against the audio clock: the performer's skeleton and morphs, the camera
// (CameraOrbit channel), and the sun (DirectionalLight.* entity fields), with an optional music track. The
// `runtime.timeline` system (before anim.prepare) computes the time every tick from world::AudioClock frames since
// playback started, never by adding up tick durations. There is no sequencer UI: timelines are scene data.

#include <string>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

struct TimelineComponent {
    // Motion clip (bones, morphs, IK keys) for the performer, plus camera / light channels when CameraClipPath is
    // empty (MMD scenes often ship the camera as a separate .vmd).
    core::AnimationClipPath ClipPath;
    core::AnimationClipPath CameraClipPath;
    core::SoundPath AudioPath;
    f32 AudioOffsetSec = 0.0f;

    EntityRef Performer{};
    EntityRef Camera{};
    EntityRef Light{};

    bool Playing = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TimelineRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = TimelineComponent;

    f32 TimeSec = 0.0f;
    f32 DurationSec = 0.0f;
    bool AtEnd = false;
    f64 AnchorTimeSec = 0.0;
    u64 AnchorClockFrames = 0;
    bool Anchored = false;
    u32 CutCount = 0;
    u32 SeekCount = 0;
    bool ClipReady = false;
    bool AudioReady = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TimelineSeekRequest {
    EntityRef Target{};
    f32 TimeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
