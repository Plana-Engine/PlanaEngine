// Timeline playback (`runtime.timeline`, AddTimelineSystems; the stage table runs it before anim.prepare).
//
// Time is never accumulated: while playing, TimeSec = anchor time + (AudioClock.Frames - anchor frames) / rate,
// where the anchor is taken at play / seek. The audio.update system has already mixed this tick's frames, so the
// clock (and TimeSec) is the end of the current tick, which is the instant the pose / camera are evaluated for.
// A seek re-anchors, moves the music stream, sends the performer drive as a cut (SpringBone restarts) and marks a
// camera cut, so the result at a time never depends on where playback was before.

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "RuntimeWriteKey.h"
#include "TimelineSystems.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/TimelineComponent.h"

namespace plana::runtime {

namespace {

using TimelineWorld = world::SystemWorld<
    world::Reads<world::AudioClock, world::TimelineComponent, world::DirectionalLightComponent>,
    world::Writes<
        world::TimelineRuntimeComponent,
        world::DirectionalLightRuntimeComponent,
        world::TransformComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        TimelinePlayer,
        audio::AudioEngine,
        asset::AssetManager>,
    world::Sends<anim::AnimationExternalDriveRequest>,
    world::Takes<world::TimelineSeekRequest>>;

// Engine-frame camera Euler angles (the cooker converts VMD view angles to these) as a rotation: R = Ry * Rx * Rz.
[[nodiscard]] core::Quat CameraOrbitRotation(const core::Vec3& Euler) noexcept {
    const core::Quat Ry = glm::angleAxis(Euler.y, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Quat Rx = glm::angleAxis(Euler.x, core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat Rz = glm::angleAxis(Euler.z, core::Vec3{0.0f, 0.0f, 1.0f});
    return Ry * Rx * Rz;
}

// The clip at Path once it has loaded (requested through Lease on first use), else nullptr.
[[nodiscard]] asset::AnimationAssetPtr LoadTimelineClip(
    asset::AssetManager& Assets,
    bool SyncAssets,
    const core::AnimationClipPath& Path,
    asset::AnimationLease& Lease
) {
    if (!Path.IsSet()) {
        return nullptr;
    }
    if (!Lease.IsValid()) {
        Lease = SyncAssets ? Assets.LoadAnimationSync(Path.GetPath()) : Assets.LoadAnimationAsync(Path.GetPath());
    }
    if (Assets.GetAnimationState(Lease) != asset::AssetLoadState::Ready) {
        return nullptr;
    }
    return Assets.GetAnimationEngine(Lease);
}

// Drops the cached clips and stream whose path the timeline no longer names.
void ForgetChangedTimelinePaths(
    const world::TimelineComponent& Timeline,
    TimelineCacheEntry& Cache,
    audio::AudioEngine& Audio
) {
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
            Audio.CloseStream(Cache.Stream);
        }
        Cache.Stream = {};
        Cache.StreamPlaying = false;
        Cache.AudioFailed = false;
        Cache.AudioPath = Timeline.AudioPath;
    }
}

// Opens the music stream once (reopened only when the path changes); a new stream re-anchors the timeline so it is
// positioned at the current time.
void OpenTimelineMusic(
    const world::TimelineComponent& Timeline,
    world::TimelineRuntimeComponent& TimelineRun,
    TimelineCacheEntry& Cache,
    audio::AudioEngine& Audio,
    asset::AssetManager& Assets,
    const platform::VirtualFileSystem& Vfs
) {
    if (!Timeline.AudioPath.IsSet() || Cache.Stream.IsValid() || Cache.AudioFailed || !Audio.IsInitialized()) {
        return;
    }
    std::vector<u8> Bytes;
    // A cooked track is named by its manifest key ("engine://music/<name>", tools/cooker); anything else is a file.
    const std::string Cooked = Assets.ResolveCookedPath(Timeline.AudioPath.GetPath());
    const bool Read =
        (!Cooked.empty() && Vfs.ReadBytes(Cooked, Bytes)) || Vfs.ReadBytes(Timeline.AudioPath.GetPath(), Bytes);
    if (!Read) {
        Cache.AudioFailed = true;
        PLANA_LOG_WARN(Runtime, "Timeline audio '{}' failed to open: file not found", Timeline.AudioPath.GetPath());
    } else if (
        core::Result<audio::AudioStreamHandle> Opened =
            Audio.OpenStreamFromMemory(std::move(Bytes), Timeline.AudioPath.GetPath());
        Opened
    ) {
        Cache.Stream = *Opened;
    } else {
        Cache.AudioFailed = true;
        PLANA_LOG_WARN(
            Runtime,
            "Timeline audio '{}' failed to open: {}",
            Timeline.AudioPath.GetPath(),
            Opened.error().Message
        );
    }
    TimelineRun.Anchored = false;
}

// Where a timeline is this tick.
struct TimelineTick {
    f32 TimeSec = 0.0f;
    f32 PreviousTimeSec = 0.0f;
    bool Playing = false;
    // A seek this tick: the performer, camera and music jump instead of continuing.
    bool Discontinuity = false;
};

// The timeline's clock: the time from the audio clock (anchored at play / seek), its length, and the pause at the end.
[[nodiscard]] TimelineTick AdvanceTimelineClock(
    const world::TimelineComponent& Timeline,
    world::TimelineRuntimeComponent& TimelineRun,
    TimelineCacheEntry& Cache,
    audio::AudioEngine& Audio,
    const world::AudioClock* Clock,
    const asset::AnimationAssetPtr& Clip,
    const asset::AnimationAssetPtr& CameraClip,
    std::optional<f32> SeekTimeSec
) {
    const u64 ClockFrames = (Clock != nullptr) ? Clock->Frames : 0u;
    const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : core::AudioSampleRateHz;

    // Length: the longest of the clips and the music (in timeline time, so the offset shifts the music's end).
    f64 AudioEndSec = 0.0;
    if (Cache.Stream.IsValid()) {
        const u64 LengthFrames = Audio.GetStreamLengthFrames(Cache.Stream);
        AudioEndSec = std::max(
            0.0,
            (static_cast<f64>(LengthFrames) / static_cast<f64>(SampleRate)) - static_cast<f64>(Timeline.AudioOffsetSec)
        );
    }
    TimelineRun.DurationSec = std::max({
        Clip ? Clip->DurationSec : 0.0f,
        (CameraClip && CameraClip != Clip) ? CameraClip->DurationSec : 0.0f,
        static_cast<f32>(AudioEndSec),
    });
    // The end is known only once everything the timeline names has loaded (or failed to).
    const bool LengthKnown = (!Timeline.ClipPath.IsSet() || Clip != nullptr) &&
        (!Timeline.CameraClipPath.IsSet() || CameraClip != nullptr) &&
        (!Timeline.AudioPath.IsSet() || Cache.Stream.IsValid() || Cache.AudioFailed || !Audio.IsInitialized());
    TimelineTick Tick{.PreviousTimeSec = TimelineRun.TimeSec};
    if (SeekTimeSec.has_value()) {
        TimelineRun.AtEnd = false;
    }
    // The game's Playing, unless playback already reached the end.
    Tick.Playing = Timeline.Playing && !TimelineRun.AtEnd;
    if (SeekTimeSec.has_value()) {
        TimelineRun.AnchorTimeSec = static_cast<f64>(*SeekTimeSec);
        TimelineRun.AnchorClockFrames = ClockFrames;
        TimelineRun.Anchored = true;
        ++TimelineRun.SeekCount;
        Tick.Discontinuity = true;
        // Stop the music so a paused seek is silent; a playing seek restarts it at the new time (SyncTimelineMusic).
        if (Cache.Stream.IsValid() && Cache.StreamPlaying) {
            (void)Audio.Pause(Cache.Stream);
        }
        Cache.StreamPlaying = false;
    } else if (!TimelineRun.Anchored || !Tick.Playing) {
        // Paused (or first tick): hold the current time and keep re-anchoring to the clock.
        TimelineRun.AnchorTimeSec = static_cast<f64>(TimelineRun.TimeSec);
        TimelineRun.AnchorClockFrames = ClockFrames;
        TimelineRun.Anchored = true;
    }
    if (Tick.Playing && ClockFrames >= TimelineRun.AnchorClockFrames) {
        TimelineRun.TimeSec = static_cast<f32>(
            TimelineRun.AnchorTimeSec +
            (static_cast<f64>(ClockFrames - TimelineRun.AnchorClockFrames) / static_cast<f64>(SampleRate))
        );
    } else {
        TimelineRun.TimeSec = static_cast<f32>(TimelineRun.AnchorTimeSec);
    }
    // The first tick past the end pauses at the end (the music, already finished, is paused by SyncTimelineMusic).
    if (Tick.Playing && LengthKnown && TimelineRun.DurationSec > 0.0f &&
        TimelineRun.TimeSec > TimelineRun.DurationSec) {
        Tick.Playing = false;
        TimelineRun.AtEnd = true;
        TimelineRun.TimeSec = TimelineRun.DurationSec;
        TimelineRun.AnchorTimeSec = static_cast<f64>(TimelineRun.DurationSec);
        TimelineRun.AnchorClockFrames = ClockFrames;
    }
    Tick.TimeSec = TimelineRun.TimeSec;
    return Tick;
}

// Music follows the clock: a playing stream starts at the tick's time so the next mixed frame is the next timeline
// instant; a paused timeline pauses it.
void SyncTimelineMusic(
    const world::TimelineComponent& Timeline,
    const TimelineTick& Tick,
    TimelineCacheEntry& Cache,
    audio::AudioEngine& Audio,
    u32 SampleRate
) {
    if (!Cache.Stream.IsValid()) {
        return;
    }
    if (Tick.Playing && !Cache.StreamPlaying) {
        // The engine clock is at the end of this tick, the instant TimeSec names. Music that begins later in timeline
        // time (negative audio time) waits from its first frame for exactly that long.
        const f64 AudioTime = static_cast<f64>(Tick.TimeSec) + static_cast<f64>(Timeline.AudioOffsetSec);
        const u64 Frame = (AudioTime > 0.0) ? static_cast<u64>(std::llround(AudioTime * SampleRate)) : 0u;
        const u64 Delay = (AudioTime < 0.0) ? static_cast<u64>(std::llround(-AudioTime * SampleRate)) : 0u;
        (void)Audio.SeekToFrame(Cache.Stream, Frame);
        (void)Audio.Play(Cache.Stream, Delay);
        Cache.StreamPlaying = true;
    } else if (!Tick.Playing && Cache.StreamPlaying) {
        (void)Audio.Pause(Cache.Stream);
        Cache.StreamPlaying = false;
    }
}

// Performer: the clip at the timeline time (clock-driven, so the animator does not advance it). Drives this tick's pose
// without touching the authored Animator / Expression settings: anim.prepare takes the drive (and pauses auto blink);
// a removed timeline hands the performer back next tick.
void DriveTimelinePerformer(TimelineWorld& World, const world::TimelineComponent& Timeline, const TimelineTick& Tick) {
    if (!World.Resolve(Timeline.Performer).IsValid()) {
        return;
    }
    World.SendRequest(
        anim::AnimationExternalDriveRequest{
            .Target = Timeline.Performer,
            .ClipPath = Timeline.ClipPath,
            .TimeSec = Tick.TimeSec,
            .Cut = Tick.Discontinuity,
        }
    );
}

// Camera: the CameraOrbit channel places the bound camera, sets its field of view and marks a cut at a seek or when
// playback crosses a cut key.
void DriveTimelineCamera(
    TimelineWorld& World,
    const world::TimelineComponent& Timeline,
    world::TimelineRuntimeComponent& TimelineRun,
    const asset::AnimationAssetData& CameraClip,
    const TimelineTick& Tick
) {
    const world::EntityId CameraEntity = World.Resolve(Timeline.Camera);
    auto* CameraTransform = World.TryGet<world::TransformComponent>(CameraEntity);
    auto* Camera = World.TryGet<world::CameraComponent>(CameraEntity);
    const std::optional<usize> Orbit = anim::FindClipChannel(CameraClip, asset::AnimationTargetProperty::CameraOrbit);
    std::array<f32, asset::AnimationCameraOrbitArity> Values{};
    if (CameraTransform == nullptr || Camera == nullptr || !Orbit ||
        !anim::SampleClipChannel(CameraClip, *Orbit, Tick.TimeSec, Values)) {
        return;
    }
    const core::Vec3 Target{Values[0], Values[1], Values[2]};
    const core::Quat Orientation = CameraOrbitRotation(core::Vec3{Values[3], Values[4], Values[5]});
    // The camera sits Values[6] meters along the orbit frame's forward and looks back at the target.
    const core::Vec3 Position = Target + (Orientation * (core::Axis::Forward * Values[6]));
    CameraTransform->Position = core::WorldPosition64{
        static_cast<f64>(Position.x),
        static_cast<f64>(Position.y),
        static_cast<f64>(Position.z),
    };
    CameraTransform->Rotation = glm::normalize(Orientation * glm::angleAxis(std::numbers::pi_v<f32>, core::Axis::Up));
    auto* Projection = World.TryGet<world::ProjectionComponent>(CameraEntity);
    if (Projection != nullptr && std::isfinite(Values[7]) && Values[7] > 0.0f) {
        Projection->FovYDeg = std::clamp(core::Degrees{Values[7]}, world::CameraMinFovYDeg, world::CameraMaxFovYDeg);
    }
    const u32 Crossed = (Tick.Playing && !Tick.Discontinuity && Tick.TimeSec > Tick.PreviousTimeSec)
        ? anim::CountClipCutsCrossed(CameraClip, Tick.PreviousTimeSec, Tick.TimeSec)
        : 0u;
    if (Tick.Discontinuity || Crossed > 0u) {
        Camera->MarkCut();
        TimelineRun.CutCount += std::max(Crossed, 1u);
    }
}

// Light: the DirectionalLight.color and Transform.rotation keys go to the bound light's DirectionalLightRuntime, which
// the renderer shines instead of the light's own color and rotation. Several timelines on one light: the last in entity
// order wins.
void DriveTimelineLight(
    TimelineWorld& World,
    const world::TimelineComponent& Timeline,
    const asset::AnimationAssetData& LightClip,
    const TimelineTick& Tick
) {
    auto* const Light = World.TryGet<world::DirectionalLightRuntimeComponent>(World.Resolve(Timeline.Light));
    if (Light == nullptr) {
        return;
    }
    std::array<f32, 3> ColorValues{};
    if (const auto Color =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "DirectionalLight.color");
        Color && anim::SampleClipChannel(LightClip, *Color, Tick.TimeSec, ColorValues)) {
        Light->Color = core::Vec3{ColorValues[0], ColorValues[1], ColorValues[2]};
        Light->ColorKeyed = true;
    }
    std::array<f32, 4> RotationValues{};
    if (const auto Rotation =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "Transform.rotation");
        Rotation && anim::SampleClipChannel(LightClip, *Rotation, Tick.TimeSec, RotationValues)) {
        // Keys are [w, x, y, z] in one hemisphere (the cooker sees to it), so the linear blend stays short.
        const core::Quat Sampled{RotationValues[0], RotationValues[1], RotationValues[2], RotationValues[3]};
        if (glm::dot(Sampled, Sampled) > 1e-8f) {
            Light->Rotation = glm::normalize(Sampled);
            Light->RotationKeyed = true;
        }
    }
}

