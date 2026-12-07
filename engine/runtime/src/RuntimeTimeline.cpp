// Timeline playback (`runtime.timeline`, registered in RuntimeSystems.cpp before anim.prepare).
//
// Time is never accumulated: while playing, TimeSec = anchor time + (AudioClock.Frames - anchor frames) / rate,
// where the anchor is taken at play / seek. The audio.update system has already mixed this tick's frames, so the
// clock (and TimeSec) is the end of the current tick, which is the instant the pose / camera are evaluated for.
// A seek re-anchors, moves the music stream, sends the performer drive as a cut (SpringBone restarts) and marks a
// camera cut, so the result at a time never depends on where playback was before.

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"

namespace plana::runtime {

namespace {

// Engine-frame camera Euler angles (the cooker converts VMD view angles to these) as a rotation: R = Ry * Rx * Rz.
[[nodiscard]] core::Quat CameraOrbitRotation(const core::Vec3& Euler) noexcept {
    const core::Quat Ry = glm::angleAxis(Euler.y, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Quat Rx = glm::angleAxis(Euler.x, core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat Rz = glm::angleAxis(Euler.z, core::Vec3{0.0f, 0.0f, 1.0f});
    return Ry * Rx * Rz;
}

}  // namespace

void Runtime::ReleaseTimelines() {
    for (auto& [Key, Entry] : Self->Timelines) {
        if (Entry.Stream.IsValid() && Self->Audio.IsInitialized()) {
            Self->Audio.CloseStream(Entry.Stream);
        }
    }
    Self->Timelines.clear();
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Runtime::StepTimelines() {
    world::World& World = Self->ActiveWorld;
    const world::AudioClock* const Clock = World.TryGetResource<world::AudioClock>();
    const bool SyncAssets = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
    std::unordered_set<u64> Alive;

    const auto LoadClip = [&](const std::string& Path, asset::AnimationLease& Lease) -> asset::AnimationAssetPtr {
        if (Path.empty()) {
            return nullptr;
        }
        if (!Lease.IsValid()) {
            Lease = SyncAssets ? Self->Assets.LoadAnimationSync(Path) : Self->Assets.LoadAnimationAsync(Path);
        }
        if (Self->Assets.GetAnimationState(Lease) != asset::AssetLoadState::Ready) {
            return nullptr;
        }
        return Self->Assets.GetAnimation(Lease);
    };

    std::unordered_map<u64, f32> Seeks;
    for (const world::TimelineSeekRequest& Seek : World.TakeRequests<world::TimelineSeekRequest>()) {
        if (std::isfinite(Seek.TimeSec) && Seek.TimeSec >= 0.0f) {
            Seeks.insert_or_assign(World.Resolve(Seek.Target).Pack64(), Seek.TimeSec);
        }
    }

    World.MatchRuntimeComponents<world::TimelineRuntimeComponent, world::TimelineComponent>(RuntimeWrite);
    std::as_const(World).EachDeterministic<world::TimelineComponent>([&](world::EntityId Entity,
                                                                         const world::TimelineComponent& Timeline) {
        auto* const TimelineRunPtr = World.TryGet<world::TimelineRuntimeComponent>(RuntimeWrite, Entity);
        if (TimelineRunPtr == nullptr) {
            return;
        }
        world::TimelineRuntimeComponent& TimelineRun = *TimelineRunPtr;
        const u64 Key = Entity.Pack64();
        Alive.insert(Key);
        Runtime::Impl::TimelineCacheEntry& Cache = Self->Timelines[Key];
        if (Cache.ClipPath != Timeline.ClipPath) {
            Cache.ClipPath = Timeline.ClipPath;
            Cache.Clip.Reset();
        }
        if (Cache.CameraClipPath != Timeline.CameraClipPath) {
            Cache.CameraClipPath = Timeline.CameraClipPath;
            Cache.CameraClip.Reset();
        }
        if (Cache.AudioPath != Timeline.AudioPath) {
            if (Cache.Stream.IsValid()) {
                Self->Audio.CloseStream(Cache.Stream);
            }
            Cache.Stream = {};
            Cache.StreamPlaying = false;
            Cache.AudioFailed = false;
            Cache.AudioPath = Timeline.AudioPath;
        }

        const asset::AnimationAssetPtr Clip = LoadClip(Timeline.ClipPath, Cache.Clip);
        const asset::AnimationAssetPtr CameraClip =
            Timeline.CameraClipPath.empty() ? Clip : LoadClip(Timeline.CameraClipPath, Cache.CameraClip);
        TimelineRun.ClipReady = Clip != nullptr;

        // Music stream (opened once; reopened only when the path changes).
        if (!Timeline.AudioPath.empty() && !Cache.Stream.IsValid() && !Cache.AudioFailed &&
            Self->Audio.IsInitialized()) {
            std::vector<u8> Bytes;
            std::string Error;
            // A cooked track is named by its manifest key ("engine://music/<name>", tools/cooker); anything else is a
            // file.
            const std::string Cooked = Self->Assets.ResolveCookedPath(Timeline.AudioPath);
            const bool Read = (!Cooked.empty() && Self->Vfs.ReadBytes(Cooked, Bytes)) ||
                Self->Vfs.ReadBytes(Timeline.AudioPath, Bytes);
            if (Read) {
                Cache.Stream = Self->Audio.OpenStreamFromMemory(std::move(Bytes), Timeline.AudioPath, Error);
            } else {
                Error = "file not found";
            }
            if (!Cache.Stream.IsValid()) {
                Cache.AudioFailed = true;
                PLANA_LOG_WARN(Runtime, "Timeline audio '{}' failed to open: {}", Timeline.AudioPath, Error);
            }
            TimelineRun.Anchored = false;  // Re-anchor so the new stream is positioned at the current time.
        }
        TimelineRun.AudioReady = Cache.Stream.IsValid();

        // Time from the audio clock.
        const u64 ClockFrames = (Clock != nullptr) ? Clock->Frames : 0u;
        const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : 48000u;

        // Length: the longest of the clips and the music (in timeline time, so the offset shifts the music's end).
        f64 AudioEndSec = 0.0;
        if (Cache.Stream.IsValid()) {
            const u64 LengthFrames = Self->Audio.GetStreamLengthFrames(Cache.Stream);
            AudioEndSec = std::max(
                0.0,
                (static_cast<f64>(LengthFrames) / static_cast<f64>(SampleRate)) -
                    static_cast<f64>(Timeline.AudioOffsetSec)
            );
        }
        TimelineRun.DurationSec = std::max({
            Clip ? Clip->DurationSec : 0.0f,
            (CameraClip && CameraClip != Clip) ? CameraClip->DurationSec : 0.0f,
            static_cast<f32>(AudioEndSec),
        });
        // The end is known only once everything the timeline names has loaded (or failed to).
        const bool LengthKnown = (Timeline.ClipPath.empty() || Clip != nullptr) &&
            (Timeline.CameraClipPath.empty() || CameraClip != nullptr) &&
            (Timeline.AudioPath.empty() || Cache.Stream.IsValid() || Cache.AudioFailed || !Self->Audio.IsInitialized());
        const f32 PreviousTime = TimelineRun.TimeSec;
        bool Discontinuity = false;
        if (Seeks.contains(Key)) {
            TimelineRun.AtEnd = false;
        }
        // The game's Playing, unless playback already reached the end.
        bool Playing = Timeline.Playing && !TimelineRun.AtEnd;
        if (const auto Seek = Seeks.find(Key); Seek != Seeks.end()) {
            TimelineRun.AnchorTimeSec = static_cast<f64>(Seek->second);
            TimelineRun.AnchorClockFrames = ClockFrames;
            TimelineRun.Anchored = true;
            ++TimelineRun.SeekCount;
            Discontinuity = true;
            // Stop the music so a paused seek is silent; a playing seek restarts it at the new time below.
            if (Cache.Stream.IsValid() && Cache.StreamPlaying) {
                (void)Self->Audio.Pause(Cache.Stream);
            }
            Cache.StreamPlaying = false;
        } else if (!TimelineRun.Anchored || !Playing) {
            // Paused (or first tick): hold the current time and keep re-anchoring to the clock.
            TimelineRun.AnchorTimeSec = static_cast<f64>(TimelineRun.TimeSec);
            TimelineRun.AnchorClockFrames = ClockFrames;
            TimelineRun.Anchored = true;
        }
        if (Playing && ClockFrames >= TimelineRun.AnchorClockFrames) {
            TimelineRun.TimeSec = static_cast<f32>(
                TimelineRun.AnchorTimeSec +
                (static_cast<f64>(ClockFrames - TimelineRun.AnchorClockFrames) / static_cast<f64>(SampleRate))
            );
        } else {
            TimelineRun.TimeSec = static_cast<f32>(TimelineRun.AnchorTimeSec);
        }
        // The first tick past the end pauses at the end (the music, already finished, is paused below).
        if (Playing && LengthKnown && TimelineRun.DurationSec > 0.0f && TimelineRun.TimeSec > TimelineRun.DurationSec) {
            Playing = false;
            TimelineRun.AtEnd = true;
            TimelineRun.TimeSec = TimelineRun.DurationSec;
            TimelineRun.AnchorTimeSec = static_cast<f64>(TimelineRun.DurationSec);
            TimelineRun.AnchorClockFrames = ClockFrames;
        }
        const f32 Time = TimelineRun.TimeSec;

        // Music follows: playing streams start at the anchor so the next mixed frame is the next timeline instant.
        if (Cache.Stream.IsValid()) {
            if (Playing && !Cache.StreamPlaying) {
                // The engine clock is at the end of this tick, the instant Time names. Music that begins later in
                // timeline time (negative audio time) waits from its first frame for exactly that long.
                const f64 AudioTime = static_cast<f64>(Time) + static_cast<f64>(Timeline.AudioOffsetSec);
                const u64 Frame = (AudioTime > 0.0) ? static_cast<u64>(std::llround(AudioTime * SampleRate)) : 0u;
                const u64 Delay = (AudioTime < 0.0) ? static_cast<u64>(std::llround(-AudioTime * SampleRate)) : 0u;
                (void)Self->Audio.SeekToFrame(Cache.Stream, Frame);
                (void)Self->Audio.Play(Cache.Stream, Delay);
                Cache.StreamPlaying = true;
            } else if (!Playing && Cache.StreamPlaying) {
                (void)Self->Audio.Pause(Cache.Stream);
                Cache.StreamPlaying = false;
            }
        }

        // Performer: the clip at the timeline time (clock-driven, so the animator does not advance it).
        if (const world::EntityId Performer = World.Resolve(Timeline.Performer); Performer.IsValid()) {
            // Drives this tick's pose without touching the authored Animator / Expression settings: anim.prepare
            // takes the drive (and pauses auto blink); a removed timeline hands the performer back next tick.
            World.SendRequest(
                anim::AnimationExternalDriveRequest{
                    .Target = Timeline.Performer,
                    .ClipPath = Timeline.ClipPath,
                    .TimeSec = Time,
                    .Cut = Discontinuity,
                }
            );
        }

        // Camera.
        if (CameraClip) {
            const world::EntityId CameraEntity = World.Resolve(Timeline.Camera);
            auto* CameraTransform = World.TryGet<world::TransformComponent>(CameraEntity);
            auto* Camera = World.TryGet<world::CameraComponent>(CameraEntity);
            const std::optional<usize> Orbit =
                anim::FindClipChannel(*CameraClip, asset::AnimationTargetProperty::CameraOrbit);
            std::array<f32, asset::AnimationCameraOrbitArity> Values{};
            if (CameraTransform != nullptr && Camera != nullptr && Orbit &&
                anim::SampleClipChannel(*CameraClip, *Orbit, Time, Values)) {
                const core::Vec3 Target{Values[0], Values[1], Values[2]};
                const core::Quat Orientation = CameraOrbitRotation(core::Vec3{Values[3], Values[4], Values[5]});
                const core::Vec3 Position = Target + (Orientation * core::Vec3{0.0f, 0.0f, Values[6]});
                CameraTransform->Position = core::WorldPosition64{
                    static_cast<f64>(Position.x),
                    static_cast<f64>(Position.y),
                    static_cast<f64>(Position.z),
                };
                // Looks back at the target: the camera's +Z forward is the orbit frame's -Z.
                CameraTransform->Rotation =
                    glm::normalize(Orientation * glm::angleAxis(std::numbers::pi_v<f32>, core::Vec3{0.0f, 1.0f, 0.0f}));
                if (std::isfinite(Values[7]) && Values[7] > 0.0f) {
                    Camera->FovYDegrees =
                        std::clamp(core::Degrees{Values[7]}, world::CameraMinFovYDeg, world::CameraMaxFovYDeg);
                }
                const u32 Crossed = (Playing && !Discontinuity && Time > PreviousTime)
                    ? anim::CountClipCutsCrossed(*CameraClip, PreviousTime, Time)
                    : 0u;
                if (Discontinuity || Crossed > 0u) {
                    Camera->MarkCut();
                    TimelineRun.CutCount += std::max(Crossed, 1u);
                }
            }
        }

        // Sun: the light keys go to TimelineRuntime; runtime.directional_light shows them on the Light entity.
        TimelineRun.SunColorKeyed = false;
        TimelineRun.SunDirectionKeyed = false;
        const asset::AnimationAssetPtr LightClip = CameraClip ? CameraClip : Clip;
        if (LightClip) {
            std::array<f32, 3> Values{};
            if (const auto Color = anim::FindClipChannel(
                    *LightClip,
                    asset::AnimationTargetProperty::EntityField,
                    "DirectionalLight.color"
                );
                Color && anim::SampleClipChannel(*LightClip, *Color, Time, Values)) {
                TimelineRun.SunColor = core::Vec3{Values[0], Values[1], Values[2]};
                TimelineRun.SunColorKeyed = true;
            }
            if (const auto Direction = anim::FindClipChannel(
                    *LightClip,
                    asset::AnimationTargetProperty::EntityField,
                    "DirectionalLight.sun_direction"
                );
                Direction && anim::SampleClipChannel(*LightClip, *Direction, Time, Values)) {
                const core::Vec3 SampledDirection{Values[0], Values[1], Values[2]};
                if (glm::dot(SampledDirection, SampledDirection) > 1e-8f) {
                    TimelineRun.SunDirection = glm::normalize(SampledDirection);
                    TimelineRun.SunDirectionKeyed = true;
                }
            }
        }
    });

    // Timelines removed from the world (or a cleared scene) release their clips and streams.
    for (auto It = Self->Timelines.begin(); It != Self->Timelines.end();) {
        if (Alive.contains(It->first)) {
            ++It;
            continue;
        }
        if (It->second.Stream.IsValid() && Self->Audio.IsInitialized()) {
            Self->Audio.CloseStream(It->second.Stream);
        }
        It = Self->Timelines.erase(It);
    }
}

void Runtime::UpdateDirectionalLights() {
    world::World& World = Self->ActiveWorld;
    World.MatchRuntimeComponents<world::DirectionalLightRuntimeComponent, world::DirectionalLightComponent>(
        RuntimeWrite
    );
    World.EachDeterministic<world::DirectionalLightComponent>([&](world::EntityId Entity,
                                                                  const world::DirectionalLightComponent& Light) {
        auto* Sun = World.TryGet<world::DirectionalLightRuntimeComponent>(RuntimeWrite, Entity);
        Sun->SunDirection = Light.SunDirection;
        Sun->Color = Light.Color;
    });
    // Several timelines on one light: the last in entity order wins.
    World.EachDeterministic<world::TimelineComponent, world::TimelineRuntimeComponent>(
        [&](world::EntityId /*Entity*/,
            const world::TimelineComponent& Timeline,
            const world::TimelineRuntimeComponent& TimelineRun) {
            auto* Sun =
                World.TryGet<world::DirectionalLightRuntimeComponent>(RuntimeWrite, World.Resolve(Timeline.Light));
            if (Sun == nullptr) {
                return;
            }
            if (TimelineRun.SunColorKeyed) {
                Sun->Color = TimelineRun.SunColor;
            }
            if (TimelineRun.SunDirectionKeyed) {
                Sun->SunDirection = TimelineRun.SunDirection;
            }
        }
    );
}

}  // namespace plana::runtime
