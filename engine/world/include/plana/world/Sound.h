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
    // What plays: the cue names its sound files, loudness and how far it carries.
    core::SoundCuePath Cue;
    // Where it plays: the entity it comes from (a door, a character's feet). A spatial sound whose emitter is unset or
    // gone is dropped.
    EntityRef Emitter{};
    // False: a 2D sound, which has no emitter (Emitter is not read).
    bool Spatial = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A sound that belongs to a place (a humming fridge, a dripping pipe): played at its entity for as long as it has this
// component, and only while the listener is within its cue's max distance (so a far-off loop holds no voice). Looping
// plays the cue over and over without a gap; otherwise it plays once after a random wait of
// MinIntervalSec..MaxIntervalSec, again and again.
struct AmbientSoundComponent {
    core::SoundCuePath Cue;
    bool Looping = true;
    f32 MinIntervalSec = 5.0f;
    f32 MaxIntervalSec = 15.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A room's reverb: while the active camera is inside the box (HalfExtentsM around the entity, in its axes and scaled
// by its scale, so one prefab fits rooms of any size), sound
// effects ring with a tail falling 60 dB in DecaySec, played WetDb under the dry sound. Where boxes overlap, the
// smallest wins; outside every box sounds play dry.
struct ReverbZoneComponent {
    core::Vec3 HalfExtentsM{2.0f, 2.0f, 2.0f};
    f32 DecaySec = 1.2f;
    f32 WetDb = -12.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An animated entity's footsteps: audio.footsteps plays Cue at it on each Footstep notify of its animation
// (anim::AnimationNotifyMessage whose EventName starts with "Footstep", such as the locomotion graphs' FootstepLeft).
struct FootstepSoundComponent {
    core::SoundCuePath Cue;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
