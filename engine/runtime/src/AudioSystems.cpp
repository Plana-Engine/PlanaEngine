#include "AudioSystems.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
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

// A paused tick (FixedTime::DeltaSec 0) mixes nothing; a single step while paused mixes exactly one tick.
void UpdateAudio(AudioUpdateWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    if (!Audio.IsInitialized()) {
        return;
    }
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    // Ticks follow the wall clock, so only a real-time tick mixes audio at the sound card's rate. Any other speed
    // (paused, slow motion, fast forward) would under- or overfill the output ring: it plays silence until real time
    // resumes. The clock and timelines advance the same either way.
    if (Audio.IsDeviceRunning()) {
        Audio.SetOutputSuspended(!Time.RealTime, audio::ComputeTargetBufferedFrames(Time.StepSec));
    }
    world::AudioClock& Clock = World.GetResource<world::AudioClock>();
    u64 Frames = Clock.TakeTickFrames(Time.DeltaSec);
    while (Frames > 0u) {
        const auto Chunk = static_cast<u32>(std::min<u64>(Frames, 1u << 16u));
        (void)Audio.ReadFrames(Chunk, {});
        Clock.Frames += Chunk;
        Frames -= Chunk;
    }
}

using FootstepsWorld = world::SystemWorld<
    world::Reads<anim::AnimationNotifyMessage, world::FootstepSoundComponent>,
    world::Writes<>,
    world::Sends<world::SoundPlayRequest>,
    world::Takes<>>;

// A footstep sound at each animated entity that puts a foot down this tick and has a FootstepSoundComponent.
void PlayFootsteps(FootstepsWorld& World) {
    for (const anim::AnimationNotifyMessage& Notify : World.ReadMessages<anim::AnimationNotifyMessage>()) {
        const auto* Footsteps = World.TryGet<world::FootstepSoundComponent>(World.Resolve(Notify.Source));
        if (Footsteps != nullptr && Footsteps->Cue.IsSet() && Notify.EventName.starts_with("Footstep")) {
            World.SendRequest(world::SoundPlayRequest{.Cue = Footsteps->Cue, .Emitter = Notify.Source});
        }
    }
}

using PlaySoundsWorld = world::SystemWorld<
    world::Reads<
        world::ActiveCamera,
        world::GlobalTransformComponent,
        world::FixedTime,
        world::ReverbZoneComponent,
        world::AmbientSoundComponent,
        physics::PhysicsWorld>,
    world::Writes<SoundPlayer, audio::AudioEngine, asset::AssetManager>,
    world::Sends<>,
    world::Takes<world::SoundPlayRequest>>;

// The encoded bytes of Sound, read once (a cooked sound is named by its manifest key, anything else is a file); empty
// when it cannot be read.
const std::vector<u8>& ReadSoundFile(SoundPlayer& Sounds, asset::AssetManager& Assets, const core::SoundPath& Sound) {
    const std::string& Path = Sound.GetPath();
    if (const auto Found = Sounds.GetFiles().find(Path); Found != Sounds.GetFiles().end()) {
        return Found->second;
    }
    std::vector<u8> Bytes;
    const std::string Cooked = Assets.ResolveCookedPath(Path);
    if (!(!Cooked.empty() && Sounds.GetVfs().ReadBytes(Cooked, Bytes)) && !Sounds.GetVfs().ReadBytes(Path, Bytes)) {
        PLANA_LOG_WARN(Runtime, "Sound '{}' not found", Path);
        Bytes.clear();
    }
    return Sounds.GetFiles().emplace(Path, std::move(Bytes)).first->second;
}

