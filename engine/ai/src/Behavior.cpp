#include "plana/ai/Behavior.h"

#include <algorithm>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "AiWriteKey.h"
#include "plana/ai/Perception.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/navigation/Navigation.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::ai {

core::Result<BehaviorDescription> BehaviorFormat::Parse(const core::Json& Root, std::string_view Path) {
    core::JsonObjectReader Reader(Root, std::string(Path));
    i32 SchemaVersion = 0;
    Reader.ReadRequired("schema_version", SchemaVersion);
    BehaviorDescription Behavior;
    Reader.ReadRequired("initial_state", Behavior.InitialState);
    Reader.ReadArray("transitions", Behavior.Transitions, [](core::JsonObjectReader& Item, BehaviorTransition& Out) {
        Item.ReadRequired("from", Out.From);
        Item.ReadRequired("to", Out.To);
        Item.ReadRequired("when", Out.When);
        Item.Read("after_sec", Out.AfterSec);
        Item.Read("event", Out.Event);
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != BehaviorSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}.schema_version: expected {}", Path, BehaviorSchemaVersion)
        );
    }
    if (Behavior.InitialState.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}.initial_state: must name a state", Path));
    }
    const auto IsEntered = [&Behavior](core::StringId State) {
        return State == Behavior.InitialState ||
            std::ranges::contains(Behavior.Transitions, State, &BehaviorTransition::To);
    };
    for (usize Index = 0; Index < Behavior.Transitions.size(); ++Index) {
        const BehaviorTransition& Transition = Behavior.Transitions[Index];
        if (Transition.From.IsEmpty() || Transition.To.IsEmpty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.transitions[{}]: from and to must name states", Path, Index)
            );
        }
        if (!IsEntered(Transition.From)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{}.transitions[{}].from: no transition leads to state '{}', and it is not the initial state",
                    Path,
                    Index,
                    Transition.From.GetText()
                )
            );
        }
        if (Transition.AfterSec < 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.transitions[{}].after_sec: must not be negative", Path, Index)
            );
        }
        const bool Waits =
            Transition.When == BehaviorCondition::NotSeenFor || Transition.When == BehaviorCondition::TimeInState;
        if (!Waits && Transition.AfterSec > 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{}.transitions[{}].after_sec: only NotSeenFor and TimeInState wait, {} holds at once",
                    Path,
                    Index,
                    core::EnumName(Transition.When)
                )
            );
        }
        if ((Transition.When == BehaviorCondition::Event) == Transition.Event.IsEmpty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.transitions[{}].event: an Event transition, and only one, names its event", Path, Index)
            );
        }
    }
    return Behavior;
}

void BehaviorFormat::Inspect(const Document& Behavior, core::Json& Out) {
    Out["initial_state"] = std::string(Behavior.InitialState.GetText());
    Out["transitions"] = static_cast<u64>(Behavior.Transitions.size());
}

const core::TypeDescriptor& AiControllerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AiControllerComponent>(
            "An NPC's controller: the entity it steers now (like Player.Controlled); it keeps the decisions, the "
            "controlled entity its senses and legs."
        )
            .Field("Controlled", &AiControllerComponent::Controlled)
            .Describe("Uuid of the entity this controller steers now; unset = none")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BehaviorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BehaviorComponent>(
            "Moves the AI controller through the states of a behavior file, on what its controlled entity perceives"
        )
            .Requires<AiControllerComponent>()
            .Field("Behavior", &BehaviorComponent::Behavior)
            .Describe("The .behavior.json file")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BehaviorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BehaviorRuntimeComponent>("The entity's behavior state (runtime only)")
            .Field("State", &BehaviorRuntimeComponent::State)
            .Field("StateSec", &BehaviorRuntimeComponent::StateSec)
            .Field("SinceSeenSec", &BehaviorRuntimeComponent::SinceSeenSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BehaviorEventRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BehaviorEventRequest>("An event for an entity's behavior")
            .Field("Agent", &BehaviorEventRequest::Agent)
            .Describe("Uuid of the AI controller")
            .Field("Event", &BehaviorEventRequest::Event)
            .Describe("The event's name")
            .Build();
    return Descriptor;
}

void RegisterBehaviorTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<AiControllerComponent>();
    TargetWorld.RegisterComponent<BehaviorComponent>();
    TargetWorld.RegisterComponent<BehaviorRuntimeComponent>();
    TargetWorld.RegisterRequest<BehaviorEventRequest>();
}

namespace {

using RunBehaviorsWorld = world::SystemWorld<
    world::Reads<
        AiControllerComponent,
        BehaviorComponent,
        PerceptionRuntimeComponent,
        navigation::NavigationAgentRuntimeComponent,
        world::FixedTime>,
    world::Writes<BehaviorRuntimeComponent, BehaviorService>,
    world::Sends<>,
    world::Takes<BehaviorEventRequest>>;

struct BehaviorEvent {
    world::EntityId Agent;
    core::StringId Event;
};

struct Senses {
    const PerceptionRuntimeComponent* Perception = nullptr;
    const navigation::NavigationAgentRuntimeComponent* Walk = nullptr;