// Every directional light shines its own color and rotation unless a timeline keys it again this tick.
void ClearTimelineLightKeys(TimelineWorld& World) {
    World.MatchRuntimeComponents<world::DirectionalLightRuntimeComponent>();
    World.Each<world::DirectionalLightRuntimeComponent>([](world::EntityId /*Entity*/,
                                                           world::DirectionalLightRuntimeComponent& Light) {
        Light.ColorKeyed = false;
        Light.RotationKeyed = false;
    });
}

// runtime.timeline: every timeline's clock, music, performer, camera and light this tick.
void StepTimelines(TimelineWorld& World) {
    TimelinePlayer& Timelines = World.GetResource<TimelinePlayer>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    const world::AudioClock* const Clock = World.TryGetResource<world::AudioClock>();
    const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : core::AudioSampleRateHz;
    const bool SyncAssets = Timelines.LoadsAssetsSync();
    std::set<world::EntityId> Alive;

    std::map<world::EntityId, f32> Seeks;
    for (const world::TimelineSeekRequest& Seek : World.TakeRequests<world::TimelineSeekRequest>()) {
        if (std::isfinite(Seek.TimeSec) && Seek.TimeSec >= 0.0f) {
            Seeks.insert_or_assign(World.Resolve(Seek.Target), Seek.TimeSec);
        }
    }

    ClearTimelineLightKeys(World);
    World.MatchRuntimeComponents<world::TimelineRuntimeComponent>();
    std::vector<world::EntityId> TimelineEntities;
    World.Each<world::TimelineComponent>([&](world::EntityId Entity, const world::TimelineComponent& /*Timeline*/) {
        TimelineEntities.push_back(Entity);
    });
    for (const world::EntityId Entity : TimelineEntities) {
        const world::TimelineComponent& Timeline = *World.TryGet<world::TimelineComponent>(Entity);
        auto* const TimelineRunPtr = World.TryGet<world::TimelineRuntimeComponent>(Entity);
        if (TimelineRunPtr == nullptr) {
            continue;
        }
        world::TimelineRuntimeComponent& TimelineRun = *TimelineRunPtr;
        Alive.insert(Entity);
        TimelineCacheEntry& Cache = Timelines.GetEntries()[Entity];
        ForgetChangedTimelinePaths(Timeline, Cache, Audio);
        const asset::AnimationAssetPtr Clip = LoadTimelineClip(Assets, SyncAssets, Timeline.ClipPath, Cache.Clip);
        const asset::AnimationAssetPtr CameraClip = !Timeline.CameraClipPath.IsSet()
            ? Clip
            : LoadTimelineClip(Assets, SyncAssets, Timeline.CameraClipPath, Cache.CameraClip);
        TimelineRun.ClipReady = Clip != nullptr;
        OpenTimelineMusic(Timeline, TimelineRun, Cache, Audio, Assets, Timelines.GetVfs());
        TimelineRun.AudioReady = Cache.Stream.IsValid();

        const auto Seek = Seeks.find(Entity);
        const TimelineTick Tick = AdvanceTimelineClock(
            Timeline,
            TimelineRun,
            Cache,
            Audio,
            Clock,
            Clip,
            CameraClip,
            Seek != Seeks.end() ? std::optional<f32>{Seek->second} : std::nullopt
        );
        SyncTimelineMusic(Timeline, Tick, Cache, Audio, SampleRate);
        DriveTimelinePerformer(World, Timeline, Tick);
        if (CameraClip) {
            DriveTimelineCamera(World, Timeline, TimelineRun, *CameraClip, Tick);
        }
        if (const asset::AnimationAssetPtr LightClip = CameraClip ? CameraClip : Clip) {
            DriveTimelineLight(World, Timeline, *LightClip, Tick);
        }
    }

    // Timelines removed from the world (or a cleared scene) release their clips and streams.
    auto& Entries = Timelines.GetEntries();
    for (auto It = Entries.begin(); It != Entries.end();) {
        if (Alive.contains(It->first)) {
            ++It;
            continue;
        }
        if (It->second.Stream.IsValid() && Audio.IsInitialized()) {
            Audio.CloseStream(It->second.Stream);
        }
        It = Entries.erase(It);
    }
}

}  // namespace

void TimelinePlayer::Release(audio::AudioEngine& Audio) {
    for (auto& [Key, Entry] : Entries) {
        if (Entry.Stream.IsValid() && Audio.IsInitialized()) {
            Audio.CloseStream(Entry.Stream);
        }
    }
    Entries.clear();
}

bool TimelinePlayer::LoadsAssetsSync() const noexcept {
    return Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
}

core::Result<void> AddTimelineSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    TimelinePlayer& Timelines
) {
    TargetWorld.SetService(Timelines);
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "runtime.timeline", .Stage = world::SystemStage::Input},
            &StepTimelines,
            RuntimeWrite
        )
    );
}

}  // namespace plana::runtime
