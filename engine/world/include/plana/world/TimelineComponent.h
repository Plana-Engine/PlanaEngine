#pragma once

// Timeline playback. One entity carries a TimelineComponent that plays cooked animation clips (VMD motions
// baked by tools/cooker) on bound entities against the audio clock: the performer's skeleton and morphs, the camera
// (CameraOrbit channel), and the sun (DirectionalLight.* entity fields), with an optional music track. The
// `runtime.timeline` system (before anim.prepare) computes the time every tick from world::AudioClock frames since
// playback started, never by adding up tick durations. There is no sequencer UI: timelines are scene data.

#include <string>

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
    std::string ClipPath;
    std::string CameraClipPath;
    // Music: a cooked .paudio by its manifest key ("engine://music/<name>") or a file path (.paudio, WAV, FLAC, MP3);
    // empty = silent timeline that still runs on the audio clock.
    std::string AudioPath;
    // Audio time that maps to timeline time 0 (positive = the music starts before the motion; negative = the music
    // starts that many seconds after the motion, sample-exact).
    f32 AudioOffsetSec = 0.0f;

    // Entity with the Animator / SkinnedMesh the clip's joint channels drive (played as a clip player, clock-driven
    // time).
    EntityRef Performer{};
    // Entity with Transform + Camera the CameraOrbit channel drives (position, rotation, FOV).
    EntityRef Camera{};
    // Entity with a DirectionalLight the DirectionalLight.* field channels drive.
    EntityRef Light{};

    // Playing advances with the audio clock, paused holds the current time. Playback holds at DurationSec by itself
    // (TimelineRuntimeComponent::AtEnd; seek to play again with a TimelineSeekRequest).
    bool Playing = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What runtime.timeline computes for a TimelineComponent entity (runtime only, never saved). The timeline needs the
// audio clock, clips and the performer at once, so engine/runtime adds it and is its only writer (AGENTS.md rule
// `write-owner`).
struct TimelineRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = TimelineComponent;

    f32 TimeSec = 0.0f;
    // Longest of the clips and the music's end in timeline time (music length minus AudioOffsetSec).
    f32 DurationSec = 0.0f;
    // Reached DurationSec while playing: holds there until the next seek.
    bool AtEnd = false;
    // Timeline time and audio clock frame at the last play / seek; TimeSec derives from these each tick.
    f64 AnchorTimeSec = 0.0;
    u64 AnchorClockFrames = 0;
    bool Anchored = false;
    u32 CutCount = 0;
    u32 SeekCount = 0;
    bool ClipReady = false;
    bool AudioReady = false;
    // The light keys sampled this tick (DirectionalLight.color / Transform.rotation channels) for the Light entity;
    // the renderer shines them instead of that DirectionalLight's own Color and its entity's rotation.
    bool SunColorKeyed = false;
    core::Vec3 SunColor{0.0f, 0.0f, 0.0f};
    bool SunRotationKeyed = false;
    core::Quat SunRotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Request (World::SendRequest): jump Target's timeline to TimeSec (a cut: the performer and camera do not blend). Taken
// by runtime.timeline at the start of the tick; the last one per timeline wins.
struct TimelineSeekRequest {
    EntityRef Target{};
    f32 TimeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
