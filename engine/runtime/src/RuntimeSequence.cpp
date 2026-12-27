#include <algorithm>
#include <array>
#include <cmath>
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
#include "SoundFile.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

struct SequenceTick {
    f32 TimeSec = 0.0f;
    f32 PreviousTimeSec = 0.0f;
    bool Playing = false;
    bool Discontinuity = false;
    bool Applied = false;
};

struct SequencePlayerContext {
    SequenceWorld& World;
    const world::SequencePlayerComponent& Player;
    const world::GlobalTransformComponent& Anchor;
    world::SequencePlayerRuntimeComponent& Run;
    SequencePlayerCache& Cache;
    const SequenceDescription& Sequence;
    const SequenceTick& Tick;
};

[[nodiscard]] asset::AssetLoadState LoadTrackClip(
    asset::AssetManager& Assets,
    bool SyncAssets,
    const core::AnimationClipPath& Path,
    asset::AnimationLease& Lease
) {
    const asset::AssetLoadState State =
        Lease.HoldsSlot() ? Assets.GetState(Lease.Get()) : asset::AssetLoadState::Unloaded;
    if (State == asset::AssetLoadState::Unloaded) {
        Lease = SyncAssets ? Assets.LoadAnimationSync(Path.GetPath()) : Assets.LoadAnimationAsync(Path.GetPath());
    } else if (SyncAssets && State == asset::AssetLoadState::Loading) {
        Assets.Wait(Lease.Get());
    }
    return Assets.GetState(Lease.Get());
}

void CloseStreams(SequencePlayerCache& Cache, audio::AudioEngine& Audio) {
    for (SequenceTrackCache& Track : Cache.Tracks) {
        if (Track.Stream.IsValid() && Audio.IsInitialized()) {
            Audio.CloseStream(Track.Stream);
        }
    }
    Cache.Tracks.clear();
}

// Every step gives the cameras back first and takes the ones it shows again, so no way a sequence can end keeps one.
void GiveBackCameras(SequenceWorld& World) {
    World.Each<world::CameraComponent, world::CameraRuntimeComponent>(
        [](world::EntityId, world::CameraComponent& Camera, world::CameraRuntimeComponent& Run) {
            if (Run.TakenBySequence) {
                Camera.IsActive = Run.WasActiveBeforeSequence;
                Run = {};
            }
        }
    );
}

void TakeCamera(SequenceWorld& World, world::EntityId Entity) {
    auto& Camera = World.Get<world::CameraComponent>(Entity);
    auto& Run = World.Get<world::CameraRuntimeComponent>(Entity);
    if (!Run.TakenBySequence) {
        Run = {.TakenBySequence = true, .WasActiveBeforeSequence = Camera.IsActive};
        Camera.IsActive = true;
    }
}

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
    audio::AudioEngine& Audio,
    asset::AssetManager& Assets,
    const platform::VirtualFileSystem& Vfs
) {
    if (TrackCache.Stream.IsValid() || TrackCache.AudioFailed || !Audio.IsInitialized()) {
        return;
    }
    core::Result<std::vector<u8>> Bytes = ReadSoundFile(Vfs, Assets, Track.Sound);
    core::Result<audio::AudioStreamHandle> Opened = Bytes
        ? Audio.OpenStreamFromMemory(
              *std::move(Bytes),
              Track.SoundCategory.value_or(audio::SoundCategory::Music),
              Track.Sound.GetPath()
          )
        : core::Result<audio::AudioStreamHandle>(core::Fail(std::move(Bytes).error()));
    if (Opened) {
        TrackCache.Stream = *Opened;
    } else {
        TrackCache.AudioFailed = true;
        PLANA_LOG_WARN("Sequence audio '{}' failed to open: {}", Track.Sound.GetPath(), Opened.error().Message);
    }
}

struct SequenceLength {
    f32 DurationSec = 0.0f;
    bool Known = true;
    bool ClipsReady = true;
    bool ClipsLoading = false;
    bool AudioReady = true;
};

