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
        case GameSystemStage::Anim:
            return world::SystemStage::Anim;
    }
    return world::SystemStage::PrePhysics;
}

GameSystemRegistrar::GameSystemRegistrar(world::SystemScheduler& InSystems, std::string InNamePrefix)
    : Systems(&InSystems)
    , NamePrefix(std::move(InNamePrefix)) {}

bool GameSystemRegistrar::Add(GameSystemDesc Desc, std::string& OutError) {
    if (!Desc.Name.starts_with(NamePrefix) || Desc.Name.size() == NamePrefix.size()) {
        OutError = std::format("game system '{}' must be named '{}<system>'", Desc.Name, NamePrefix);
        return false;
    }
    if (!Desc.Run) {
        OutError = std::format("game system '{}' has no Run function", Desc.Name);
        return false;
    }
    world::SystemDesc EngineDesc{};
    EngineDesc.Name = std::move(Desc.Name);
    EngineDesc.Stage = ToSystemStage(Desc.Stage);
    EngineDesc.After = std::move(Desc.After);
    EngineDesc.Before = std::move(Desc.Before);
    EngineDesc.Reads = std::move(Desc.Reads);
    EngineDesc.Writes = std::move(Desc.Writes);
    EngineDesc.Run = [Body = std::move(Desc.Run)](world::SystemContext& Ctx) {
        if (Ctx.TargetWorld == nullptr) {
            return;
        }
        auto* const Context = Ctx.TargetWorld->TryGetResource<GameModuleContext>();
        const auto* const Step = Ctx.TargetWorld->TryGetResource<GameStepInfo>();
        if (Context == nullptr || Step == nullptr || Context->ActiveWorld == nullptr || Context->Physics == nullptr ||
            Step->ResolvedInput == nullptr || !(Step->DeltaSeconds > 0.0)) {
            return;
        }
        Body(*Context, *Step);
    };
    return Systems->AddSystem(std::move(EngineDesc), OutError);
}

nlohmann::json IGameModule::Inspect(const GameModuleContext& Context) const {
    (void)Context;
    return nlohmann::json::object();
}

}  // namespace plana::gameplay
