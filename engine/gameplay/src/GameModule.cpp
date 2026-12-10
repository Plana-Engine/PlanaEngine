#include "plana/gameplay/GameModule.h"

#include <format>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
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

GameSystemRegistrar::GameSystemRegistrar(world::SystemScheduler& InSystems, std::string InNamePrefix)
    : Systems(&InSystems)
    , NamePrefix(std::move(InNamePrefix)) {}

core::Result<void> GameSystemRegistrar::AddErased(
    world::SystemPlacement Placement,
    const world::SystemAccess& ReadNames,
    world::SystemAccess WriteNames,
    world::SystemAccess SendNames,
    ErasedRun Run
) {
    if (!Placement.Name.starts_with(NamePrefix) || Placement.Name.size() == NamePrefix.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("game system '{}' must be named '{}<system>'", Placement.Name, NamePrefix)
        );
    }
    // Game state changes only in fixed ticks; rendering only reads it (ARCHITECTURE.md 3.5).
    if (!world::IsFixedTickStage(Placement.Stage)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' is in the per-frame stage {}; game systems run in the fixed-tick stages "
                "Input..Animation",
                Placement.Name,
                core::EnumName(Placement.Stage)
            )
        );
    }
    world::SystemDescription EngineDescription{};
    EngineDescription.Name = std::move(Placement.Name);
    EngineDescription.Stage = Placement.Stage;
    EngineDescription.After = std::move(Placement.After);
    EngineDescription.Before = std::move(Placement.Before);
    // Prefabs a PrePhysics game system spawns enter at the world.apply_commands sync point, before physics.
    if (EngineDescription.Stage == world::SystemStage::PrePhysics) {
        EngineDescription.Before.emplace_back("world.apply_commands");
    }
    EngineDescription.Reads = ReadNames;
    EngineDescription.Writes = std::move(WriteNames);
    EngineDescription.Sends = std::move(SendNames);
    EngineDescription.Run = [Body = std::move(Run)](world::SystemContext& RunContext) {
        const auto* const Time = std::as_const(*RunContext.TargetWorld).TryGetResource<world::FixedTime>();
        if (Time == nullptr || Time->IsPaused()) {
            return;
        }
        Body(*RunContext.TargetWorld);
    };
    if (std::string Error; !Systems->AddSystem(std::move(EngineDescription), Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    return {};
}

core::Json IGameModule::Inspect(const world::World& SourceWorld) const {
    (void)SourceWorld;
    return core::Json::MakeObject();
}

}  // namespace plana::gameplay
