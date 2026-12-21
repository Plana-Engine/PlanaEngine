// Sequence playback (`runtime.sequences`, AddSequenceSystems; the stage table runs it before anim.prepare). The file
// format is plana/runtime/SequenceFormat.h, the component and request plana/world/SequencePlayer.h.
//
// Time is never accumulated: while playing, TimeSec = anchor time + (AudioClock.Frames - anchor frames) / rate,
// where the anchor is taken at play / seek. The audio.update system has already mixed this tick's frames, so the
// clock (and TimeSec) is the end of the current tick, which is the instant the pose / camera are evaluated for.
// A seek re-anchors, moves the music streams, sends the performers' drive as a cut (SpringBone restarts) and marks a
// camera cut, so the result at a time never depends on where playback was before.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "RuntimeWriteKey.h"
#include "SequenceSystems.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/EngineRates.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] std::string CheckTrack(const SequenceTrack& Track) {
    const bool Clip = Track.Clip.IsSet();
    const bool Keys = !Track.Keys.empty();
    switch (Track.Type) {
        case SequenceTrackType::Camera:
            if (Clip == Keys) {
                return "a Camera track has either clip or keys";
            }
            break;
        case SequenceTrackType::Animation:
        case SequenceTrackType::Light:
            if (!Clip || Keys) {
                return std::format("a {} track has a clip and no keys", core::EnumName(Track.Type));
            }
            break;
        case SequenceTrackType::Audio:
            if (!Track.Sound.IsSet() || Clip || Keys) {
                return "an Audio track has a sound and no clip or keys";
            }
            break;
    }
    if (Track.Type != SequenceTrackType::Audio && Track.Name.IsEmpty()) {
        return "name: names the entity it moves, as the player's Bindings link it";
    }
    if (Track.Type != SequenceTrackType::Audio && Track.Sound.IsSet()) {
        return "only an Audio track has a sound";
    }
    for (usize Index = 0; Index < Track.Keys.size(); ++Index) {
        const SequenceKey& Key = Track.Keys[Index];
        if (!std::isfinite(Key.TimeSec) || Key.TimeSec < 0.0f) {
            return std::format("keys[{}].time_sec: must be a time from 0", Index);
        }
        if (Index > 0 && Key.TimeSec < Track.Keys[Index - 1].TimeSec) {
            return std::format("keys[{}].time_sec: keys go in time order", Index);
        }
        if (Index > 1 && Key.TimeSec == Track.Keys[Index - 2].TimeSec) {
            return std::format("keys[{}].time_sec: at most two keys (a cut) share a time", Index);
        }
        if (Key.FovYDeg.has_value() && (Track.Type != SequenceTrackType::Camera || !(*Key.FovYDeg > 0.0f))) {
            return std::format("keys[{}].fov_y_deg: only a Camera key has one, above 0", Index);
        }
    }
    return {};
}

}  // namespace

core::Result<SequenceDescription> SequenceFormat::Parse(const core::Json& Root, std::string_view Path) {
    core::JsonObjectReader Reader(Root, std::string(Path));
    i32 SchemaVersion = 0;
    SequenceDescription Out{};
    Reader.ReadRequired("schema_version", SchemaVersion);
    Reader.Read("lock_player_input", Out.LockPlayerInput);
    Reader.Read("hold_at_end", Out.HoldAtEnd);
    Reader.ReadArray("tracks", Out.Tracks, [](core::JsonObjectReader& Item, SequenceTrack& Track) {
        Item.Read("name", Track.Name);
        Item.ReadRequired("type", Track.Type);
        Item.Read("clip", Track.Clip);
        Item.Read("sound", Track.Sound);
        Item.Read("offset_sec", Track.OffsetSec);
        Item.ReadArray("keys", Track.Keys, [](core::JsonObjectReader& KeyItem, SequenceKey& Key) {
            core::Vec3 PitchYawRollDeg{0.0f};
            KeyItem.ReadRequired("time_sec", Key.TimeSec);
            KeyItem.ReadRequired("position", Key.Position);
            KeyItem.Read("rotation", PitchYawRollDeg);
            KeyItem.Read("fov_y_deg", Key.FovYDeg);
            Key.Rotation = core::QuatFromPitchYawRollDeg(PitchYawRollDeg);
        });
    });
    if (!Reader.Has("tracks")) {
        Reader.Fail("tracks", "is required (the camera, animation, light and audio tracks)");
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != SequenceSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}.schema_version: expected {}", Path, SequenceSchemaVersion)
        );
    }
    std::set<core::StringId> Names;
    u32 Cameras = 0;
    for (usize Index = 0; Index < Out.Tracks.size(); ++Index) {
        const SequenceTrack& Track = Out.Tracks[Index];
        if (std::string Problem = CheckTrack(Track); !Problem.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}.tracks[{}]: {}", Path, Index, Problem));
        }
        if (!Track.Name.IsEmpty() && !Names.insert(Track.Name).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.tracks[{}].name: '{}' names another track too", Path, Index, Track.Name.GetText())
            );
        }
        if (Track.Type == SequenceTrackType::Camera && ++Cameras > 1u) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.tracks[{}]: one Camera track per sequence (cut with two keys at one time)", Path, Index)
            );
        }
    }
    return Out;
}

