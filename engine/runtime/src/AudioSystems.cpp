#include "AudioSystems.h"

#include <algorithm>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/AudioPacer.h"
#include "plana/world/AudioClock.h"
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
        Audio.SetOutputSuspended(!Time.RealTime, audio::AudioPacerConfig{}.TargetBufferedFrames);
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

}  // namespace

bool AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    std::string& OutError
) {
    TargetWorld.SetService(Audio);
    return Systems.AddSystem(
        world::MakeSystem({.Name = "audio.update", .Stage = world::SystemStage::Input}, &UpdateAudio),
        OutError
    );
}

}  // namespace plana::runtime
