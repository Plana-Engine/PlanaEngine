#include "plana/ai/Behavior.h"

#include <cmath>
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
    std::string InitialState;
    Reader.ReadRequired("initial_state", InitialState);
    std::vector<BehaviorTransition> Transitions;
    Reader.ReadArray("transitions", Transitions, [](core::JsonObjectReader& Item, BehaviorTransition& Out) {
        std::string From;
        std::string To;
        std::string Event;
        Item.ReadRequired("from", From);
        Item.ReadRequired("to", To);
        Item.ReadRequired("when", Out.When);
        Item.Read("after_sec", Out.AfterSec);
        Item.Read("event", Event);
        Out.From = core::StringId::FromText(From);
        Out.To = core::StringId::FromText(To);
        Out.Event = core::StringId::FromText(Event);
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
    if (InitialState.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}.initial_state: must name a state", Path));
    }
    for (usize Index = 0; Index < Transitions.size(); ++Index) {
        const BehaviorTransition& Transition = Transitions[Index];
        if (Transition.From.IsEmpty() || Transition.To.IsEmpty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.transitions[{}]: from and to must name states", Path, Index)
            );
        }
        if (Transition.AfterSec < 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.transitions[{}].after_sec: must not be negative", Path, Index)
            );
        }
        const bool Waits =
            Transition.When == BehaviorCondition::LostTarget || Transition.When == BehaviorCondition::TimeInState;
        if (!Waits && Transition.AfterSec > 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{}.transitions[{}].after_sec: only LostTarget and TimeInState wait, {} holds at once",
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
    return BehaviorDescription{
        .InitialState = core::StringId::FromText(InitialState),
        .Transitions = std::move(Transitions)
    };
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
            return Entity.Perception != nullptr && Entity.Perception->Seen.Id.IsValid();
        case BehaviorCondition::LostTarget:
            return Behavior.SinceSeenSec > 0.0f && Lasted(Behavior.SinceSeenSec, Transition.AfterSec, DeltaSec);
        case BehaviorCondition::HearsNoise:
            return Entity.Perception != nullptr && Entity.Perception->HeardLevelFraction > 0.0f;
        case BehaviorCondition::Arrived:
            return Entity.Walk != nullptr && Entity.Walk->Status == navigation::NavigationAgentStatus::Arrived;
        case BehaviorCondition::Unreachable:
            return Entity.Walk != nullptr && Entity.Walk->Status == navigation::NavigationAgentStatus::Unreachable;
        case BehaviorCondition::TimeInState:
            return Lasted(Behavior.StateSec, Transition.AfterSec, DeltaSec);
        case BehaviorCondition::Event:
            for (const BehaviorEvent& Event : Events) {
                if (Event.Agent == Agent && Event.Event == Transition.Event) {
                    return true;
                }
            }
            return false;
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
            const bool Sees = EntitySenses.Perception != nullptr && EntitySenses.Perception->Seen.Id.IsValid();
            Behavior.SinceSeenSec = Sees ? 0.0f : Behavior.SinceSeenSec + DeltaSec;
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
