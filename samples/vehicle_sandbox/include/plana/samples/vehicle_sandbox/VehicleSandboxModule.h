#pragma once

#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/samples/vehicle_sandbox/VehicleGameplayComponents.h"

namespace plana::samples::vehicle_sandbox {

// Content-layer gameplay module encapsulating all vehicle gameplay rules:
// - Character enter/drive/exit state machine & capsule-sweep safe door exit
// - OnFoot <-> Vehicle input context & camera profile switching
// - GTA-style arcade acceleration/braking/turn/yaw stability assists
// - High-speed vehicle OBB vs pedestrian Ragdoll triggering
// - Seated driving animation state override & steering-wheel Hand IK target computation
class VehicleSandboxModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "VehicleSandbox";
    }

    void OnRegisterComponents(world::World& TargetWorld) override;
    bool OnInitialize(gameplay::GameModuleContext& Context) override;
    void OnSceneLoaded(gameplay::GameModuleContext& Context) override;
    void OnStage(
        gameplay::GameStage Stage,
        gameplay::GameModuleContext& Context,
        const gameplay::GameStepInfo& Step
    ) override;
    void OnShutdown(gameplay::GameModuleContext& Context) override;

    [[nodiscard]] VehicleGameplayTuningStore& GetTuning() noexcept {
        return GameplayTuning;
    }
    [[nodiscard]] const VehicleGameplayTuningStore& GetTuning() const noexcept {
        return GameplayTuning;
    }

private:
    void RegisterVehicleInputContext(platform::InputActionMap& InputActions) const;
    void SyncInputContextForPlayer(world::World& ActiveWorld, platform::InputActionMap& InputActions) const;
    void HandleInputStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePrePhysicsStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePostPhysicsStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);
    void HandlePreAnimStage(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step);

    VehicleGameplayTuningStore GameplayTuning;
};

}  // namespace plana::samples::vehicle_sandbox
