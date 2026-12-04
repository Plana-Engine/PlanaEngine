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

core::RandomStream MakeTickRandom(
    const GameModuleContext& Context,
    const GameStepInfo& Step,
    const core::Uuid& Entity,
    u64 Salt
) noexcept {
    const u64 WorldSeed = Context.ActiveWorld != nullptr ? Context.ActiveWorld->GetDeterministicSeed() : 0;
    return core::RandomStream::FromKeys({WorldSeed, Step.SimTick, Entity.High, Entity.Low, Salt});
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

bool GameSystemRegistrar::Add(GameSystemDescription Description, std::string& OutError) {
    if (!Description.Name.starts_with(NamePrefix) || Description.Name.size() == NamePrefix.size()) {
        OutError = std::format("game system '{}' must be named '{}<system>'", Description.Name, NamePrefix);
        return false;
    }
    if (!Description.Run) {
        OutError = std::format("game system '{}' has no Run function", Description.Name);
        return false;
    }
    world::SystemDescription EngineDescription{};
    EngineDescription.Name = std::move(Description.Name);
    EngineDescription.Stage = ToSystemStage(Description.Stage);
    EngineDescription.After = std::move(Description.After);
    EngineDescription.Before = std::move(Description.Before);
    EngineDescription.Reads = std::move(Description.Reads);
    EngineDescription.Writes = std::move(Description.Writes);
    EngineDescription.Run = [Body = std::move(Description.Run)](world::SystemContext& RunContext) {
        if (RunContext.TargetWorld == nullptr) {
            return;
        }
        auto* const Context = RunContext.TargetWorld->TryGetResource<GameModuleContext>();
        const auto* const Step = RunContext.TargetWorld->TryGetResource<GameStepInfo>();
        if (Context == nullptr || Step == nullptr || Context->ActiveWorld == nullptr || !Context->Physics.IsValid() ||
            Step->ResolvedInput == nullptr || !(Step->DeltaSec > 0.0)) {
            return;
        }
        Body(*Context, *Step);
    };
    return Systems->AddSystem(std::move(EngineDescription), OutError);
}

nlohmann::json IGameModule::Inspect(const GameModuleContext& Context) const {
    (void)Context;
    return nlohmann::json::object();
}

}  // namespace plana::gameplay
