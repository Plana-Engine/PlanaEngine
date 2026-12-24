#pragma once

#include "plana/core/Types.h"

namespace plana::audio {

// What the player's volume settings turn up and down apart (world::SoundSettingsResource).
enum class SoundCategory : u8 {
    Effects,
    Music,
    Ambience,
    Ui,
};

}  // namespace plana::audio