[[nodiscard]] SequenceLength LoadTracks(
    SequenceWorld& World,
    const SequenceDescription& Sequence,
    SequencePlayerCache& Cache,
    std::vector<asset::AnimationAssetPtr>& OutClips
) {
    SequenceService& Sequences = World.GetResource<SequenceService>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    SequenceLength Length{};
    OutClips.assign(Sequence.Tracks.size(), nullptr);
    for (usize Index = 0; Index < Sequence.Tracks.size(); ++Index) {
        const SequenceTrack& Track = Sequence.Tracks[Index];
        SequenceTrackCache& TrackCache = Cache.Tracks[Index];
        if (Track.Clip.IsSet()) {
            const asset::AssetLoadState State =
                LoadTrackClip(Assets, Sequences.LoadsAssetsSync(), Track.Clip, TrackCache.Clip);
            if (State == asset::AssetLoadState::Ready) {
                OutClips[Index] = Assets.TryGetAnimation(TrackCache.Clip.Get());
                Length.DurationSec = std::max(Length.DurationSec, OutClips[Index]->DurationSec);
            }
            const bool Failed = State == asset::AssetLoadState::Failed;
            if (Failed && !TrackCache.ClipFailed) {
                PLANA_LOG_ERROR(
                    "Sequence '{}' plays without its track '{}': the clip '{}' did not load",
                    Cache.Path.GetPath(),
                    Track.Name.GetText(),
                    Track.Clip.GetPath()
                );
            }
            TrackCache.ClipFailed = Failed;
            Length.ClipsReady = Length.ClipsReady && State == asset::AssetLoadState::Ready;
            Length.ClipsLoading = Length.ClipsLoading || State == asset::AssetLoadState::Loading;
        }
        if (!Track.Keys.empty()) {
            Length.DurationSec = std::max(Length.DurationSec, Track.Keys.back().TimeSec);
        }
        if (Track.Type == SequenceTrackType::Audio) {
            OpenTrackMusic(Track, TrackCache, Audio, Assets, Sequences.GetVfs());
            Length.AudioReady = Length.AudioReady && TrackCache.Stream.IsValid();
            Length.Known =
                Length.Known && (TrackCache.Stream.IsValid() || TrackCache.AudioFailed || !Audio.IsInitialized());
            if (TrackCache.Stream.IsValid()) {
                const f64 LengthSec =
                    static_cast<f64>(Audio.GetStreamLengthFrames(TrackCache.Stream)) / Audio.GetSampleRate();
                const f64 EndSec = LengthSec - static_cast<f64>(Track.OffsetSec);
                Length.DurationSec = std::max(Length.DurationSec, static_cast<f32>(std::max(0.0, EndSec)));
            }
        }
    }
    Length.Known = Length.Known && !Length.ClipsLoading;
    return Length;
}

void PauseTracks(SequencePlayerCache& Cache, audio::AudioEngine& Audio) {
    for (SequenceTrackCache& Track : Cache.Tracks) {
        if (Track.Stream.IsValid() && Track.StreamPlaying) {
            Audio.Pause(Track.Stream);
        }
        Track.StreamPlaying = false;
    }
}

// The audio clock and the music move by the same time each tick, so they stay together. The clock's own value is no
// part of a sequence's state: it counts from the start of the process.
[[nodiscard]] SequenceTick AdvanceSequenceClock(
    world::SequencePlayerRuntimeComponent& Run,
    SequencePlayerCache& Cache,
    audio::AudioEngine& Audio,
    const world::FixedTime& Time,
    const SequenceLength& Length,
    const std::optional<world::SequencePlayRequest>& Play,
    bool StartsThisTick
) {
    const bool Seeks = Play.has_value() && Play->TimeSec.has_value();
    SequenceTick Tick{.PreviousTimeSec = Run.TimeSec, .Discontinuity = Seeks};
    if (Play.has_value()) {
        Run.Started = true;
        Run.AtEnd = Run.AtEnd && !Seeks;
        Run.Playing = !Play->Paused && !Run.AtEnd;
    }
    if (Seeks) {
        Run.ExactTimeSec = static_cast<f64>(*Play->TimeSec);
        ++Run.SeekCount;
        PauseTracks(Cache, Audio);
    } else if (Run.Playing && !StartsThisTick && !Time.IsPausedByGame()) {
        Run.ExactTimeSec += Time.StepSec * Time.Speed;
    }
    Run.TimeSec = static_cast<f32>(Run.ExactTimeSec);
    Run.DurationSec = Length.DurationSec;
    if (Run.Playing && Length.Known && Run.TimeSec > Run.DurationSec) {
        Run.Playing = false;
        Run.AtEnd = true;
        Run.TimeSec = Run.DurationSec;
        Run.ExactTimeSec = static_cast<f64>(Run.DurationSec);
    }
    Tick.Playing = Run.Playing;
    Tick.TimeSec = Run.TimeSec;
    return Tick;
}

