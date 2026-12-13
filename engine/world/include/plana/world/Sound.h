#pragma once

// One-shot sound effects. A fixed-tick system sends a SoundPlayRequest (World::SendRequest); audio.play_sounds starts
// the sound at its emitter on the same tick, and every tick it sits in the stereo field by where the emitter is from
// the active camera (plana/audio/SpatialMix.h). A sound follows its emitter and stays where it last was once the
// emitter is gone. Sounds are output only: nothing in the simulation reads them back.

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::world {

struct SoundPlayRequest {
    // The sound file (a cooked .paudio, or a WAV, FLAC or MP3).
    core::SoundPath Sound;
    // Where it plays: the entity it comes from (a door, a character's feet).
    EntityRef Emitter{};
    // Loudness on top of the file's own, in decibels (0 = as recorded).
    f32 VolumeDb = 0.0f;
    // Full volume up to MinDistanceM, silent from MaxDistanceM (audio::SpatialAttenuation).
    f32 MinDistanceM = 1.0f;
    f32 MaxDistanceM = 30.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
