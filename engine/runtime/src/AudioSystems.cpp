#include "AudioSystems.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <tuple>
#include <utility>

#include "RuntimeWriteKey.h"
#include "SoundFile.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/Sound.h"
#include "plana/world/SoundSettings.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

using AudioUpdateWorld = world::SystemWorld<
    world::Reads<world::FixedTime, world::SoundSettingsResource>,
    world::Writes<world::AudioClock, audio::AudioEngine>>;

[[nodiscard]] u32 NextDraw(SoundRandomState& Random) noexcept {
    u32 Value = ++Random.DrawCount;
    Value ^= Value >> 16u;
    Value *= 0x7FEB352Du;
    Value ^= Value >> 15u;
    Value *= 0x846CA68Bu;
    Value ^= Value >> 16u;
    return Value;
}

[[nodiscard]] f32 DrawAmbientWaitSec(SoundRandomState& Random, const world::AmbientSoundComponent& Ambient) {
    const f32 Fraction = static_cast<f32>(NextDraw(Random)) / static_cast<f32>(std::numeric_limits<u32>::max());
    const f32 Low = std::min(Ambient.MinIntervalSec, Ambient.MaxIntervalSec);
    return Low + (Fraction * (std::max(Ambient.MinIntervalSec, Ambient.MaxIntervalSec) - Low));
}

// A slider's position to a gain: loudness is heard closer to the square, so half way sounds about half as loud.
[[nodiscard]] f32 VolumeToGain(f32 Volume) {
    return Volume * Volume;
}

void ApplySoundSettings(const world::SoundSettingsResource& Settings, audio::AudioEngine& Audio) {
    Audio.SetMasterGain(VolumeToGain(Settings.MasterVolume));
    Audio.SetCategoryGain(audio::SoundCategory::Effects, VolumeToGain(Settings.EffectsVolume));
    Audio.SetCategoryGain(audio::SoundCategory::Music, VolumeToGain(Settings.MusicVolume));
    Audio.SetCategoryGain(audio::SoundCategory::Ambience, VolumeToGain(Settings.AmbienceVolume));
    Audio.SetCategoryGain(audio::SoundCategory::Ui, VolumeToGain(Settings.UiVolume));
    Audio.SetHeadphones(Settings.Headphones);
}

void UpdateAudio(AudioUpdateWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    if (!Audio.IsInitialized()) {
        return;
    }
    ApplySoundSettings(World.GetResource<world::SoundSettingsResource>(), Audio);
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    if (Audio.IsDeviceRunning()) {
        Audio.SetOutputSuspended(!Time.RealTime, audio::ComputeTargetBufferedFrames(Time.StepSec));
    }
    world::AudioClock& Clock = World.GetResource<world::AudioClock>();
    u64 Frames = Clock.TakeTickFrames(Time.StepSec * Time.Speed);
    while (Frames > 0u) {
        const auto Chunk = static_cast<u32>(std::min<u64>(Frames, 1u << 16u));
        Audio.ReadFrames(Chunk, {});
        Clock.Frames += Time.PausedByGame ? 0u : Chunk;
        Frames -= Chunk;
    }
}

using SoundSettingsWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<world::SoundSettingsResource>,
    world::Sends<>,
    world::Takes<world::SoundSettingsRequest>>;

void TakeSoundSettings(SoundSettingsWorld& World) {
    world::SoundSettingsResource& Settings = World.GetResource<world::SoundSettingsResource>();
    for (const world::SoundSettingsRequest& Request : World.TakeRequests<world::SoundSettingsRequest>()) {
        Settings.MasterVolume = Request.MasterVolume.value_or(Settings.MasterVolume);
        Settings.MusicVolume = Request.MusicVolume.value_or(Settings.MusicVolume);
        Settings.EffectsVolume = Request.EffectsVolume.value_or(Settings.EffectsVolume);
        Settings.AmbienceVolume = Request.AmbienceVolume.value_or(Settings.AmbienceVolume);
        Settings.UiVolume = Request.UiVolume.value_or(Settings.UiVolume);
        Settings.Headphones = Request.Headphones.value_or(Settings.Headphones);
    }
}

using FootstepsWorld = world::SystemWorld<
    world::Reads<anim::AnimationNotifyMessage, world::FootstepSoundComponent>,
    world::Writes<>,
    world::Sends<world::SoundPlayRequest>,
    world::Takes<>>;

