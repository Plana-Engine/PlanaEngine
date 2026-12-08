#include "plana/gameplay/GameModule.h"

#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "plana/world/World.h"

namespace plana::gameplay {

void GameInputContexts::RegisterContext(std::string Name, platform::InputContextBindings Bindings) {
    if (Map != nullptr) {
        Map->RegisterContext(std::move(Name), std::move(Bindings));
    }
}

bool GameInputContexts::HasContext(std::string_view Name) const {
    return Map != nullptr && Map->HasContext(Name);
}

void GameInputContexts::SetActiveContext(std::string_view Name) {
    if (Map != nullptr) {
        Map->SetActiveContext(Name);
    }
}

std::string GameInputContexts::GetActiveContext() const {
    return Map != nullptr ? Map->GetActiveContext() : std::string{};
}

world::SystemStage ToSystemStage(GameSystemStage Stage) noexcept {
    switch (Stage) {
        case GameSystemStage::Input:
            return world::SystemStage::Input;
        case GameSystemStage::PrePhysics:
            return world::SystemStage::PrePhysics;
        case GameSystemStage::Physics:
            return world::SystemStage::Physics;
        case GameSystemStage::TransformSync:
            return world::SystemStage::TransformSync;
        case GameSystemStage::PostPhysics:
            return world::SystemStage::PostPhysics;
        case GameSystemStage::Animation:
            return world::SystemStage::Animation;
    }
    return world::SystemStage::PrePhysics;
}

GameSystemRegistrar::GameSystemRegistrar(world::SystemScheduler& InSystems, std::string InNamePrefix)
    : Systems(&InSystems)
    , NamePrefix(std::move(InNamePrefix)) {}

bool GameSystemRegistrar::AddErased(
    GameSystemDescription Description,
    const world::SystemAccess& ReadNames,
    world::SystemAccess WriteNames,
    ErasedRun Run,
    std::string& OutError
) {
    if (!Description.Name.starts_with(NamePrefix) || Description.Name.size() == NamePrefix.size()) {
        OutError = std::format("game system '{}' must be named '{}<system>'", Description.Name, NamePrefix);
        return false;
    }
    world::SystemDescription EngineDescription{};
    EngineDescription.Name = std::move(Description.Name);
    EngineDescription.Stage = ToSystemStage(Description.Stage);
    EngineDescription.After = std::move(Description.After);
    EngineDescription.Before = std::move(Description.Before);
    // Prefabs a PrePhysics game system spawns enter at the world.apply_commands sync point, before physics.
    if (EngineDescription.Stage == world::SystemStage::PrePhysics) {
        EngineDescription.Before.emplace_back("world.apply_commands");
    }
    // Every game system gets the tick's time and input (GameWorld::GetFixedTime / GetResolvedInputActions).
    EngineDescription.Reads = ReadNames.With(world::Access<world::FixedTime, platform::ResolvedInputActions>());
    EngineDescription.Writes = std::move(WriteNames);
    EngineDescription.Run = [Body = std::move(Run)](world::SystemContext& RunContext) {
        if (RunContext.TargetWorld == nullptr) {
            return;
        }
        const world::World& ReadWorld = *RunContext.TargetWorld;
        const auto* const Context = ReadWorld.TryGetResource<GameModuleContext>();
        const auto* const Time = ReadWorld.TryGetResource<world::FixedTime>();
        const auto* const Input = ReadWorld.TryGetResource<platform::ResolvedInputActions>();
        if (Context == nullptr || Time == nullptr || Input == nullptr || !Context->Physics.IsValid() ||
            Time->IsPaused()) {
            return;
        }
        Body(*RunContext.TargetWorld, *Time, *Input, Context->Physics);
    };
    return Systems->AddSystem(std::move(EngineDescription), OutError);
}

nlohmann::json IGameModule::Inspect(const world::World& SourceWorld) const {
    (void)SourceWorld;
    return nlohmann::json::object();
}

}  // namespace plana::gameplay