// Starts one play of a requested cue at its emitter, or in 2D (Looping: over and over); dropped (with a warning) when
// a spatial sound's emitter is gone or the cue or the file is missing.
std::optional<audio::AudioStreamHandle> StartSound(
    PlaySoundsWorld& World,
    const world::SoundPlayRequest& Request,
    bool Looping
) {
    SoundPlayer& Sounds = World.GetResource<SoundPlayer>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const auto* Emitter =
        Request.Spatial ? World.TryGet<world::GlobalTransformComponent>(World.Resolve(Request.Emitter)) : nullptr;
    if (Request.Spatial && Emitter == nullptr) {
        PLANA_LOG_WARN(Runtime, "Sound cue '{}' dropped: its emitter is gone", Request.Cue.GetPath());
        return std::nullopt;
    }
    const std::shared_ptr<const audio::SoundCueDescription> Cue = Sounds.GetCues().Get(Request.Cue.GetPath());
    if (Cue == nullptr) {
        return std::nullopt;
    }
    const audio::SoundCueChoice Choice = audio::ChooseSoundCuePlay(*Cue, Sounds.NextDraw());
    const core::SoundPath& Sound = Cue->Sounds[Choice.SoundIndex];
    const std::vector<u8>& Bytes = ReadSoundFile(Sounds, World.GetResource<asset::AssetManager>(), Sound);
    if (Bytes.empty()) {
        return std::nullopt;
    }
    core::Result<audio::AudioStreamHandle> Opened = Audio.OpenStreamFromMemory(Bytes, Sound.GetPath());
    if (!Opened) {
        PLANA_LOG_WARN(Runtime, "Sound '{}' failed to open: {}", Sound.GetPath(), Opened.error().Message);
        return std::nullopt;
    }
    if (Request.Spatial) {
        (void)Audio.SetStreamThroughEffects(*Opened);
    }
    (void)Audio.SetStreamLooping(*Opened, Looping);
    (void)Audio.Play(*Opened);
    Sounds.GetVoices().push_back(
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

// A random wait between an ambient sound's plays.
f32 DrawAmbientWait(SoundPlayer& Sounds, const world::AmbientSoundComponent& Ambient) {
    const f32 Fraction = static_cast<f32>(Sounds.NextDraw()) / static_cast<f32>(std::numeric_limits<u32>::max());
    const f32 Low = std::min(Ambient.MinIntervalSec, Ambient.MaxIntervalSec);
    return Low + (Fraction * (std::max(Ambient.MinIntervalSec, Ambient.MaxIntervalSec) - Low));
}

// Whether an ambient sound at Entity would be heard: the listener is within its cue's MaxDistanceM (with no active
// camera every sound plays centered, so every ambient sound is heard).
bool IsAmbientInRange(
    PlaySoundsWorld& World,
    world::EntityId Entity,
    const world::AmbientSoundComponent& Ambient,
    const world::GlobalTransformComponent* Listener
) {
    if (Listener == nullptr) {
        return true;
    }
    const auto* Place = World.TryGet<world::GlobalTransformComponent>(Entity);
    const std::shared_ptr<const audio::SoundCueDescription> Cue =
        World.GetResource<SoundPlayer>().GetCues().Get(Ambient.Cue.GetPath());
    if (Place == nullptr || Cue == nullptr) {
        return false;
    }
    return glm::length(core::Vec3{Place->Position.OffsetFrom(Listener->Position)}) < Cue->Attenuation.MaxDistanceM;
}

// Stops an ambient emitter's loop, if it has one.
void StopAmbientLoop(SoundPlayer& Sounds, audio::AudioEngine& Audio, AmbientEmitter& Emitter) {
    if (!Emitter.Loop.IsValid()) {
        return;
    }
    Audio.CloseStream(Emitter.Loop);
    std::erase_if(Sounds.GetVoices(), [&](const SoundVoice& Voice) {
        return Voice.Stream == Emitter.Loop;
    });
    Emitter.Loop = audio::AudioStreamHandle{};
}

// Starts and times the ambient sounds of entities with a world::AmbientSoundComponent while the listener is in their
// range (a loop starts when the listener comes into range and stops when it leaves; a recurring sound skips the plays
// that fall out of range), and stops the loops of entities that lost the component (or are gone).
void UpdateAmbientSounds(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec) {
    SoundPlayer& Sounds = World.GetResource<SoundPlayer>();
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    std::map<world::EntityId, AmbientEmitter>& Emitters = Sounds.GetAmbientEmitters();
    std::erase_if(Emitters, [&](auto& Entry) {
        if (World.TryGet<world::AmbientSoundComponent>(Entry.first) != nullptr) {
            return false;
        }
        StopAmbientLoop(Sounds, Audio, Entry.second);
        return true;
    });
    World.Each<world::AmbientSoundComponent>([&](world::EntityId Entity, const world::AmbientSoundComponent& Ambient) {
        if (!Ambient.Cue.IsSet()) {
            return;
        }
        const world::SoundPlayRequest Request{.Cue = Ambient.Cue, .Emitter = World.MakeRef(Entity)};
        const auto [Found, Added] = Emitters.try_emplace(Entity);
        AmbientEmitter& Emitter = Found->second;
        const bool InRange = IsAmbientInRange(World, Entity, Ambient, Listener);
        if (Ambient.Looping) {
            if (!InRange) {
                StopAmbientLoop(Sounds, Audio, Emitter);
            } else if (!Emitter.Loop.IsValid()) {
                Emitter.Loop = StartSound(World, Request, true).value_or(audio::AudioStreamHandle{});
            }
            return;
        }
        StopAmbientLoop(Sounds, Audio, Emitter);
        if (Added) {
            Emitter.WaitSec = DrawAmbientWait(Sounds, Ambient);
        }
        Emitter.WaitSec -= DeltaSec;
        if (Emitter.WaitSec <= 0.0f) {
            if (InRange) {
                (void)StartSound(World, Request, false);
            }
            Emitter.WaitSec += DrawAmbientWait(Sounds, Ambient);
        }
    });
}

// How long a sound takes to go fully behind a wall or come out (smooths the change so it does not click).
constexpr f32 OcclusionChangeSec = 0.15f;
// The line of sight stops this short of the emitter, so the furniture an emitter sits in (a drawer in its desk) does
// not hide it.
constexpr f64 OcclusionEmitterClearanceM = 0.5;
// The cutoff of a sound in the open: above what anyone hears, so the filter changes nothing.
constexpr f32 OpenLowPassHz = 20000.0f;

// Whether something solid (static world or a prop, not a character) stands between the listener and the emitter.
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
            .LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld) |
                physics::LayerBit(physics::PhysicsLayer::DynamicProp),
            .IgnoreEntity1 = EmitterEntity,
        }
    );
    return Hit.Hit;
}

