#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/games/vehicle_sandbox/VehicleGameplayComponents.h"

namespace plana::games::vehicle_sandbox {

// Content-layer gameplay module encapsulating all vehicle gameplay rules:
// - Character enter/drive/exit state machine & capsule-sweep safe door exit
// - OnFoot <-> Vehicle input context & camera profile switching
// - GTA-style arcade acceleration/braking/turn/yaw stability assists
// - High-speed hit knockdown: vehicle OBB vs pedestrian capsule and solver contacts request Ragdoll activation
// - Seated driving animation state override & steering-wheel Hand IK target computation
class VehicleSandboxModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "VehicleSandbox";
    }
    [[nodiscard]] std::string_view GetProjectName() const noexcept override {
        return "vehicle_sandbox";
    }

    void OnRegisterComponents(world::World& TargetWorld) override;
    [[nodiscard]] bool OnInitialize(gameplay::GameModuleContext& Context) override;
    void OnSceneLoaded(gameplay::GameModuleContext& Context) override;
    [[nodiscard]] bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override;
    void OnShutdown(gameplay::GameModuleContext& Context) override;
    // Player on-foot/driving state, vehicles (speed, driver, horn) and knocked-down pedestrian count.
    [[nodiscard]] nlohmann::json Inspect(const gameplay::GameModuleContext& Context) const override;

    [[nodiscard]] VehicleGameplayTuningStore& GetTuning() noexcept {
        return GameplayTuning;
    }
    [[nodiscard]] const VehicleGameplayTuningStore& GetTuning() const noexcept {
        return GameplayTuning;
    }
    [[nodiscard]] PedestrianImpactTuningStore& GetImpactTuning() noexcept {
        return ImpactTuning;
    }
    [[nodiscard]] const PedestrianImpactTuningStore& GetImpactTuning() const noexcept {
        return ImpactTuning;
    }

private:
    void RegisterVehicleInputContext(gameplay::GameInputContexts& InputContexts) const;
    void SyncInputContextForPlayer(world::World& ActiveWorld, gameplay::GameInputContexts& InputContexts) const;
    void HandleInputStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePrePhysicsStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandleRagdollImpactStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePostPhysicsStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePreAnimationStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);

    VehicleGameplayTuningStore GameplayTuning;
    PedestrianImpactTuningStore ImpactTuning;
};

}  // namespace plana::games::vehicle_sandbox
