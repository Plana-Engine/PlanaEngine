#include "AudioSystems.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <utility>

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
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

using AudioUpdateWorld =
    world::SystemWorld<world::Reads<world::FixedTime>, world::Writes<world::AudioClock, audio::AudioEngine>>;

void UpdateAudio(AudioUpdateWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    if (!Audio.IsInitialized()) {
        return;
    }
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
    const core::Vec3 Offset{Emitter.OffsetFrom(Listener)};
    const f64 Distance = glm::length(Offset);
    if (Distance <= OcclusionEmitterClearanceM) {
        return false;
    }
    const physics::RaycastHit Hit = Physics.RaycastClosest(
        physics::RaycastQuery{
            .Origin = Listener,
            .Direction = Offset / static_cast<f32>(Distance),
            .MaxDistance = Distance - OcclusionEmitterClearanceM,
            .Filter = {
                .LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer),
                .IgnoreEntities = std::span<const world::EntityId>(&EmitterEntity, 1u),
            },
        }
    );
    return Hit.Hit;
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
    for (const world::SoundPlayRequest& Request : Requests) {
        StartSound(World, Request, false);
    }
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Listener =
        CameraEntity.IsValid() ? World.TryGet<world::GlobalTransformComponent>(CameraEntity) : nullptr;
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    UpdateAmbientSounds(World, Listener, DeltaSec);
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

std::optional<audio::AudioStreamHandle> SoundPlayer::StartSound(
    PlaySoundsWorld& World,
    const world::SoundPlayRequest& Request,
    bool Looping
) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const auto* Emitter = Request.Spatial ? World.TryGet<world::GlobalTransformComponent>(Request.Emitter) : nullptr;
    if (Request.Spatial && Emitter == nullptr) {
        PLANA_LOG_WARN("Sound cue '{}' dropped: its emitter is gone", Request.Cue.GetPath());
        return std::nullopt;
    }
    const std::shared_ptr<const audio::SoundCueDescription> Cue = Cues.GetOrLoad(Request.Cue.GetPath());
    if (Cue == nullptr) {
        return std::nullopt;
    }
    const audio::SoundCueChoice Choice = audio::ChooseSoundCuePlay(*Cue, NextDraw());
    const core::SoundPath& Sound = Cue->Sounds[Choice.SoundIndex];
    const std::vector<u8>& Bytes = GetOrLoadFile(World.GetResource<asset::AssetManager>(), Sound);
    if (Bytes.empty()) {
        return std::nullopt;
    }
    core::Result<audio::AudioStreamHandle> Opened = Audio.OpenStreamFromMemory(Bytes, Sound.GetPath());
    if (!Opened) {
        PLANA_LOG_WARN("Sound '{}' failed to open: {}", Sound.GetPath(), Opened.error().Message);
        return std::nullopt;
    }
    if (Request.Spatial) {
        Audio.SetStreamThroughEffects(*Opened);
    }
    Audio.SetStreamLooping(*Opened, Looping);
    if (!WorldSoundsHeld || !Request.Spatial) {
        Audio.Play(*Opened);
    }
    Voices.push_back(
        SoundVoice{
            .Stream = *Opened,
            .Emitter = Request.Spatial ? Request.Emitter : world::EntityRef{},
            .Spatial = Request.Spatial,
            .Position = Request.Spatial ? Emitter->Position : core::WorldPosition64{},
            .VolumeGain = audio::DecibelsToGain(Choice.VolumeDb),
            .Attenuation = Cue->Attenuation,
            .OccludedGain = audio::DecibelsToGain(Cue->OccludedVolumeDb),
            .OccludedLowPassHz = Cue->OccludedLowPassHz,
        }
    );
    return *Opened;
}

f32 SoundPlayer::DrawAmbientWait(const world::AmbientSoundComponent& Ambient) {
    const f32 Fraction = static_cast<f32>(NextDraw()) / static_cast<f32>(std::numeric_limits<u32>::max());
    const f32 Low = std::min(Ambient.MinIntervalSec, Ambient.MaxIntervalSec);
    return Low + (Fraction * (std::max(Ambient.MinIntervalSec, Ambient.MaxIntervalSec) - Low));
}

bool SoundPlayer::IsAmbientInRange(
    PlaySoundsWorld& World,
    world::EntityId Entity,
    const world::AmbientSoundComponent& Ambient,
    const world::GlobalTransformComponent* Listener
) {
    if (Listener == nullptr) {
        return true;
    }
    const auto* Place = World.TryGet<world::GlobalTransformComponent>(Entity);
    const std::shared_ptr<const audio::SoundCueDescription> Cue = Cues.GetOrLoad(Ambient.Cue.GetPath());
    if (Place == nullptr || Cue == nullptr) {
        return false;
    }
    return glm::length(core::Vec3{Place->Position.OffsetFrom(Listener->Position)}) < Cue->Attenuation.MaxDistanceM;
}

