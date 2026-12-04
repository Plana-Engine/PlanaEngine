#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <span>
#include <utility>

#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

// Records the first goal each runner enters. Goals are trigger volumes, so the physics step reports an overlap event
// when a runner's character enters one; no goal geometry is computed here.
void RecordFinishedRunners(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
    if (Context.ActiveWorld == nullptr || !Context.Physics.IsValid()) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const std::span<const physics::CollisionContactEvent> Contacts = Context.Physics.GetLastStepContacts();
    for (const physics::CollisionContactEvent& Contact : Contacts) {
        if (!Contact.IsTriggerOverlap) {
            continue;
        }
        const std::array<std::pair<world::EntityId, world::EntityId>, 2> RunnerGoalPairs{{
            {Contact.EntityA, Contact.EntityB},
            {Contact.EntityB, Contact.EntityA},
        }};
        for (const auto& [RunnerEntity, GoalEntity] : RunnerGoalPairs) {
            auto* Runner = WorldRef.TryGet<CourseRunnerComponent>(RunnerEntity);
            const auto* Goal = WorldRef.TryGet<CourseGoalComponent>(GoalEntity);
            if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
                continue;
            }
            Runner->Finished = true;
            Runner->FinishedSimTick = Step.SimTick;
            Runner->FinishedGoal = world::EntityRef{.Id = WorldRef.GetUuid(GoalEntity), .Entity = GoalEntity};
        }
    }
}

// Bursts dust under each character that just landed from a fast enough fall. Runs after the physics step, so the
// controller's grounded flag and velocity are this tick's.
void KickUpLandingDust(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& /*Step*/) {
    if (Context.ActiveWorld == nullptr) {
        return;
    }
    Context.ActiveWorld
        ->EachDeterministic<LandingDustComponent, physics::CharacterControllerComponent, world::TransformComponent>(
            [&](world::EntityId /*Entity*/,
                LandingDustComponent& Dust,
                const physics::CharacterControllerComponent& Character,
                const world::TransformComponent& Transform) {
                if (!Character.IsGrounded) {
                    // The speed at the last airborne tick is the landing speed (the grounded tick has none left).
                    Dust.FallSpeedMps = std::max(0.0f, -Character.Velocity.y);
                } else if (!Dust.WasGrounded && Dust.Enabled && Dust.FallSpeedMps >= Dust.MinFallSpeedMps) {
                    ++Dust.Landings;
                    Context.Particles.BurstAt(Dust.Emitter, Transform.Position, core::Vec3{0.0f, 1.0f, 0.0f});
                }
                Dust.WasGrounded = Character.IsGrounded;
            }
        );
}

[[nodiscard]] nlohmann::json PositionToJson(const core::WorldPosition64& Position) {
    return nlohmann::json::array({Position.X, Position.Y, Position.Z});
}

}  // namespace

const core::TypeDescriptor& CourseGoalComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseGoalComponent>(
            "CourseGoal",
            "Third-person sample course goal: the entity's trigger Collider is the area a runner must enter."
        )
            .Field("Enabled", &CourseGoalComponent::Enabled)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseRunnerComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseRunnerComponent>(
            "CourseRunner",
            "Third-person sample course runner: a character that keeps its own course result (finished, when, where)."
        )
            .Field("Enabled", &CourseRunnerComponent::Enabled)
            .Field("Finished", &CourseRunnerComponent::Finished, TelemetryFlags)
            .Field("FinishedSimTick", &CourseRunnerComponent::FinishedSimTick, TelemetryFlags)
            .Field("FinishedGoal", &CourseRunnerComponent::FinishedGoal, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LandingDustComponent::DescribeType() {
    constexpr core::FieldFlags RuntimeFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LandingDustComponent>(
            "LandingDust",
            "Third-person sample: bursts the Emitter's particles under a character that lands from a fall of at least "
            "MinFallSpeedMps."
        )
            .Field("Enabled", &LandingDustComponent::Enabled)
            .Field("Emitter", &LandingDustComponent::Emitter)
            .Field("MinFallSpeedMps", &LandingDustComponent::MinFallSpeedMps)
            .Field("WasGrounded", &LandingDustComponent::WasGrounded, RuntimeFlags)
            .Field("FallSpeedMps", &LandingDustComponent::FallSpeedMps, RuntimeFlags)
            .Field("Landings", &LandingDustComponent::Landings, RuntimeFlags)
            .Build();
    return Descriptor;
}

void ThirdPersonSampleModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<CourseGoalComponent>();
    TargetWorld.RegisterComponent<CourseRunnerComponent>();
    TargetWorld.RegisterComponent<LandingDustComponent>();
}

bool ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) {
    // PostPhysics: reads the trigger overlaps of the physics step that just ran.
    gameplay::GameSystemDescription Description{};
    Description.Name = "third_person_sample.course_goal";
    Description.Stage = gameplay::GameSystemStage::PostPhysics;
    Description.Reads = {"CourseGoal"};
    Description.Writes = {"CourseRunner"};
    Description.Run = RecordFinishedRunners;
    if (!Systems.Add(std::move(Description), OutError)) {
        return false;
    }

    // PostPhysics: reads the grounded state the physics step just produced.
    gameplay::GameSystemDescription Dust{};
    Dust.Name = "third_person_sample.landing_dust";
    Dust.Stage = gameplay::GameSystemStage::PostPhysics;
    Dust.Reads = {"CharacterController", "Transform"};
    Dust.Writes = {"LandingDust"};
    Dust.Run = KickUpLandingDust;
    return Systems.Add(std::move(Dust), OutError);
}

nlohmann::json ThirdPersonSampleModule::Inspect(const gameplay::GameModuleContext& Context) const {
    nlohmann::json Json = nlohmann::json::object();
    if (Context.ActiveWorld == nullptr) {
        return Json;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto NameOf = [&WorldRef](world::EntityId Entity) {
        const world::NameComponent* EntityName =
            Entity.IsValid() && WorldRef.IsAlive(Entity) ? WorldRef.TryGet<world::NameComponent>(Entity) : nullptr;
        return EntityName != nullptr ? EntityName->Name : std::string{};
    };

    nlohmann::json Runners = nlohmann::json::array();
    WorldRef.EachDeterministic<CourseRunnerComponent, physics::CharacterControllerComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const CourseRunnerComponent& Runner,
            const physics::CharacterControllerComponent& Character,
            const world::TransformComponent& Transform) {
            if (!Runner.Enabled) {
                return;
            }
            Runners.push_back({
                {"name", NameOf(Entity)},
                {"player_controlled", Character.PlayerControlled},
                {"position", PositionToJson(Transform.Position)},
                {"movement_state", physics::CharacterMovementStateToString(Character.State)},
                {"grounded", Character.IsGrounded},
                {"finished", Runner.Finished},
                {"finished_sim_tick", Runner.Finished ? nlohmann::json(Runner.FinishedSimTick) : nlohmann::json()},
                {"finished_goal", NameOf(Runner.FinishedGoal.Entity)},
            });
        }
    );

    nlohmann::json Goals = nlohmann::json::array();
    WorldRef.EachDeterministic<CourseGoalComponent>([&](world::EntityId Entity, const CourseGoalComponent& Goal) {
        if (Goal.Enabled) {
            Goals.push_back(NameOf(Entity));
        }
    });

    Json["runners"] = std::move(Runners);
    Json["goals"] = std::move(Goals);
    return Json;
}

}  // namespace plana::games::third_person_sample