// How long the room reverb takes to come in or fade out when the camera crosses into or out of a zone.
constexpr f32 ReverbChangeSec = 0.3f;

// The smallest reverb zone whose box holds Listener, or null.
const world::ReverbZoneComponent* FindReverbZone(PlaySoundsWorld& World, const core::WorldPosition64& Listener) {
    const world::ReverbZoneComponent* Found = nullptr;
    f32 FoundVolume = 0.0f;
    World.Each<world::ReverbZoneComponent, world::GlobalTransformComponent>(
        [&](world::EntityId /*Entity*/,
            const world::ReverbZoneComponent& Zone,
            const world::GlobalTransformComponent& Place) {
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

// Moves the room reverb toward the zone the camera is in (dry outside every zone).
void UpdateRoomReverb(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec) {
    SoundPlayer& Sounds = World.GetResource<SoundPlayer>();
    const world::ReverbZoneComponent* Zone = Listener != nullptr ? FindReverbZone(World, Listener->Position) : nullptr;
    f32 TargetWet = 0.0f;
    if (Zone != nullptr) {
        TargetWet = audio::DecibelsToGain(Zone->WetDb);
        Sounds.GetReverbDecaySec() = Zone->DecaySec;
    }
    f32& Wet = Sounds.GetReverbWetGain();
    const f32 Step = DeltaSec / ReverbChangeSec;
    Wet = TargetWet > Wet ? std::min(TargetWet, Wet + Step) : std::max(TargetWet, Wet - Step);
    World.GetResource<audio::AudioEngine>().SetEffectsReverb(Sounds.GetReverbDecaySec(), Wet);
}

// Starts the tick's sounds, then places every playing sound around the active camera (with no active camera they play
// centered at full volume), muffles the ones behind a wall and closes the ones that played to their end.
void PlaySounds(PlaySoundsWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    if (!Audio.IsInitialized()) {
        (void)World.TakeRequests<world::SoundPlayRequest>();
        return;
    }
    for (const world::SoundPlayRequest& Request : World.TakeRequests<world::SoundPlayRequest>()) {
        (void)StartSound(World, Request, false);
    }
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Listener =
        CameraEntity.IsValid() ? World.TryGet<world::GlobalTransformComponent>(CameraEntity) : nullptr;
    const physics::PhysicsWorld* Physics = World.TryGetResource<physics::PhysicsWorld>();
    const auto DeltaSec = static_cast<f32>(World.GetResource<world::FixedTime>().DeltaSec);
    UpdateAmbientSounds(World, Listener, DeltaSec);
    UpdateRoomReverb(World, Listener, DeltaSec);
    const f32 OcclusionStep = DeltaSec / OcclusionChangeSec;
    std::vector<SoundVoice>& Voices = World.GetResource<SoundPlayer>().GetVoices();
    std::erase_if(Voices, [&](SoundVoice& Voice) {
        if (Audio.IsAtEnd(Voice.Stream)) {
            Audio.CloseStream(Voice.Stream);
            return true;
        }
        if (!Voice.Spatial) {
            (void)Audio.SetStreamMix(Voice.Stream, Voice.VolumeGain, 0.0f);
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
            const f32 Target = Behind ? 1.0f : 0.0f;
            const f32 Before = Voice.Occlusion;
            Voice.Occlusion =
                Target > Before ? std::min(Target, Before + OcclusionStep) : std::max(Target, Before - OcclusionStep);
            if (Voice.Occlusion > 0.0f || Before > 0.0f) {
                // Between the open and the occluded cutoff on a log scale, as pitch is heard.
                const f32 CutoffHz = OpenLowPassHz * std::pow(Voice.OccludedLowPassHz / OpenLowPassHz, Voice.Occlusion);
                (void)Audio.SetStreamLowPass(Voice.Stream, CutoffHz);
            }
        }
        const f32 OcclusionGain = 1.0f + (Voice.Occlusion * (Voice.OccludedGain - 1.0f));
        (void)Audio.SetStreamMix(Voice.Stream, Mix.Gain * Voice.VolumeGain * OcclusionGain, Mix.Pan);
        return false;
    });
}

}  // namespace

u32 SoundPlayer::NextDraw() noexcept {
    // A counter through a 32-bit integer hash (lowbias32): well spread draws in the same order on every run.
    u32 Value = ++DrawCount;
    Value ^= Value >> 16u;
    Value *= 0x7FEB352Du;
    Value ^= Value >> 15u;
    Value *= 0x846CA68Bu;
    Value ^= Value >> 16u;
    return Value;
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
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem({.Name = "audio.update", .Stage = world::SystemStage::Input}, &UpdateAudio)
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem({.Name = "audio.footsteps", .Stage = world::SystemStage::Animation}, &PlayFootsteps)
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "audio.play_sounds", .Stage = world::SystemStage::Animation}, &PlaySounds)
    );
}

}  // namespace plana::runtime
