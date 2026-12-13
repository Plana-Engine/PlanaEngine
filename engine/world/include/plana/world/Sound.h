#pragma once

// One-shot sound effects. A fixed-tick system sends a SoundPlayRequest (World::SendRequest); audio.play_sounds starts
// one of its cue's sounds (plana/audio/SoundCue.h) at its emitter on the same tick, and every tick it sits in the
// stereo field by where the emitter is from the active camera (plana/audio/SpatialMix.h). A sound follows its emitter
// and stays where it last was once the emitter is gone. Sounds are output only: nothing in the simulation reads them
// back.

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::world {

struct SoundPlayRequest {
    // What plays: the cue names its sound files, loudness and how far it carries.
    core::SoundCuePath Cue;
    // Where it plays: the entity it comes from (a door, a character's feet).
    EntityRef Emitter{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An animated entity's footsteps: audio.footsteps plays Cue at it on each Footstep notify of its animation
// (anim::AnimationNotifyMessage whose EventName starts with "Footstep", such as the locomotion graphs' FootstepLeft).
struct FootstepSoundComponent {
    core::SoundCuePath Cue;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
