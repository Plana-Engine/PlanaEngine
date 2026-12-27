#include "plana/gameplay/SceneLoading.h"

#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& SceneReadyMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneReadyMessage>("The scene has loaded, its first tick has run and the player sees it")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneLoadingResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneLoadingResource>("How far the scene has loaded, for the loading screen to show")
            .Field("Progress", &SceneLoadingResource::Progress)
            .Describe("0 nothing, 1 everything")
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LoadingScreenParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LoadingScreenParams>("The UI screen shown while a scene loads")
            .Field("Screen", &LoadingScreenParams::Screen)
            .Describe("Shown over everything; empty keeps the last picture until the scene is ready")
            .Field("ShowAfterSec", &LoadingScreenParams::ShowAfterSec)
            .Describe("A scene that is ready sooner shows no loading screen")
            .Range(0.0, 10.0)
            .Field("MinShownSec", &LoadingScreenParams::MinShownSec)
            .Describe("Once shown, the screen stays at least this long, so it never flashes by")
            .Range(0.0, 10.0)
            .Build();
    return Descriptor;
}

void RegisterSceneLoadingTypes(world::World& TargetWorld) {
    TargetWorld.RegisterMessage<SceneReadyMessage>();
    TargetWorld.RegisterGameResource<SceneLoadingResource>();
    TargetWorld.RegisterGameTuning<LoadingScreenParams>();
}

}  // namespace plana::gameplay