void SyncTrackMusic(
    const SequenceTrack& Track,
    const SequenceTick& Tick,
    bool TimeRuns,
    SequenceTrackCache& Cache,
    audio::AudioEngine& Audio
) {
    if (!Cache.Stream.IsValid()) {
        return;
    }
    const bool Playing = Tick.Playing && TimeRuns;
    if (Playing && !Cache.StreamPlaying) {
        const f64 AudioTime = static_cast<f64>(Tick.TimeSec) + static_cast<f64>(Track.OffsetSec);
        const u64 Frame = (AudioTime > 0.0) ? static_cast<u64>(std::llround(AudioTime * Audio.GetSampleRate())) : 0u;
        const u64 Delay = (AudioTime < 0.0) ? static_cast<u64>(std::llround(-AudioTime * Audio.GetSampleRate())) : 0u;
        Audio.SeekToFrame(Cache.Stream, Frame);
        Audio.Play(Cache.Stream, Delay);
        Cache.StreamPlaying = true;
    } else if (!Playing && Cache.StreamPlaying) {
        Audio.Pause(Cache.Stream);
        Cache.StreamPlaying = false;
    }
}

void PlaceCamera(
    const SequencePlayerContext& At,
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

[[nodiscard]] u32 CutsSinceLastTick(const SequencePlayerContext& At, const auto& CountCuts) {
    const SequenceTick& Tick = At.Tick;
    return (Tick.Playing && !Tick.Discontinuity && Tick.TimeSec > Tick.PreviousTimeSec)
        ? CountCuts(Tick.PreviousTimeSec, Tick.TimeSec)
        : 0u;
}

void DriveCameraTrack(
    const SequencePlayerContext& At,
    const SequenceTrack& Track,
    const asset::AnimationAssetPtr& Clip,
    world::EntityId CameraEntity
) {
    if (At.World.TryGet<world::CameraComponent>(CameraEntity) == nullptr) {
        return;
    }
    TakeCamera(At.World, CameraEntity);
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
    const core::Quat Orientation =
        core::QuatFromPitchYawRollDeg(glm::degrees(core::Vec3{Values[3], Values[4], Values[5]}));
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

void DriveLightTrack(
    const SequencePlayerContext& At,
    const asset::AnimationAssetData& LightClip,
    world::EntityId LightEntity
) {
    auto* const Light = At.World.TryGet<world::DirectionalLightRuntimeComponent>(LightEntity);
    if (Light == nullptr) {
        return;
    }
    std::array<f32, 3> ColorValues{};
    if (const auto Color =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "DirectionalLight.Color");
        Color && anim::SampleClipChannel(LightClip, *Color, At.Tick.TimeSec, ColorValues)) {
        Light->Color = core::Vec3{ColorValues[0], ColorValues[1], ColorValues[2]};
        Light->ColorKeyed = true;
    }
    std::array<f32, 4> RotationValues{};
    if (const auto Rotation =
            anim::FindClipChannel(LightClip, asset::AnimationTargetProperty::EntityField, "Transform.Rotation");
        Rotation && anim::SampleClipChannel(LightClip, *Rotation, At.Tick.TimeSec, RotationValues)) {
        const core::Quat Sampled{RotationValues[0], RotationValues[1], RotationValues[2], RotationValues[3]};
        if (glm::dot(Sampled, Sampled) > 1e-8f) {
            Light->Rotation = glm::normalize(Sampled);
            Light->RotationKeyed = true;
        }
    }
}

void DriveTracks(const SequencePlayerContext& At, const std::vector<asset::AnimationAssetPtr>& Clips) {
    audio::AudioEngine& Audio = At.World.GetResource<audio::AudioEngine>();
    const bool TimeRuns = !At.World.GetResource<world::FixedTime>().IsPausedByGame();
    for (usize Index = 0; Index < At.Sequence.Tracks.size(); ++Index) {
        const SequenceTrack& Track = At.Sequence.Tracks[Index];
        if (Track.Type == SequenceTrackType::Audio) {
            SyncTrackMusic(Track, At.Tick, TimeRuns, At.Cache.Tracks[Index], Audio);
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
    World.Each<world::DirectionalLightRuntimeComponent>([](world::EntityId,
                                                           world::DirectionalLightRuntimeComponent& Light) {
        Light.ColorKeyed = false;
        Light.RotationKeyed = false;
    });
}

// Another sequence plays from its own start, and until time first moves PlayOnStart still counts as it is now.
void FollowAuthoredStart(
    const world::SequencePlayerComponent& Player,
    const world::FixedTime& Time,
    world::SequencePlayerRuntimeComponent& Run
) {
    if (Run.Sequence != Player.Sequence) {
        const bool Changed = Run.Sequence.IsSet();
        const bool GoesOn = Changed && Run.Playing;
        Run = {
            .Sequence = Player.Sequence,
            .Playing = GoesOn,
            .Started = GoesOn,
            .CutCount = Run.CutCount + (Changed ? 1u : 0u),
        };
    }
    if (!Time.HasTimeMoved() && !Player.PlayOnStart && Run.SeekCount == 0u && Run.ExactTimeSec == 0.0) {
        Run.Playing = false;
        Run.Started = false;
    }
}

void StepSequencePlayer(
    SequenceWorld& World,
    world::EntityId Entity,
    const std::optional<world::SequencePlayRequest>& Play,
    SequencePlayerCache& Cache
) {
    SequenceService& Sequences = World.GetResource<SequenceService>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const auto& Player = World.Get<world::SequencePlayerComponent>(Entity);
    auto& Run = World.Get<world::SequencePlayerRuntimeComponent>(Entity);
    const std::shared_ptr<const SequenceDescription> Loaded =
        Player.Sequence.IsSet() ? Sequences.GetSequences().GetOrLoad(Player.Sequence.GetPath()) : nullptr;
    SyncLoadedSequence(Player, Cache, Loaded, Audio);
    if (Loaded == nullptr) {
        Run.ClipsReady = false;
        Run.ClipsLoading = false;
        return;
    }
    FollowAuthoredStart(Player, Time, Run);
    const bool WasStarted = Run.Started;
    const bool StartsByItself = !Play.has_value() && Player.PlayOnStart && !Run.Started;
    if (StartsByItself) {
        Run.Started = true;
        Run.Playing = true;
    }
    if (StartsByItself || (Play.has_value() && (Play->TimeSec.has_value() || !Run.Started))) {
        WarnUnboundTracks(World, Player, *Loaded);
    }
    std::vector<asset::AnimationAssetPtr> Clips;
    const SequenceLength Length = LoadTracks(World, *Loaded, Cache, Clips);
    Run.ClipsReady = Length.ClipsReady;
    Run.ClipsLoading = Length.ClipsLoading;
    Run.AudioReady = Length.AudioReady;
    SequenceTick Tick = AdvanceSequenceClock(Run, Cache, Audio, Time, Length, Play, !WasStarted);
    Tick.Applied = Run.Started && (!Run.AtEnd || Loaded->HoldAtEnd);
    const SequencePlayerContext At{
        .World = World,
        .Player = Player,
        .Anchor = World.Get<world::GlobalTransformComponent>(Entity),
        .Run = Run,
        .Cache = Cache,
        .Sequence = *Loaded,
        .Tick = Tick,
    };
    DriveTracks(At, Clips);
}

void StepSequences(SequenceWorld& World) {
    World.GetResource<SequenceService>().Step(World);
}

}  // namespace

void SequenceService::Step(SequenceWorld& World) {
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
    GiveBackCameras(World);
    std::vector<world::EntityId> PlayerEntities;
    World.Each<world::SequencePlayerComponent, world::SequencePlayerRuntimeComponent>(
        [&](world::EntityId Entity, const world::SequencePlayerComponent&, world::SequencePlayerRuntimeComponent&) {
            PlayerEntities.push_back(Entity);
        }
    );
    std::set<world::EntityId> Alive;
    for (const world::EntityId Entity : PlayerEntities) {
        Alive.insert(Entity);
        const auto Play = Plays.find(Entity);
        auto& Run = World.Get<world::SequencePlayerRuntimeComponent>(Entity);
        const bool WasAtEnd = Run.AtEnd;
        StepSequencePlayer(
            World,
            Entity,
            Play != Plays.end() ? std::optional(Play->second) : std::nullopt,
            Players[Entity]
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

    for (auto It = Players.begin(); It != Players.end();) {
        if (Alive.contains(It->first)) {
            ++It;
            continue;
        }
        CloseStreams(It->second, Audio);
        It = Players.erase(It);
    }
}

void SequenceService::Release(audio::AudioEngine& Audio) {
    for (auto& [Entity, Player] : Players) {
        CloseStreams(Player, Audio);
    }
    Players.clear();
}

bool SequenceService::LoadsAssetsSync() const noexcept {
    return Config.UsesDeterministicClock();
}

bool SequenceService::LocksPlayerInput(const world::World& SourceWorld) const {
    bool Locked = false;
    SourceWorld.Each<world::SequencePlayerComponent, world::SequencePlayerRuntimeComponent>(
        [&](world::EntityId,
            const world::SequencePlayerComponent& Player,
            const world::SequencePlayerRuntimeComponent& Run) {
            if (Locked || !Run.IsRunning() || !Player.Sequence.IsSet()) {
                return;
            }
            const std::shared_ptr<const SequenceDescription> Loaded = Sequences.Find(Player.Sequence.GetPath());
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
            {.Name = "runtime.sequences",
             .Stage = world::SystemStage::Input,
             .After = {"audio.update", "gameplay.end_player_joins", "runtime.record_tick_start_poses"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &StepSequences,
            RuntimeWrite
        )
    );
}

}  // namespace plana::runtime
