#pragma once

// ToonStage: one character under a choice of lights and camera views. The light turns around the character with a
// slider, which moves the shadow over the face. Every cooked humanoid model can take the character's place.

#include <string>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct ToonLight {
    core::StringId Name;
    core::Degrees Height{40.0f};
    core::Degrees Side{30.0f};
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IlluminanceLux = 90000.0f;
    core::TexturePath SkyTexturePath;
    f32 SkyLuminanceNits = 10000.0f;
    core::Degrees SkyYaw{0.0f};
    f32 Ev100 = 14.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonView {
    core::StringId Name;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{30.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonMood {
    core::StringId Name;
    f32 PupilScale = 1.0f;
    f32 EyeCatchlightStrength = 1.0f;
    f32 EyeTrembleStrength = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonPose {
    core::StringId Name;
    f32 HeadwindStrength = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonStageComponent {
    core::UiScreenPath Screen;
    std::vector<ToonLight> Lights;
    std::vector<ToonView> Views;
    std::vector<ToonMood> Moods;
    std::vector<ToonPose> Poses;
    core::PrefabPath Character;
    f32 ViewsEyeHeightM = 1.4f;
    f32 FollowPerSec = 4.0f;
    bool Placed = false;
    world::EntityRef Filmed{};
    f32 ViewScale = 1.0f;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{30.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonChoiceItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonCharacterItem {
    std::string Name;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ToonStageResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    u32 Light = 0;
    u32 View = 0;
    u32 Mood = 0;
    u32 Pose = 0;
    // Degrees that the slider adds to the side of the light, -180 to 180.
    f32 LightTurn = 0.0f;
    std::vector<ToonChoiceItem> Lights;
    std::vector<ToonChoiceItem> Views;
    std::vector<ToonChoiceItem> Moods;
    std::vector<ToonChoiceItem> Poses;
    std::vector<ToonCharacterItem> Characters;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterToonStageComponents(gameplay::GameComponentRegistrar& Components);
void RegisterToonStageSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