void PlayFootsteps(FootstepsWorld& World) {
    for (const anim::AnimationNotifyMessage& Notify : World.ReadMessages<anim::AnimationNotifyMessage>()) {
        const auto* Footsteps = World.TryGet<world::FootstepSoundComponent>(Notify.Source);
        if (Footsteps != nullptr && Footsteps->Cue.IsSet() && Notify.EventName.GetText().starts_with("Footstep")) {
            World.SendRequest(world::SoundPlayRequest{.Cue = Footsteps->Cue, .Emitter = Notify.Source});
        }
    }
}

[[nodiscard]] f32 StepToward(f32 Value, f32 Target, f32 Step) {
    return Value + std::clamp(Target - Value, -Step, Step);
}

constexpr f32 OcclusionChangeSec = 0.15f;
constexpr f64 OcclusionEmitterClearanceM = 0.5;
constexpr f32 OpenLowPassHz = 20000.0f;

bool IsBehindWall(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& Listener,
    const core::WorldPosition64& Emitter,
    world::EntityId EmitterEntity
) {
    const physics::RaycastHit Hit = Physics.RaycastClosest(
        physics::RaycastQuery::Between(
            Listener,
            Emitter,
            OcclusionEmitterClearanceM,
            {
                .LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer),
                .IgnoreEntities = std::span<const world::EntityId>(&EmitterEntity, 1u),
            }
        )
    );
    return Hit.Hit;
}

[[nodiscard]] audio::SpatialMix MixAtListener(
    const world::GlobalTransformComponent* Listener,
    const core::WorldPosition64& Position,
    const audio::SpatialAttenuation& Attenuation
) {
    if (Listener == nullptr) {
        return {};
    }
    const core::Vec3 Offset{Position.OffsetFrom(Listener->Position)};
    return audio::ComputeSpatialMix(glm::inverse(Listener->Rotation) * Offset, Attenuation);
}

// A playing sound gives way only to a clearly louder one, so that sounds of equal loudness do not cut each other off.
constexpr f32 LouderToReplace = 1.25f;

[[nodiscard]] bool GivesWayTo(const SoundRank& Playing, const SoundRank& Starting) {
    if (Playing.Priority != Starting.Priority) {
        return Playing.Priority < Starting.Priority;
    }
    return Playing.Loudness * LouderToReplace < Starting.Loudness;
}

[[nodiscard]] bool RanksBelow(const SoundRank& Left, const SoundRank& Right) {
    return std::tie(Left.Priority, Left.Loudness) < std::tie(Right.Priority, Right.Loudness);
}

constexpr f32 ReverbChangeSec = 0.3f;

const world::ReverbZoneComponent* FindReverbZone(PlaySoundsWorld& World, const core::WorldPosition64& Listener) {
    const world::ReverbZoneComponent* Found = nullptr;
    f32 FoundVolume = 0.0f;
    World.Each<world::ReverbZoneComponent, world::GlobalTransformComponent>(
        [&](world::EntityId, const world::ReverbZoneComponent& Zone, const world::GlobalTransformComponent& Place) {
            const core::Vec3 Local =
                (glm::inverse(Place.Rotation) * core::Vec3{Listener.OffsetFrom(Place.Position)}) / Place.Scale;
            const bool Inside = std::abs(Local.x) <= Zone.HalfExtentsM.x && std::abs(Local.y) <= Zone.HalfExtentsM.y &&
                std::abs(Local.z) <= Zone.HalfExtentsM.z;
            const core::Vec3 WorldHalfExtents = Zone.HalfExtentsM * Place.Scale;
            const f32 Volume = WorldHalfExtents.x * WorldHalfExtents.y * WorldHalfExtents.z;
            if (Inside && (Found == nullptr || Volume < FoundVolume)) {
                Found = &Zone;
                FoundVolume = Volume;
            }
        }
    );
    return Found;
}

void PlaySounds(PlaySoundsWorld& World) {
    World.GetResource<SoundPlayer>().Step(World);
}

}  // namespace

void SoundPlayer::Step(PlaySoundsWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const std::vector<world::SoundPlayRequest> Requests = World.TakeRequests<world::SoundPlayRequest>();
    if (!Audio.IsInitialized()) {
        return;
    }
    HoldWorldSounds(Audio, World.GetResource<world::FixedTime>().PausedByGame);
    CloseEndedVoices(Audio);
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Listener =
        CameraEntity.IsValid() ? World.TryGet<world::GlobalTransformComponent>(CameraEntity) : nullptr;
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    std::vector<SoundStart> Starts;
    for (const world::SoundPlayRequest& Request : Requests) {
        AddStart(World, Request, false, Listener, Starts);
    }
    StopUnheardLoops(World, Listener);
    UpdateAmbientSounds(World, Listener, DeltaSec, Starts);
    StartLoudestFirst(World, std::move(Starts));
    const world::ReverbZoneComponent* Zone = Listener != nullptr ? FindReverbZone(World, Listener->Position) : nullptr;
    UpdateReverb(Audio, Zone, DeltaSec);
    UpdateVoices(World, Listener, DeltaSec);
}

