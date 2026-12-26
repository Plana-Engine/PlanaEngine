#pragma once

// FilmShots: the level plays as a film. Every CameraShot entity drives the camera from its start until a later shot
// starts; after the last one FilmLoop loads the scene again, so that a broken statue stands whole.

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct CameraShotComponent {
    world::EntityRef Camera{};
    f32 StartSec = 0.0f;
    f32 DurationSec = 1.0f;
    core::Vec3 FromM{0.0f};
    core::Vec3 ToM{0.0f};
    core::Vec3 LookFromM{0.0f};
    core::Vec3 LookToM{0.0f};
    core::Degrees FovFromDeg{40.0f};
    core::Degrees FovToDeg{40.0f};
    f32 FocusDistanceM = 10.0f;
    f32 ApertureFStop = 8.0f;
    f32 HandheldM = 0.012f;
    f32 ShakeStartSec = 0.0f;
    f32 ShakeM = 0.0f;
    f32 ShakeFallSec = 0.6f;
    bool Eased = true;
    f32 AgeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FilmLoopComponent {
    core::ScenePath Scene;
    core::UiScreenPath Screen;
    f32 EndSec = 10.0f;
    f32 AgeSec = 0.0f;
    bool Opened = false;
    bool Ended = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterFilmShotsComponents(gameplay::GameComponentRegistrar& Components);
void RegisterFilmShotsSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
