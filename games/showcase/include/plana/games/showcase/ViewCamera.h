#pragma once

// ViewCamera: films a level from the places listed on the camera and glides from one to the next. The screen lists the
// views and picks one with showcase.choose_view.

#include <string>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

inline constexpr core::StringId ChooseViewAction = "showcase.choose_view"_id;

struct CameraView {
    core::StringId Name;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{35.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ViewCameraComponent {
    core::UiScreenPath Screen;
    std::vector<CameraView> Views;
    f32 FollowPerSec = 3.0f;
    bool Placed = false;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{35.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraViewItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ViewCameraResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    u32 View = 0;
    core::Vec3 Origin{0.0f, 0.0f, 0.0f};
    std::vector<CameraViewItem> Views;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterViewCameraComponents(gameplay::GameComponentRegistrar& Components);
void RegisterViewCameraSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
