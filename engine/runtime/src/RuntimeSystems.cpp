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
#include "plana/cloth/Cloth.h"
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

core::Result<void> Runtime::Impl::RegisterGameAndSystems(
    world::World& TargetWorld,
    world::SystemScheduler& TargetSystems,
    gameplay::IGameModule* Module
) {
    if (Module != nullptr) {
        gameplay::GameComponentRegistrar Components(TargetWorld);
        Module->OnRegisterComponents(Components);
    }
    TargetSystems.RemoveSystemsWithPrefix("");
    std::optional<core::Error> FirstFailure;

    const auto AddModule = [&](const core::Result<void>& Added) {
        if (!Added) {
            PLANA_LOG_ERROR("Engine system registration failed: {}", Added.error().Message);
            if (!FirstFailure) {
                FirstFailure = Added.error().WithContext("engine system registration");
            }
        }
    };
    TargetWorld.SetService(Assets);
    TargetWorld.SetService(Jobs);
    TargetWorld.SetService(Extractor);
    AddModule(world::AddWorldSystems(TargetSystems));
    AddModule(AddAudioSystems(TargetSystems, TargetWorld, Audio, Sounds));
    AddModule(AddWeatherSounds(TargetSystems, TargetWorld, WeatherPlayer));
    AddModule(AddSequenceSystems(TargetSystems, TargetWorld, Sequences));
    AddModule(physics::AddPhysicsSystems(TargetSystems, TargetWorld, Physics));
    AddModule(gameplay::AddFollowLagSystems(TargetSystems));
    AddModule(gameplay::AddCameraRigSystems(TargetSystems));
    AddModule(gameplay::AddCameraShakeSystems(TargetSystems));
    AddModule(gameplay::AddGameStateSystems(TargetSystems));
    AddModule(gameplay::AddPlayerJoinSystems(TargetSystems));
    AddModule(gameplay::AddInteractionSystems(TargetSystems));
    AddModule(gameplay::AddUiActionSystems(TargetSystems));
    AddModule(gameplay::AddSaveGameSystems(TargetSystems));
    AddModule(gameplay::AddKinematicMoverSystems(TargetSystems));
    AddModule(navigation::AddNavigationSystems(TargetSystems));
    AddModule(water::AddWaterSystems(TargetSystems, TargetWorld, Water));
    AddModule(water::AddWaterContactSystems(TargetSystems, TargetWorld));
    AddModule(water::AddWaterSpraySystems(TargetSystems, TargetWorld));
    AddModule(weather::AddWeatherSystems(TargetSystems));
    AddModule(ai::AddPerceptionSystems(TargetSystems));
    AddModule(ai::AddBehaviorSystems(TargetSystems, TargetWorld, Behaviors));
    AddModule(anim::AddAnimationSystems(TargetSystems, TargetWorld, Animation));
    AddModule(cloth::AddClothSystems(TargetSystems, TargetWorld, Cloths));
    AddModule(gameplay::AddCharacterSystems(TargetSystems));
    AddModule(AddInterpolationSystems(TargetSystems));
    AddModule(render_extract::AddRenderExtractSystems(TargetSystems));
    AddModule(render_extract::AddParticleSystems(TargetSystems, TargetWorld, Particles));

    if (Module != nullptr) {
        TargetWorld.SetService(GamePhysicsService);
    } else {
        TargetWorld.RemoveResource<gameplay::GamePhysics>();
    }
    if (!FirstFailure && Module != nullptr) {
        gameplay::GameSystemRegistrar Registrar(
            TargetSystems,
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
    if (core::Result<void> Built = TargetSystems.Build(); !Built) {
        return core::Fail(std::move(Built).error().WithContext("the system schedule is invalid"));
    }
    return {};
}

}  // namespace plana::runtime