void SequenceFormat::Inspect(const Document& Sequence, core::Json& Out) {
    core::Json Tracks = core::Json::MakeArray();
    for (const SequenceTrack& Track : Sequence.Tracks) {
        Tracks.PushBack({{"name", std::string(Track.Name.GetText())}, {"type", core::EnumName(Track.Type)}});
    }
    Out["tracks"] = std::move(Tracks);
    Out["lock_player_input"] = Sequence.LockPlayerInput;
    Out["hold_at_end"] = Sequence.HoldAtEnd;
}

SampledKey SampleSequenceKeys(const std::vector<SequenceKey>& Keys, f32 TimeSec) {
    if (Keys.empty()) {
        return {};
    }
    const auto After = std::ranges::upper_bound(Keys, TimeSec, {}, &SequenceKey::TimeSec);
    if (After == Keys.begin()) {
        return {.Position = Keys.front().Position, .Rotation = Keys.front().Rotation, .FovYDeg = Keys.front().FovYDeg};
    }
    const SequenceKey& From = *std::prev(After);
    if (After == Keys.end()) {
        return {.Position = From.Position, .Rotation = From.Rotation, .FovYDeg = From.FovYDeg};
    }
    const SequenceKey& To = *After;
    const f32 Alpha = (TimeSec - From.TimeSec) / (To.TimeSec - From.TimeSec);
    std::optional<f32> Fov = From.FovYDeg;
    if (From.FovYDeg.has_value() && To.FovYDeg.has_value()) {
        Fov = glm::mix(*From.FovYDeg, *To.FovYDeg, Alpha);
    }
    return {
        .Position = glm::mix(From.Position, To.Position, Alpha),
        .Rotation = glm::normalize(glm::slerp(From.Rotation, To.Rotation, Alpha)),
        .FovYDeg = Fov,
    };
}

u32 CountSequenceKeyCutsCrossed(const std::vector<SequenceKey>& Keys, f32 FromSec, f32 ToSec) {
    u32 Cuts = 0;
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        const f32 Time = Keys[Index].TimeSec;
        if (Time == Keys[Index - 1].TimeSec && Time > FromSec && Time <= ToSec) {
            ++Cuts;
        }
    }
    return Cuts;
}

