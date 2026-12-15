#pragma once

// One-shot sound effects. A fixed-tick system sends a SoundPlayRequest (World::SendRequest); audio.play_sounds starts
// one of its cue's sounds (plana/audio/SoundCue.h) at its emitter on the same tick, and every tick it sits in the
// stereo field by where the emitter is from the active camera (plana/audio/SpatialMix.h). A sound follows its emitter
// and stays where it last was once the emitter is gone. A request with Spatial false plays a 2D sound (a UI click, a
// stinger): centered at the cue's volume, never fading with distance or muffled by walls, and, belonging to no place,
// it plays to its end across a scene change. Sounds are output only: nothing in the simulation reads them back.

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::world {

struct SoundPlayRequest {
    core::SoundCuePath Cue;
    EntityRef Emitter{};
    bool Spatial = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AmbientSoundComponent {
    core::SoundCuePath Cue;
    bool Looping = true;
    f32 MinIntervalSec = 5.0f;
    f32 MaxIntervalSec = 15.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReverbZoneComponent {
    core::Vec3 HalfExtentsM{2.0f, 2.0f, 2.0f};
    f32 DecaySec = 1.2f;
    f32 WetDb = -12.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootstepSoundComponent {
    core::SoundCuePath Cue;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
