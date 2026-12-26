#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <optional>
#include <thread>
#include <vector>

#include "AudioSystems.h"
#include "InterpolationSystems.h"
#include "RuntimeImpl.h"
#include "SequenceSystems.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/CameraRigSystems.h"
#include "plana/gameplay/CameraShake.h"
#include "plana/gameplay/CharacterSystems.h"
#include "plana/gameplay/FollowLag.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsSystems.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render_extract/ParticleSystems.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/weather/Weather.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/WorldSystems.h"

namespace plana::runtime {

core::Result<void> Runtime::RegisterGameAndSystems(
    world::World& TargetWorld,
    world::SystemScheduler& Systems,
    gameplay::IGameModule* Module
) {
    if (Module != nullptr) {
        gameplay::GameComponentRegistrar Components(TargetWorld);
        Module->OnRegisterComponents(Components);
    }
    Systems.RemoveSystemsWithPrefix("");
    std::optional<core::Error> FirstFailure;

    const auto AddModule = [&](const core::Result<void>& Added) {
        if (!Added) {
            PLANA_LOG_ERROR("Engine system registration failed: {}", Added.error().Message);
            if (!FirstFailure) {
                FirstFailure = Added.error().WithContext("engine system registration");
            }
        }
    };
    TargetWorld.SetService(Self->Assets);
    TargetWorld.SetService(Self->Jobs);
    TargetWorld.SetService(Self->Extractor);
    AddModule(world::AddWorldSystems(Systems));
    AddModule(AddAudioSystems(Systems, TargetWorld, Self->Audio, Self->Sounds));
    AddModule(AddWeatherSounds(Systems, TargetWorld, Self->WeatherPlayer));
    AddModule(AddSequenceSystems(Systems, TargetWorld, Self->Sequences));
    AddModule(physics::AddPhysicsSystems(Systems, TargetWorld, Self->Physics));
    AddModule(gameplay::AddFollowLagSystems(Systems));
    AddModule(gameplay::AddCameraRigSystems(Systems));
    AddModule(gameplay::AddCameraShakeSystems(Systems));
    AddModule(gameplay::AddGameStateSystems(Systems));
    AddModule(gameplay::AddPlayerJoinSystems(Systems));
    AddModule(gameplay::AddInteractionSystems(Systems));
    AddModule(gameplay::AddUiActionSystems(Systems));
    AddModule(gameplay::AddSaveGameSystems(Systems));
    AddModule(gameplay::AddKinematicMoverSystems(Systems));
    AddModule(navigation::AddNavigationSystems(Systems));
    AddModule(water::AddWaterSystems(Systems, TargetWorld, Self->Water));
    AddModule(water::AddWaterContactSystems(Systems, TargetWorld));
    AddModule(weather::AddWeatherSystems(Systems));
    AddModule(ai::AddPerceptionSystems(Systems));
    AddModule(ai::AddBehaviorSystems(Systems, TargetWorld, Self->Behaviors));
    AddModule(anim::AddAnimationSystems(Systems, TargetWorld, Self->Animation));
    AddModule(gameplay::AddCharacterSystems(Systems));
    AddModule(AddInterpolationSystems(Systems));
    AddModule(render_extract::AddRenderExtractSystems(Systems));
    AddModule(render_extract::AddParticleSystems(Systems, TargetWorld, Self->Particles));

    if (Module != nullptr) {
        TargetWorld.SetService(Self->GamePhysicsService);
    } else {
        TargetWorld.RemoveResource<gameplay::GamePhysics>();
    }
    if (!FirstFailure && Module != nullptr) {
        gameplay::GameSystemRegistrar Registrar(
            Systems,
            std::format("{}.", Module->GetName()),
            std::as_const(TargetWorld).TryGetResource<gameplay::GameStateResource>()
        );
        Module->OnRegisterSystems(Registrar);
        if (const core::Result<void>& Registered = Registrar.Status(); !Registered) {
            return core::Fail(Registered.error().WithContext(
                std::format("game module '{}' did not register its systems", Module->GetName())
            ));
        }
    }

    if (FirstFailure) {
        return core::Fail(std::move(*FirstFailure));
    }
    if (core::Result<void> Built = Systems.Build(); !Built) {
        return core::Fail(std::move(Built).error().WithContext("the system schedule is invalid"));
    }
    return {};
}

}  // namespace plana::runtime