namespace {

using SequenceWorld = world::SystemWorld<
    world::Reads<
        world::AudioClock,
        world::SequencePlayerComponent,
        world::GlobalTransformComponent,
        world::DirectionalLightComponent>,
    world::Writes<
        world::SequencePlayerRuntimeComponent,
        world::DirectionalLightRuntimeComponent,
        world::TransformComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::SequenceFinishedMessage,
        SequenceService,
        audio::AudioEngine,
        asset::AssetManager>,
    world::Sends<anim::AnimationExternalDriveRequest>,
    world::Takes<world::SequencePlayRequest>>;

struct SequenceTick {
    f32 TimeSec = 0.0f;
    f32 PreviousTimeSec = 0.0f;
    bool Playing = false;
    bool Discontinuity = false;
    bool Applied = false;
};

// What the systems below share for one player this tick.
struct PlayerTick {
    SequenceWorld& World;
    const world::SequencePlayerComponent& Player;
    const world::GlobalTransformComponent& Anchor;
    world::SequencePlayerRuntimeComponent& Run;
    SequencePlayerCache& Cache;
    const SequenceDescription& Sequence;
    const SequenceTick& Tick;
};

[[nodiscard]] core::Quat CameraOrbitRotation(const core::Vec3& Euler) noexcept {
    const core::Quat Ry = glm::angleAxis(Euler.y, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Quat Rx = glm::angleAxis(Euler.x, core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat Rz = glm::angleAxis(Euler.z, core::Vec3{0.0f, 0.0f, 1.0f});
    return Ry * Rx * Rz;
}

[[nodiscard]] asset::AnimationAssetPtr LoadTrackClip(
    asset::AssetManager& Assets,
    bool SyncAssets,
    const core::AnimationClipPath& Path,
    asset::AnimationLease& Lease
) {
    if (!Path.IsSet()) {
        return nullptr;
    }
    const asset::AssetLoadState State =
        Lease.IsValid() ? Assets.GetAnimationState(Lease.Get()) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        Lease = SyncAssets ? Assets.LoadAnimationSync(Path.GetPath()) : Assets.LoadAnimationAsync(Path.GetPath());
    } else if (SyncAssets && State == asset::AssetLoadState::Loading) {
        Assets.Wait(Lease.Get());
    }
    if (Assets.GetAnimationState(Lease.Get()) != asset::AssetLoadState::Ready) {
        return nullptr;
    }
    return Assets.GetAnimation(Lease.Get());
}

void CloseStreams(SequencePlayerCache& Cache, audio::AudioEngine& Audio) {
    for (SequenceTrackCache& Track : Cache.Tracks) {
        if (Track.Stream.IsValid() && Audio.IsInitialized()) {
            Audio.CloseStream(Track.Stream);
        }
    }
    Cache.Tracks.clear();
}

template <typename WorldType>
void GiveBackViewCamera(WorldType& World, SequencePlayerCache& Cache) {
    if (!Cache.ViewCamera.IsValid()) {
        return;
    }
    if (auto* Camera = World.template TryGet<world::CameraComponent>(Cache.ViewCamera)) {
        Camera->IsActive = Cache.ViewCameraWasActive;
    }
    Cache.ViewCamera = {};
}

// Takes the file (again after a path change or a live reload) and starts each track's cache fresh.
void SyncLoadedSequence(
    const world::SequencePlayerComponent& Player,
    SequencePlayerCache& Cache,
    const std::shared_ptr<const SequenceDescription>& Loaded,
    audio::AudioEngine& Audio
) {
    if (Cache.Path == Player.Sequence && Cache.Loaded == Loaded) {
        return;
    }
    CloseStreams(Cache, Audio);
    Cache.Path = Player.Sequence;
    Cache.Loaded = Loaded;
    if (Loaded != nullptr) {
        Cache.Tracks.resize(Loaded->Tracks.size());
    }
}

void OpenTrackMusic(
    const SequenceTrack& Track,
    SequenceTrackCache& TrackCache,
    world::SequencePlayerRuntimeComponent& Run,
    audio::AudioEngine& Audio,
    asset::AssetManager& Assets,
    const platform::VirtualFileSystem& Vfs
) {
    if (TrackCache.Stream.IsValid() || TrackCache.AudioFailed || !Audio.IsInitialized()) {
        return;
    }
    const std::string Cooked = Assets.ResolveCookedPath(Track.Sound.GetPath());
    core::Result<std::vector<u8>> Bytes = Cooked.empty() ? Vfs.ReadBytes(Track.Sound.GetPath()) : Vfs.ReadBytes(Cooked);
    if (!Bytes && !Cooked.empty()) {
        Bytes = Vfs.ReadBytes(Track.Sound.GetPath());
    }
    if (!Bytes) {
        TrackCache.AudioFailed = true;
        PLANA_LOG_WARN("Sequence audio failed to open: {}", Bytes.error().Message);
    } else if (
        core::Result<audio::AudioStreamHandle> Opened =
            Audio.OpenStreamFromMemory(std::move(*Bytes), Track.Sound.GetPath());
        Opened
    ) {
        TrackCache.Stream = *Opened;
    } else {
        TrackCache.AudioFailed = true;
        PLANA_LOG_WARN("Sequence audio '{}' failed to open: {}", Track.Sound.GetPath(), Opened.error().Message);
    }
    Run.Anchored = false;
}

struct SequenceLength {
    f32 DurationSec = 0.0f;
    bool Known = true;
    bool ClipsReady = true;
    bool AudioReady = true;
};

// Loads the tracks' clips and music, and measures the sequence: the latest end of a key, clip or sound.
[[nodiscard]] SequenceLength LoadTracks(
    SequenceWorld& World,
    const SequenceDescription& Sequence,
    SequencePlayerCache& Cache,
    world::SequencePlayerRuntimeComponent& Run,
    std::vector<asset::AnimationAssetPtr>& OutClips
) {
    SequenceService& Sequences = World.GetResource<SequenceService>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    const world::AudioClock* const Clock = World.TryGetResource<world::AudioClock>();
    const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : core::AudioSampleRateHz;
    SequenceLength Length{};
    OutClips.assign(Sequence.Tracks.size(), nullptr);
    for (usize Index = 0; Index < Sequence.Tracks.size(); ++Index) {
        const SequenceTrack& Track = Sequence.Tracks[Index];
        SequenceTrackCache& TrackCache = Cache.Tracks[Index];
        if (Track.Clip.IsSet()) {
            OutClips[Index] = LoadTrackClip(Assets, Sequences.LoadsAssetsSync(), Track.Clip, TrackCache.Clip);
            Length.ClipsReady = Length.ClipsReady && OutClips[Index] != nullptr;
            Length.DurationSec = std::max(Length.DurationSec, OutClips[Index] ? OutClips[Index]->DurationSec : 0.0f);
        }
        if (!Track.Keys.empty()) {
            Length.DurationSec = std::max(Length.DurationSec, Track.Keys.back().TimeSec);
        }
        if (Track.Type == SequenceTrackType::Audio) {
            OpenTrackMusic(Track, TrackCache, Run, Audio, Assets, Sequences.GetVfs());
            Length.AudioReady = Length.AudioReady && TrackCache.Stream.IsValid();
            Length.Known =
                Length.Known && (TrackCache.Stream.IsValid() || TrackCache.AudioFailed || !Audio.IsInitialized());
            if (TrackCache.Stream.IsValid()) {
                const u64 LengthFrames = Audio.GetStreamLengthFrames(TrackCache.Stream);
                const f64 EndSec =
                    (static_cast<f64>(LengthFrames) / static_cast<f64>(SampleRate)) - static_cast<f64>(Track.OffsetSec);
                Length.DurationSec = std::max(Length.DurationSec, static_cast<f32>(std::max(0.0, EndSec)));
            }
        }
    }
    Length.Known = Length.Known && Length.ClipsReady;
    return Length;
}

[[nodiscard]] SequenceTick AdvanceSequenceClock(
    world::SequencePlayerRuntimeComponent& Run,
    SequencePlayerCache& Cache,
    audio::AudioEngine& Audio,
    const world::AudioClock* Clock,
    const SequenceLength& Length,
    const std::optional<world::SequencePlayRequest>& Play
) {
    const u64 ClockFrames = (Clock != nullptr) ? Clock->Frames : 0u;
    const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : core::AudioSampleRateHz;
    Run.DurationSec = Length.DurationSec;
    SequenceTick Tick{.PreviousTimeSec = Run.TimeSec};
    if (Play.has_value() && !Play->TimeSec.has_value()) {
        Run.Started = true;
        Run.Playing = !Play->Paused && !Run.AtEnd;
    }
    if (Play.has_value() && Play->TimeSec.has_value()) {
        Run.Started = true;
        Run.AtEnd = false;
        Run.Playing = !Play->Paused;
        Run.AnchorTimeSec = static_cast<f64>(*Play->TimeSec);
        Run.AnchorClockFrames = ClockFrames;
        Run.Anchored = true;
        ++Run.SeekCount;
        Tick.Discontinuity = true;
        for (SequenceTrackCache& Track : Cache.Tracks) {
            if (Track.Stream.IsValid() && Track.StreamPlaying) {
                (void)Audio.Pause(Track.Stream);
            }
            Track.StreamPlaying = false;
        }
    } else if (!Run.Anchored || !Run.Playing) {
        Run.AnchorTimeSec = static_cast<f64>(Run.TimeSec);
        Run.AnchorClockFrames = ClockFrames;
        Run.Anchored = true;
    }
    Tick.Playing = Run.Playing;
    if (Tick.Playing && ClockFrames >= Run.AnchorClockFrames) {
        Run.TimeSec = static_cast<f32>(
            Run.AnchorTimeSec + (static_cast<f64>(ClockFrames - Run.AnchorClockFrames) / static_cast<f64>(SampleRate))
        );
    } else {
        Run.TimeSec = static_cast<f32>(Run.AnchorTimeSec);
    }
    if (Tick.Playing && Length.Known && Run.TimeSec > Run.DurationSec) {
        Tick.Playing = false;
        Run.Playing = false;
        Run.AtEnd = true;
        Run.TimeSec = Run.DurationSec;
        Run.AnchorTimeSec = static_cast<f64>(Run.DurationSec);
        Run.AnchorClockFrames = ClockFrames;
    }
    Tick.TimeSec = Run.TimeSec;
    return Tick;
}

void SyncTrackMusic(
    const SequenceTrack& Track,
    const SequenceTick& Tick,
    SequenceTrackCache& Cache,
    audio::AudioEngine& Audio,
    u32 SampleRate
) {
    if (!Cache.Stream.IsValid()) {
        return;
    }
    if (Tick.Playing && !Cache.StreamPlaying) {
        const f64 AudioTime = static_cast<f64>(Tick.TimeSec) + static_cast<f64>(Track.OffsetSec);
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

// The shot's pose is in the player entity's frame (its world position and rotation, not its scale).
void PlaceCamera(
    const PlayerTick& At,
    world::EntityId CameraEntity,
    const core::Vec3& LocalPosition,
    const core::Quat& LocalRotation,
    std::optional<f32> FovYDeg,
    u32 CutsCrossed
) {
    auto* CameraTransform = At.World.TryGet<world::TransformComponent>(CameraEntity);
    auto* Camera = At.World.TryGet<world::CameraComponent>(CameraEntity);
    if (CameraTransform == nullptr || Camera == nullptr) {
        return;
    }
    auto Pose = *CameraTransform;
    Pose.Position = At.Anchor.Position.Translated(At.Anchor.Rotation * LocalPosition);
    Pose.Rotation = glm::normalize(At.Anchor.Rotation * LocalRotation);
    At.World.Set(CameraEntity, Pose);
    auto* Projection = At.World.TryGet<world::ProjectionComponent>(CameraEntity);
    if (Projection != nullptr && FovYDeg.has_value() && std::isfinite(*FovYDeg) && *FovYDeg > 0.0f) {
        Projection->FovYDeg = std::clamp(core::Degrees{*FovYDeg}, world::CameraMinFovYDeg, world::CameraMaxFovYDeg);
    }
    if (At.Tick.Discontinuity || CutsCrossed > 0u) {
        Camera->MarkCut();
        At.Run.CutCount += std::max(CutsCrossed, 1u);
    }
}

[[nodiscard]] u32 CutsSinceLastTick(const PlayerTick& At, const auto& CountCuts) {
    const SequenceTick& Tick = At.Tick;
    return (Tick.Playing && !Tick.Discontinuity && Tick.TimeSec > Tick.PreviousTimeSec)
        ? CountCuts(Tick.PreviousTimeSec, Tick.TimeSec)
        : 0u;
}

void DriveCameraTrack(
    const PlayerTick& At,
    const SequenceTrack& Track,
    const asset::AnimationAssetPtr& Clip,
    world::EntityId CameraEntity
) {
    if (At.World.TryGet<world::CameraComponent>(CameraEntity) == nullptr) {
        return;
    }
    if (At.Cache.ViewCamera != CameraEntity) {
        GiveBackViewCamera(At.World, At.Cache);
        auto& Camera = At.World.Get<world::CameraComponent>(CameraEntity);
        At.Cache.ViewCamera = CameraEntity;
        At.Cache.ViewCameraWasActive = Camera.IsActive;
        Camera.IsActive = true;
    }
    if (!Track.Keys.empty()) {
        const SampledKey Pose = SampleSequenceKeys(Track.Keys, At.Tick.TimeSec);
        const u32 Cuts = CutsSinceLastTick(At, [&Track](f32 From, f32 To) {
            return CountSequenceKeyCutsCrossed(Track.Keys, From, To);
        });
        PlaceCamera(At, CameraEntity, Pose.Position, Pose.Rotation, Pose.FovYDeg, Cuts);
        return;
    }
    if (Clip == nullptr) {
        return;
    }
    const std::optional<usize> Orbit = anim::FindClipChannel(*Clip, asset::AnimationTargetProperty::CameraOrbit);
    std::array<f32, asset::AnimationCameraOrbitArity> Values{};
    if (!Orbit || !anim::SampleClipChannel(*Clip, *Orbit, At.Tick.TimeSec, Values)) {
        return;
    }
    const core::Vec3 Target{Values[0], Values[1], Values[2]};
    const core::Quat Orientation = CameraOrbitRotation(core::Vec3{Values[3], Values[4], Values[5]});
    const core::Vec3 Position = Target + (Orientation * (core::Axis::Forward * Values[6]));
    const u32 Cuts = CutsSinceLastTick(At, [&Clip](f32 From, f32 To) {
        return anim::CountClipCutsCrossed(*Clip, From, To);
    });
    PlaceCamera(
        At,
        CameraEntity,
        Position,
        glm::normalize(Orientation * glm::angleAxis(std::numbers::pi_v<f32>, core::Axis::Up)),
        Values[7],
        Cuts
    );
}

void DriveLightTrack(const PlayerTick& At, const asset::AnimationAssetData& LightClip, world::EntityId LightEntity) {
    auto* const Light = At.World.TryGet<world::DirectionalLightRuntimeComponent>(LightEntity);
    if (Light == nullptr) {
        return;
    }
    std::array<f32, 3> ColorValues{};
    if (const auto Color =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "DirectionalLight.color");
        Color && anim::SampleClipChannel(LightClip, *Color, At.Tick.TimeSec, ColorValues)) {
        Light->Color = core::Vec3{ColorValues[0], ColorValues[1], ColorValues[2]};
        Light->ColorKeyed = true;
    }
    std::array<f32, 4> RotationValues{};
    if (const auto Rotation =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "Transform.rotation");
        Rotation && anim::SampleClipChannel(LightClip, *Rotation, At.Tick.TimeSec, RotationValues)) {
        const core::Quat Sampled{RotationValues[0], RotationValues[1], RotationValues[2], RotationValues[3]};
        if (glm::dot(Sampled, Sampled) > 1e-8f) {
            Light->Rotation = glm::normalize(Sampled);
            Light->RotationKeyed = true;
        }
    }
}

void DriveTracks(const PlayerTick& At, const std::vector<asset::AnimationAssetPtr>& Clips, u32 SampleRate) {
    audio::AudioEngine& Audio = At.World.GetResource<audio::AudioEngine>();
    bool CameraBound = false;
    for (usize Index = 0; Index < At.Sequence.Tracks.size(); ++Index) {
        const SequenceTrack& Track = At.Sequence.Tracks[Index];
        if (Track.Type == SequenceTrackType::Audio) {
            SyncTrackMusic(Track, At.Tick, At.Cache.Tracks[Index], Audio, SampleRate);
            continue;
        }
        if (!At.Tick.Applied) {
            continue;
        }
        const auto Binding = At.Player.Bindings.find(Track.Name);
        const world::EntityId Entity =
            Binding != At.Player.Bindings.end() ? At.World.Resolve(Binding->second) : world::EntityId{};
        if (!Entity.IsValid()) {
            continue;
        }
        switch (Track.Type) {
            case SequenceTrackType::Camera:
                DriveCameraTrack(At, Track, Clips[Index], Entity);
                CameraBound = true;
                break;
            case SequenceTrackType::Animation:
                At.World.SendRequest(
                    anim::AnimationExternalDriveRequest{
                        .Target = Binding->second,
                        .ClipPath = Track.Clip,
                        .TimeSec = At.Tick.TimeSec,
                        .Cut = At.Tick.Discontinuity,
                    }
                );
                break;
            case SequenceTrackType::Light:
                if (Clips[Index] != nullptr) {
                    DriveLightTrack(At, *Clips[Index], Entity);
                }
                break;
            case SequenceTrackType::Audio:
                break;
        }
    }
    if (!CameraBound) {
        GiveBackViewCamera(At.World, At.Cache);
    }
}

void WarnUnboundTracks(
    SequenceWorld& World,
    const world::SequencePlayerComponent& Player,
    const SequenceDescription& Sequence
) {
    for (const SequenceTrack& Track : Sequence.Tracks) {
        if (Track.Type == SequenceTrackType::Audio) {
            continue;
        }
        const auto Binding = Player.Bindings.find(Track.Name);
        if (Binding == Player.Bindings.end() || !World.Resolve(Binding->second).IsValid()) {
            PLANA_LOG_WARN(
                "Sequence '{}' track '{}' moves nothing: the player's Bindings link no entity to it",
                Player.Sequence.GetPath(),
                Track.Name.GetText()
            );
        }
    }
}

void ClearSequenceLightKeys(SequenceWorld& World) {
    World.Each<world::DirectionalLightRuntimeComponent>([](world::EntityId /*Entity*/,
                                                           world::DirectionalLightRuntimeComponent& Light) {
        Light.ColorKeyed = false;
        Light.RotationKeyed = false;
    });
}

void StepPlayer(
    SequenceWorld& World,
    world::EntityId Entity,
    const std::optional<world::SequencePlayRequest>& Play,
    SequencePlayerCache& Cache
) {
    SequenceService& Sequences = World.GetResource<SequenceService>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const world::AudioClock* const Clock = World.TryGetResource<world::AudioClock>();
    const u32 SampleRate = (Clock != nullptr && Clock->SampleRate > 0u) ? Clock->SampleRate : core::AudioSampleRateHz;
    const auto& Player = World.Get<world::SequencePlayerComponent>(Entity);
    auto& Run = World.Get<world::SequencePlayerRuntimeComponent>(Entity);
    const std::shared_ptr<const SequenceDescription> Loaded =
        Player.Sequence.IsSet() ? Sequences.GetSequences().Get(Player.Sequence.GetPath()) : nullptr;
    SyncLoadedSequence(Player, Cache, Loaded, Audio);
    if (Loaded == nullptr) {
        GiveBackViewCamera(World, Cache);
        Run.ClipsReady = false;
        return;
    }
    if (!Play.has_value() && Player.PlayOnStart && !Run.Started) {
        Run.Started = true;  // From the time it holds (0 when new), without a seek's cut.
        Run.Playing = true;
        WarnUnboundTracks(World, Player, *Loaded);
    }
    if (Play.has_value() && (Play->TimeSec.has_value() || !Run.Started)) {
        WarnUnboundTracks(World, Player, *Loaded);
    }
    std::vector<asset::AnimationAssetPtr> Clips;
    const SequenceLength Length = LoadTracks(World, *Loaded, Cache, Run, Clips);
    Run.ClipsReady = Length.ClipsReady;
    Run.AudioReady = Length.AudioReady;
    SequenceTick Tick = AdvanceSequenceClock(Run, Cache, Audio, Clock, Length, Play);
    Tick.Applied = Run.Started && (!Run.AtEnd || Loaded->HoldAtEnd);
    const PlayerTick At{
        .World = World,
        .Player = Player,
        .Anchor = World.Get<world::GlobalTransformComponent>(Entity),
        .Run = Run,
        .Cache = Cache,
        .Sequence = *Loaded,
        .Tick = Tick,
    };
    DriveTracks(At, Clips, SampleRate);
}

void StepSequences(SequenceWorld& World) {
    SequenceService& Sequences = World.GetResource<SequenceService>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();

    std::map<world::EntityId, world::SequencePlayRequest> Plays;
    for (const world::SequencePlayRequest& Play : World.TakeRequests<world::SequencePlayRequest>()) {
        const world::EntityId Target = World.Resolve(Play.Target);
        if (World.TryGet<world::SequencePlayerComponent>(Target) == nullptr) {
            PLANA_LOG_WARN("SequencePlayRequest dropped: entity {} has no SequencePlayer", Play.Target.Id.ToString());
            continue;
        }
        if (Play.TimeSec.has_value() && (!std::isfinite(*Play.TimeSec) || *Play.TimeSec < 0.0f)) {
            PLANA_LOG_WARN("SequencePlayRequest dropped: TimeSec {} is not a time from 0", *Play.TimeSec);
            continue;
        }
        Plays.insert_or_assign(Target, Play);
    }

    ClearSequenceLightKeys(World);
    std::vector<world::EntityId> PlayerEntities;
    World.Each<world::SequencePlayerComponent, world::SequencePlayerRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::SequencePlayerComponent& /*Player*/,
            world::SequencePlayerRuntimeComponent& /*Run*/) {
            PlayerEntities.push_back(Entity);
        }
    );
    std::set<world::EntityId> Alive;
    for (const world::EntityId Entity : PlayerEntities) {
        Alive.insert(Entity);
        const auto Play = Plays.find(Entity);
        auto& Run = World.Get<world::SequencePlayerRuntimeComponent>(Entity);
        const bool WasAtEnd = Run.AtEnd;
        StepPlayer(
            World,
            Entity,
            Play != Plays.end() ? std::optional<world::SequencePlayRequest>{Play->second} : std::nullopt,
            Sequences.GetPlayers()[Entity]
        );
        if (Run.AtEnd && (!WasAtEnd || Play != Plays.end())) {
            World.WriteMessage(
                world::SequenceFinishedMessage{
                    .Player = World.MakeRef(Entity),
                    .Sequence = World.Get<world::SequencePlayerComponent>(Entity).Sequence,
                }
            );
        }
    }