void SoundPlayer::HoldWorldSounds(audio::AudioEngine& Audio, bool Held) {
    if (std::exchange(WorldSoundsHeld, Held) == Held) {
        return;
    }
    for (const SoundVoice& Voice : Voices) {
        if (!Voice.Spatial) {
            continue;
        }
        if (Held) {
            Audio.Pause(Voice.Stream);
        } else {
            Audio.Play(Voice.Stream);
        }
    }
}

const std::vector<u8>& SoundPlayer::GetOrLoadFile(const asset::AssetManager& Assets, const core::SoundPath& Sound) {
    // A sound cooked again has a new cooked path, so its old bytes are not found.
    const std::string Cooked = Assets.ResolveCookedPath(Sound.GetPath());
    const auto [Found, IsNew] = Files.try_emplace(Cooked.empty() ? Sound.GetPath() : Cooked);
    if (IsNew) {
        if (core::Result<std::vector<u8>> Bytes = ReadSoundFile(Vfs, Assets, Sound)) {
            Found->second = *std::move(Bytes);
        } else {
            PLANA_LOG_WARN("Sound did not load: {}", Bytes.error().Message);
        }
    }
    return Found->second;
}

void SoundPlayer::CloseEndedVoices(audio::AudioEngine& Audio) {
    std::erase_if(Voices, [&](const SoundVoice& Voice) {
        if (!Audio.IsAtEnd(Voice.Stream)) {
            return false;
        }
        Audio.CloseStream(Voice.Stream);
        return true;
    });
}

void SoundPlayer::AddStart(
    PlaySoundsWorld& World,
    const world::SoundPlayRequest& Request,
    bool Looping,
    const world::GlobalTransformComponent* Listener,
    std::vector<SoundStart>& Starts
) {
    const auto* Emitter = Request.Spatial ? World.TryGet<world::GlobalTransformComponent>(Request.Emitter) : nullptr;
    if (Request.Spatial && Emitter == nullptr) {
        PLANA_LOG_WARN("Sound cue '{}' dropped: its emitter is gone", Request.Cue.GetPath());
        return;
    }
    std::shared_ptr<const audio::SoundCueDescription> Cue = Cues.GetOrLoad(Request.Cue.GetPath());
    if (Cue == nullptr) {
        return;
    }
    const core::WorldPosition64 Position = Request.Spatial ? Emitter->Position : core::WorldPosition64{};
    const f32 DistanceGain = Request.Spatial ? MixAtListener(Listener, Position, Cue->Attenuation).Gain : 1.0f;
    if (DistanceGain <= 0.0f) {
        return;
    }
    const SoundRank Rank{
        .Priority = Cue->Priority,
        .Loudness = DistanceGain * audio::DecibelsToGain(Cue->VolumeDb + Request.VolumeDb),
    };
    Starts.push_back(
        SoundStart{
            .Request = Request,
            .Looping = Looping,
            .Cue = std::move(Cue),
            .Position = Position,
            .Rank = Rank,
        }
    );
}

bool SoundPlayer::MakeRoomFor(const SoundStart& Start, audio::AudioEngine& Audio) {
    const auto IsSameCue = [&](const SoundVoice& Voice) {
        return Voice.Cue == Start.Request.Cue;
    };
    const bool CueIsFull =
        std::ranges::count_if(Voices, IsSameCue) >= static_cast<std::ptrdiff_t>(Start.Cue->MaxVoices);
    if (!CueIsFull && Voices.size() < MaxVoices) {
        return true;
    }
    auto Weakest = Voices.end();
    for (auto Voice = Voices.begin(); Voice != Voices.end(); ++Voice) {
        if ((!CueIsFull || IsSameCue(*Voice)) && (Weakest == Voices.end() || RanksBelow(Voice->Rank, Weakest->Rank))) {
            Weakest = Voice;
        }
    }
    if (Weakest == Voices.end() || !GivesWayTo(Weakest->Rank, Start.Rank)) {
        return false;
    }
    Audio.CloseStream(Weakest->Stream);
    Voices.erase(Weakest);
    return true;
}