void SoundPlayer::StopAmbientLoop(audio::AudioEngine& Audio, AmbientEmitter& Emitter) {
    if (!Emitter.Loop.IsValid()) {
        return;
    }
    Audio.CloseStream(Emitter.Loop);
    std::erase_if(Voices, [&](const SoundVoice& Voice) {
        return Voice.Stream == Emitter.Loop;
    });
    Emitter.Loop = audio::AudioStreamHandle{};
}

void SoundPlayer::UpdateAmbientSounds(
    PlaySoundsWorld& World,
    const world::GlobalTransformComponent* Listener,
    f32 DeltaSec
) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    std::erase_if(AmbientEmitters, [&](auto& Entry) {
        if (World.TryGet<world::AmbientSoundComponent>(Entry.first) != nullptr) {
            return false;
        }
        StopAmbientLoop(Audio, Entry.second);
        return true;
    });
    World.Each<world::AmbientSoundComponent>([&](world::EntityId Entity, const world::AmbientSoundComponent& Ambient) {
        if (!Ambient.Cue.IsSet()) {
            return;
        }
        const world::SoundPlayRequest Request{.Cue = Ambient.Cue, .Emitter = World.MakeRef(Entity)};
        const auto [Found, Added] = AmbientEmitters.try_emplace(Entity);
        AmbientEmitter& Emitter = Found->second;
        const bool InRange = IsAmbientInRange(World, Entity, Ambient, Listener);
        if (Ambient.Looping) {
            if (!InRange) {
                StopAmbientLoop(Audio, Emitter);
            } else if (!Emitter.Loop.IsValid()) {
                Emitter.Loop = StartSound(World, Request, true).value_or(audio::AudioStreamHandle{});
            }
            return;
        }
        StopAmbientLoop(Audio, Emitter);
        if (Added) {
            Emitter.WaitSec = DrawAmbientWait(Ambient);
        }
        Emitter.WaitSec -= DeltaSec;
        if (Emitter.WaitSec <= 0.0f) {
            if (InRange) {
                StartSound(World, Request, false);
            }
            Emitter.WaitSec += DrawAmbientWait(Ambient);
        }
    });
}

void SoundPlayer::UpdateVoices(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const physics::PhysicsWorld* Physics = World.TryGetResource<physics::PhysicsWorld>();
    const f32 OcclusionStep = DeltaSec / OcclusionChangeSec;
    std::erase_if(Voices, [&](SoundVoice& Voice) {
        if (Audio.IsAtEnd(Voice.Stream)) {
            Audio.CloseStream(Voice.Stream);
            return true;
        }
        if (!Voice.Spatial) {
            Audio.SetStreamMix(Voice.Stream, Voice.VolumeGain, 0.0f);
            return false;
        }
        const world::EntityId EmitterEntity = World.Resolve(Voice.Emitter);
        if (const auto* Emitter = World.TryGet<world::GlobalTransformComponent>(EmitterEntity)) {
            Voice.Position = Emitter->Position;
        }
        audio::SpatialMix Mix{};
        if (Listener != nullptr) {
            const core::Vec3 Offset{Voice.Position.OffsetFrom(Listener->Position)};
            Mix = audio::ComputeSpatialMix(glm::inverse(Listener->Rotation) * Offset, Voice.Attenuation);
            const bool Behind =
                Physics != nullptr && IsBehindWall(*Physics, Listener->Position, Voice.Position, EmitterEntity);
            const f32 Before = Voice.Occlusion;
            Voice.Occlusion = StepToward(Before, Behind ? 1.0f : 0.0f, OcclusionStep);
            if (Voice.Occlusion > 0.0f || Before > 0.0f) {
                const f32 CutoffHz = OpenLowPassHz * std::pow(Voice.OccludedLowPassHz / OpenLowPassHz, Voice.Occlusion);
                Audio.SetStreamLowPass(Voice.Stream, CutoffHz);
            }
        }
        const f32 OcclusionGain = 1.0f + (Voice.Occlusion * (Voice.OccludedGain - 1.0f));
        Audio.SetStreamMix(Voice.Stream, Mix.Gain * Voice.VolumeGain * OcclusionGain, Mix.Pan);
        return false;
    });
}

u32 SoundPlayer::NextDraw() noexcept {
    u32 Value = ++DrawCount;
    Value ^= Value >> 16u;
    Value *= 0x7FEB352Du;
    Value ^= Value >> 15u;
    Value *= 0x846CA68Bu;
    Value ^= Value >> 16u;
    return Value;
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
    AmbientEmitters.clear();
    ReverbDecaySec = DryReverbDecaySec;
    ReverbWetGain = 0.0f;
    Files.clear();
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
        world::MakeSystem({.Name = "audio.footsteps", .Stage = world::SystemStage::Animation}, &PlayFootsteps),
        world::MakeSystem(
            {.Name = "audio.play_sounds",
             .Stage = world::SystemStage::Animation,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &PlaySounds
        ),
    });
}

}  // namespace plana::runtime