    auto& Players = Sequences.GetPlayers();
    for (auto It = Players.begin(); It != Players.end();) {
        if (Alive.contains(It->first)) {
            ++It;
            continue;
        }
        GiveBackViewCamera(World, It->second);
        CloseStreams(It->second, Audio);
        It = Players.erase(It);
    }
}

}  // namespace

void SequenceService::Release(audio::AudioEngine& Audio) {
    for (auto& [Entity, Player] : Players) {
        CloseStreams(Player, Audio);
    }
    Players.clear();
}

bool SequenceService::LoadsAssetsSync() const noexcept {
    return Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
}

bool SequenceLocksPlayerInput(const world::World& SourceWorld, SequenceService& Sequences) {
    bool Locked = false;
    SourceWorld.Each<world::SequencePlayerComponent, world::SequencePlayerRuntimeComponent>(
        [&](world::EntityId /*Entity*/,
            const world::SequencePlayerComponent& Player,
            const world::SequencePlayerRuntimeComponent& Run) {
            if (Locked || !Run.IsRunning() || !Player.Sequence.IsSet()) {
                return;
            }
            const std::shared_ptr<const SequenceDescription> Loaded =
                Sequences.GetSequences().Get(Player.Sequence.GetPath());
            Locked = Loaded != nullptr && Loaded->LockPlayerInput;
        }
    );
    return Locked;
}

core::Result<void> AddSequenceSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    SequenceService& Sequences
) {
    TargetWorld.SetService(Sequences);
    TargetWorld.RegisterMessage<world::SequenceFinishedMessage>();
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "runtime.sequences", .Stage = world::SystemStage::Input},
            &StepSequences,
            RuntimeWrite
        )
    );
}

}  // namespace plana::runtime