void SoundPlayer::StartLoudestFirst(PlaySoundsWorld& World, std::vector<SoundStart> Starts) {
    std::ranges::stable_sort(Starts, [](const SoundStart& Left, const SoundStart& Right) {
        return RanksBelow(Right.Rank, Left.Rank);
    });
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    for (const SoundStart& Start : Starts) {
        if (MakeRoomFor(Start, Audio)) {
            StartSound(World, Start);
        } else if (!Start.Looping) {
            ++LimitedCount;
        }
    }
}

void SoundPlayer::StartSound(PlaySoundsWorld& World, const SoundStart& Start) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const world::SoundPlayRequest& Request = Start.Request;
    const audio::SoundCueDescription& Cue = *Start.Cue;
    const audio::SoundCueChoice Choice =
        audio::ChooseSoundCuePlay(Cue, NextDraw(World.GetResource<SoundRandomState>()));
    const core::SoundPath& Sound = Cue.Sounds[Choice.SoundIndex];
    const std::vector<u8>& Bytes = GetOrLoadFile(World.GetResource<asset::AssetManager>(), Sound);
    if (Bytes.empty()) {
        return;
    }
    const core::Result<audio::AudioStreamHandle> Opened =
        Audio.OpenStreamFromMemory(Bytes, Cue.Category, Sound.GetPath());
    if (!Opened) {
        PLANA_LOG_WARN("Sound '{}' failed to open: {}", Sound.GetPath(), Opened.error().Message);
        return;
    }
    if (Request.Spatial) {
        Audio.SetStreamThroughEffects(*Opened);
    }
    Audio.SetStreamLooping(*Opened, Start.Looping);
    if (!WorldSoundsHeld || !Request.Spatial) {
        Audio.Play(*Opened);
    }
    Voices.push_back(
        SoundVoice{
            .Stream = *Opened,
            .Cue = Request.Cue,
            .Rank = Start.Rank,
            .Looping = Start.Looping,
            .Emitter = Request.Spatial ? Request.Emitter : world::EntityRef{},
            .Spatial = Request.Spatial,
            .Position = Start.Position,
            .VolumeGain = audio::DecibelsToGain(Choice.VolumeDb + Request.VolumeDb),
            .RankGain = audio::DecibelsToGain(Cue.VolumeDb + Request.VolumeDb),
            .Attenuation = Cue.Attenuation,
            .OccludedGain = audio::DecibelsToGain(Cue.OccludedVolumeDb),
            .OccludedLowPassHz = Cue.OccludedLowPassHz,
        }
    );
}

void SoundPlayer::StopUnheardLoops(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    std::erase_if(Voices, [&](const SoundVoice& Voice) {
        if (!Voice.Looping) {
            return false;
        }
        const world::EntityId Entity = World.Resolve(Voice.Emitter);
        const auto* Ambient = World.TryGet<world::AmbientSoundComponent>(Entity);
        const auto* Place = World.TryGet<world::GlobalTransformComponent>(Entity);
        if (Ambient != nullptr && Ambient->Looping && Ambient->Cue == Voice.Cue && Place != nullptr &&
            MixAtListener(Listener, Place->Position, Voice.Attenuation).Gain > 0.0f) {
            return false;
        }
        Audio.CloseStream(Voice.Stream);
        return true;
    });
}

void SoundPlayer::UpdateAmbientSounds(
    PlaySoundsWorld& World,
    const world::GlobalTransformComponent* Listener,
    f32 DeltaSec,
    std::vector<SoundStart>& Starts
) {
    auto& Random = World.GetResource<SoundRandomState>();
    World.Each<world::AmbientSoundComponent, world::AmbientSoundRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::AmbientSoundComponent& Ambient,
            world::AmbientSoundRuntimeComponent& Run) {
            if (Ambient.Looping) {
                Run.WaitSec.reset();
            }
            if (!Ambient.Cue.IsSet()) {
                return;
            }
            const world::SoundPlayRequest Request{.Cue = Ambient.Cue, .Emitter = World.MakeRef(Entity)};
            if (Ambient.Looping) {
                const bool Playing = std::ranges::any_of(Voices, [&](const SoundVoice& Voice) {
                    return Voice.Looping && Voice.Emitter.Id == Request.Emitter.Id;
                });
                if (!Playing) {
                    AddStart(World, Request, true, Listener, Starts);
                }
                return;
            }
            f32 WaitSec = Run.WaitSec.value_or(0.0f);
            if (!Run.WaitSec.has_value()) {
                WaitSec = DrawAmbientWaitSec(Random, Ambient);
            }
            WaitSec -= DeltaSec;
            if (WaitSec <= 0.0f) {
                AddStart(World, Request, false, Listener, Starts);
                WaitSec += DrawAmbientWaitSec(Random, Ambient);
            }
            Run.WaitSec = WaitSec;
        }
    );
}