    [[nodiscard]] bool SeesTarget() const {
        return Perception != nullptr && Perception->Seen.IsSet();
    }
    [[nodiscard]] bool HearsNoise() const {
        return Perception != nullptr && Perception->HeardLevelFraction > 0.0f;
    }
    [[nodiscard]] bool WalkIs(navigation::NavigationAgentStatus Status) const {
        return Walk != nullptr && Walk->Status == Status;
    }
};

bool Lasted(f32 ElapsedSec, f32 AfterSec, f32 DeltaSec) {
    return ElapsedSec >= AfterSec - 0.5f * DeltaSec;
}

bool Holds(
    const BehaviorTransition& Transition,
    const BehaviorRuntimeComponent& Behavior,
    const Senses& Entity,
    world::EntityId Agent,
    const std::vector<BehaviorEvent>& Events,
    f32 DeltaSec
) {
    switch (Transition.When) {
        case BehaviorCondition::SeesTarget:
            return Entity.SeesTarget();
        case BehaviorCondition::NotSeenFor:
            return Behavior.SinceSeenSec > 0.0f && Lasted(Behavior.SinceSeenSec, Transition.AfterSec, DeltaSec);
        case BehaviorCondition::HearsNoise:
            return Entity.HearsNoise();
        case BehaviorCondition::Arrived:
            return Entity.WalkIs(navigation::NavigationAgentStatus::Arrived);
        case BehaviorCondition::Unreachable:
            return Entity.WalkIs(navigation::NavigationAgentStatus::Unreachable);
        case BehaviorCondition::TimeInState:
            return Lasted(Behavior.StateSec, Transition.AfterSec, DeltaSec);
        case BehaviorCondition::Event:
            return std::ranges::any_of(Events, [&](const BehaviorEvent& Sent) {
                return Sent.Agent == Agent && Sent.Event == Transition.Event;
            });
    }
    return false;
}

void RunBehaviors(RunBehaviorsWorld& World) {
    std::vector<BehaviorEvent> Events;
    for (const BehaviorEventRequest& Request : World.TakeRequests<BehaviorEventRequest>()) {
        const world::EntityId Agent = World.Resolve(Request.Agent);
        if (World.TryGet<BehaviorComponent>(Agent) == nullptr) {
            PLANA_LOG_WARN("BehaviorEventRequest dropped: entity {} has no Behavior", Request.Agent.Id.ToString());
            continue;
        }
        Events.push_back({.Agent = Agent, .Event = Request.Event});
    }
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    BehaviorLibrary& Behaviors = World.GetResource<BehaviorService>().GetBehaviors();
    World.Each<AiControllerComponent, BehaviorComponent, BehaviorRuntimeComponent>(
        [&](world::EntityId Entity,
            const AiControllerComponent& Controller,
            const BehaviorComponent& Settings,
            BehaviorRuntimeComponent& Behavior) {
            const std::shared_ptr<const BehaviorDescription> Machine = Behaviors.GetOrLoad(Settings.Behavior.GetPath());
            if (Machine == nullptr) {
                return;
            }
            const world::EntityId Body = World.Resolve(Controller.Controlled);
            if (World.IsSteeredElsewhere(Entity) || World.IsSteeredElsewhere(Body)) {
                return;
            }
            const Senses EntitySenses{
                .Perception = World.TryGet<PerceptionRuntimeComponent>(Body),
                .Walk = World.TryGet<navigation::NavigationAgentRuntimeComponent>(Body),
            };
            if (Behavior.State.IsEmpty()) {
                Behavior.State = Machine->InitialState;
                Behavior.StateSec = 0.0f;
            } else {
                Behavior.StateSec += DeltaSec;
            }
            Behavior.SinceSeenSec = EntitySenses.SeesTarget() ? 0.0f : Behavior.SinceSeenSec + DeltaSec;
            for (const BehaviorTransition& Transition : Machine->Transitions) {
                if (Transition.From == Behavior.State &&
                    Holds(Transition, Behavior, EntitySenses, Entity, Events, DeltaSec)) {
                    Behavior.State = Transition.To;
                    Behavior.StateSec = 0.0f;
                    return;
                }
            }
        }
    );
}

}  // namespace

core::Result<void> AddBehaviorSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    BehaviorService& Behaviors
) {
    TargetWorld.SetService(Behaviors);
    return Systems.AddSystem(
        world::MakeSystem({.Name = "ai.run_behaviors", .Stage = world::SystemStage::Gameplay}, &RunBehaviors, AiWrite)
    );
}

}  // namespace plana::ai