void SoundPlayer::UpdateVoices(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const physics::PhysicsWorld* Physics = World.TryGetResource<physics::PhysicsWorld>();
    const f32 OcclusionStep = DeltaSec / OcclusionChangeSec;
    for (SoundVoice& Voice : Voices) {
        if (!Voice.Spatial) {
            Audio.SetStreamMix(Voice.Stream, {.Gain = Voice.VolumeGain});
            continue;
        }
        const world::EntityId EmitterEntity = World.Resolve(Voice.Emitter);
        if (const auto* Emitter = World.TryGet<world::GlobalTransformComponent>(EmitterEntity)) {
            Voice.Position = Emitter->Position;
        }
        const audio::SpatialMix Mix = MixAtListener(Listener, Voice.Position, Voice.Attenuation);
        Voice.Rank.Loudness = Mix.Gain * Voice.RankGain;
        if (Listener != nullptr && Mix.Gain > 0.0f) {
            const bool Behind =
                Physics != nullptr && IsBehindWall(*Physics, Listener->Position, Voice.Position, EmitterEntity);
            const f32 Target = Behind ? 1.0f : 0.0f;
            const f32 Before = Voice.Occlusion.value_or(Target);
            const f32 Now = StepToward(Before, Target, OcclusionStep);
            Voice.Occlusion = Now;
            if (Now > 0.0f || Before > 0.0f) {
                const f32 CutoffHz = OpenLowPassHz * std::pow(Voice.OccludedLowPassHz / OpenLowPassHz, Now);
                Audio.SetStreamLowPass(Voice.Stream, CutoffHz);
            }
        }
        const f32 OcclusionGain = 1.0f + (Voice.Occlusion.value_or(0.0f) * (Voice.OccludedGain - 1.0f));
        Audio.SetStreamMix(
            Voice.Stream,
            {.Gain = Mix.Gain * Voice.VolumeGain * OcclusionGain, .Direction = Mix.Direction}
        );
    }
}

core::Json SoundPlayer::Inspect() const {
    return core::Json{
        {"playing", Voices.size()},
        {"max", MaxVoices},
        {"requests_over_limit", LimitedCount},
    };
}

void SoundPlayer::UpdateReverb(audio::AudioEngine& Audio, const world::ReverbZoneComponent* Zone, f32 DeltaSec) {
    f32 TargetWetGain = 0.0f;
    if (Zone != nullptr) {
        TargetWetGain = audio::DecibelsToGain(Zone->WetDb);
        ReverbDecaySec = Zone->DecaySec;
    }
    ReverbWetGain = StepToward(ReverbWetGain, TargetWetGain, DeltaSec / ReverbChangeSec);
    Audio.SetEffectsReverb(ReverbDecaySec, ReverbWetGain);
}

void SoundPlayer::Release(audio::AudioEngine& Audio) {
    ReleaseVoices(Audio, false);
}

void SoundPlayer::ReleaseScene(audio::AudioEngine& Audio) {
    ReleaseVoices(Audio, true);
}

void SoundPlayer::ReleaseVoices(audio::AudioEngine& Audio, bool Keep2D) {
    std::erase_if(Voices, [&](const SoundVoice& Voice) {
        if (Keep2D && !Voice.Spatial) {
            return false;
        }
        Audio.CloseStream(Voice.Stream);
        return true;
    });
    ReverbDecaySec = DryReverbDecaySec;
    ReverbWetGain = 0.0f;
    Files.clear();
}

void RegisterSoundTypes(world::World& TargetWorld) {
    TargetWorld.SetResource(SoundRandomState{});
    TargetWorld.SetResource(world::SoundSettingsResource{});
    TargetWorld.RegisterRequest<world::SoundSettingsRequest>();
}

core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    SoundPlayer& Sounds
) {
    TargetWorld.SetService(Audio);
    TargetWorld.SetService(Sounds);
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "audio.update", .Stage = world::SystemStage::Input, .InPause = world::WhilePaused::RunsInAnyPause},
            &UpdateAudio
        ),
        world::MakeSystem(
            {.Name = "audio.sound_settings",
             .Stage = world::SystemStage::StateTransition,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &TakeSoundSettings,
            RuntimeWrite
        ),
        world::MakeSystem({.Name = "audio.footsteps", .Stage = world::SystemStage::Animation}, &PlayFootsteps),
        world::MakeSystem(
            {.Name = "audio.play_sounds",
             .Stage = world::SystemStage::Animation,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &PlaySounds,
            RuntimeWrite
        ),
    });
}

}  // namespace plana::runtime
