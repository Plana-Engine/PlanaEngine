#include <algorithm>

#include "plana/core/Math.h"
#include "plana/gameplay/Interaction.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& InteractionActionItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionActionItem>(
            "InteractionActionItem",
            "One affordance an interactable offers to interactors"
        )
            .Field("Action", &InteractionActionItem::Action)
            .Describe("Name of the world action performed on completion (open, close, take, read)")
            .Field("Prompt", &InteractionActionItem::Prompt)
            .Describe("Localization string-table key shown while this option is selected")
            .Field("InputAction", &InteractionActionItem::InputAction)
            .Describe("Player input action that triggers this option")
            .EnumField("Availability", &InteractionActionItem::Availability)
            .Describe("Available, Disabled (shown with DisabledReason) or Hidden")
            .Field("DisabledReason", &InteractionActionItem::DisabledReason)
            .Describe("Localization string-table key shown when Availability is Disabled")
            .Field("Priority", &InteractionActionItem::Priority)
            .Describe("Higher priority options sort ahead and are selected first")
            .Field("DurationSec", &InteractionActionItem::DurationSec)
            .Describe("Zero completes at once; above zero runs over fixed ticks")
            .AtLeast(0.0)
            .EnumField("InputMode", &InteractionActionItem::InputMode)
            .Describe("Hold requires keeping the input down; Toggle runs after one press")
            .Field("SingleUse", &InteractionActionItem::SingleUse)
            .Describe("True allows this action to complete at most once on this entity")
            .Field("RequiresLineOfSight", &InteractionActionItem::RequiresLineOfSight)
            .Describe("True rejects targets blocked by solid world geometry")
            .Field("Slot", &InteractionActionItem::Slot)
            .Describe("Optional slot in InteractableComponent::Slots claimed and occupied by this action")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionSlotItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionSlotItem>(
            "InteractionSlotItem",
            "One exclusive seat or station slot on an interactable"
        )
            .Field("Slot", &InteractionSlotItem::Slot)
            .Describe("Slot identifier matched by actions and slot requests")
            .Field("LocalOffsetM", &InteractionSlotItem::LocalOffsetM)
            .Describe("Anchor offset in the interactable's local coordinates")
            .Field("LocalYawDeg", &InteractionSlotItem::LocalYawDeg)
            .Describe("Anchor yaw relative to the interactable's forward direction")
            .Field("HoldAfterComplete", &InteractionSlotItem::HoldAfterComplete)
            .Describe("True moves the slot to Occupied on completion until released; false frees it")
            .Field("BusyReason", &InteractionSlotItem::BusyReason)
            .Describe("Optional string-table key shown when another interactor holds this slot")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionSlotStateItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<InteractionSlotStateItem>(
                                                       "InteractionSlotStateItem",
                                                       "Live reservation state of one slot on an interactable"
    )
                                                       .Field("Slot", &InteractionSlotStateItem::Slot)
                                                       .EnumField("Phase", &InteractionSlotStateItem::Phase)
                                                       .Field("User", &InteractionSlotStateItem::User)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionOverrideItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionOverrideItem>(
            "InteractionOverrideItem",
            "Per-interactor availability and prompt override for one action on the candidate target"
        )
            .Field("Action", &InteractionOverrideItem::Action)
            .Field("Slot", &InteractionOverrideItem::Slot)
            .EnumField("Availability", &InteractionOverrideItem::Availability)
            .Field("Prompt", &InteractionOverrideItem::Prompt)
            .Field("DisabledReason", &InteractionOverrideItem::DisabledReason)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionOptionItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<InteractionOptionItem>(
                                                       "InteractionOptionItem",
                                                       "Evaluated visible option on the focused interactable"
    )
                                                       .Field("Action", &InteractionOptionItem::Action)
                                                       .Field("Slot", &InteractionOptionItem::Slot)
                                                       .Field("InputAction", &InteractionOptionItem::InputAction)
                                                       .Field("Prompt", &InteractionOptionItem::Prompt)
                                                       .Field("DisabledReason", &InteractionOptionItem::DisabledReason)
                                                       .EnumField("Availability", &InteractionOptionItem::Availability)
                                                       .Field("Priority", &InteractionOptionItem::Priority)
                                                       .Field("DurationSec", &InteractionOptionItem::DurationSec)
                                                       .AtLeast(0.0)
                                                       .EnumField("InputMode", &InteractionOptionItem::InputMode)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractableComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractableComponent>(
            "Interactable",
            "World object offering one or more interaction affordances and optional slots"
        )
            .Field("Actions", &InteractableComponent::Actions)
            .Describe("Affordances this target offers")
            .Field("Slots", &InteractableComponent::Slots)
            .Describe("Optional exclusive slots for multi-user contention or seating")
            .Field("MaxDistanceM", &InteractableComponent::MaxDistanceM)
            .Describe("Farthest an interactor can stand from this target")
            .AtLeast(0.0)
            .Field("Enabled", &InteractableComponent::Enabled)
            .Describe("Off disables discovery, active progress and slot claims")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractableRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractableRuntimeComponent>(
            "InteractableRuntime",
            "Consumed single-use actions and live slot reservations of an Interactable (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("ConsumedActions", &InteractableRuntimeComponent::ConsumedActions)
            .Field("Slots", &InteractableRuntimeComponent::Slots)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractorComponent>(
            "Interactor",
            "A character or actor that discovers and uses interactables"
        )
            .EnumField("ProbeMode", &InteractorComponent::ProbeMode)
            .Describe("How candidates are discovered each tick (Manual for NPCs using InteractRequest)")
            .Field("ReachM", &InteractorComponent::ReachM)
            .Describe("Maximum interaction distance from this interactor")
            .AtLeast(0.0)
            .Field("ProbeRadiusM", &InteractorComponent::ProbeRadiusM)
            .Describe("Sphere radius used for Camera and BodyForward sweeps")
            .AtLeast(0.0)
            .Field("ProbeOffsetM", &InteractorComponent::ProbeOffsetM)
            .Describe("Local offset for BodyForward sweeps and line-of-sight rays")
            .Field("FocusStickinessWeight", &InteractorComponent::FocusStickinessWeight)
            .Describe("Hysteresis score bonus keeping the current proximity target across close boundaries")
            .AtLeast(0.0)
            .Field("ProximitySensor", &InteractorComponent::ProximitySensor)
            .Describe("Optional Sensor entity gathering nearby candidates in Proximity modes")
            .Field("CycleAction", &InteractorComponent::CycleAction)
            .Describe("Input action that cycles among multiple options on the focused target")
            .Field("ToggleSustainedInteractions", &InteractorComponent::ToggleSustainedInteractions)
            .Describe("Accessibility option turning Hold timed actions into Toggle while keeping DurationSec")
            .Field("CancelOnPause", &InteractorComponent::CancelOnPause)
            .Describe("True cancels active sustained progress when simulation pauses; false freezes it")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractorAffordancesComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<InteractorAffordancesComponent>(
                                                       "InteractorAffordances",
                                                       "Per-tick game overrides for the interactor's candidate target"
    )
                                                       .Requires<InteractorComponent>()
                                                       .Field("Target", &InteractorAffordancesComponent::Target)
                                                       .Transient()
                                                       .Field("Overrides", &InteractorAffordancesComponent::Overrides)
                                                       .Transient()
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractorRuntimeComponent>(
            "InteractorRuntime",
            "Candidate, evaluated options, selection and sustained progress of an Interactor (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("Candidate", &InteractorRuntimeComponent::Candidate)
            .Field("Focused", &InteractorRuntimeComponent::Focused)
            .Field("Options", &InteractorRuntimeComponent::Options)
            .Field("SelectedIndex", &InteractorRuntimeComponent::SelectedIndex)
            .Field("SelectedAction", &InteractorRuntimeComponent::SelectedAction)
            .Field("SelectedSlot", &InteractorRuntimeComponent::SelectedSlot)
            .EnumField("SelectedAvailability", &InteractorRuntimeComponent::SelectedAvailability)
            .Field("Prompt", &InteractorRuntimeComponent::Prompt)
            .Field("DisabledReason", &InteractorRuntimeComponent::DisabledReason)
            .Field("InProgress", &InteractorRuntimeComponent::InProgress)
            .Field("ElapsedSec", &InteractorRuntimeComponent::ElapsedSec)
            .Field("DurationSec", &InteractorRuntimeComponent::DurationSec)
            .Field("ProgressFraction", &InteractorRuntimeComponent::ProgressFraction)
            .Field("ActivePlayer", &InteractorRuntimeComponent::ActivePlayer)
            .Field("ActiveInputAction", &InteractorRuntimeComponent::ActiveInputAction)
            .Field("ActiveToggleMode", &InteractorRuntimeComponent::ActiveToggleMode)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractRequest>(
            "InteractRequest",
            "Asks an interactor (NPC, script or UI) to perform an action on a target through engine validation"
        )
            .Field("Player", &InteractRequest::Player)
            .Describe("Optional player entity initiating the interaction")
            .Field("Interactor", &InteractRequest::Interactor)
            .Describe("Uuid of the character performing the interaction")
            .Field("Target", &InteractRequest::Target)
            .Describe("Uuid of the Interactable entity")
            .Field("Action", &InteractRequest::Action)
            .Describe("Action identifier; empty selects the highest-priority Available option")
            .Field("Slot", &InteractRequest::Slot)
            .Describe("Optional slot identifier on the target")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionCancelRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<InteractionCancelRequest>(
                                                       "InteractionCancelRequest",
                                                       "Cancels an interactor's active sustained interaction"
    )
                                                       .Field("Interactor", &InteractionCancelRequest::Interactor)
                                                       .Describe("Uuid of the interactor to cancel")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionClaimSlotRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionClaimSlotRequest>(
            "InteractionClaimSlotRequest",
            "Claims a free slot on an interactable while an interactor approaches it"
        )
            .Field("Interactor", &InteractionClaimSlotRequest::Interactor)
            .Describe("Uuid of the interactor claiming the slot")
            .Field("Target", &InteractionClaimSlotRequest::Target)
            .Describe("Uuid of the Interactable entity")
            .Field("Slot", &InteractionClaimSlotRequest::Slot)
            .Describe("Slot identifier; empty claims the first free slot")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionReleaseSlotRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionReleaseSlotRequest>(
            "InteractionReleaseSlotRequest",
            "Releases claimed or occupied slot(s) held by an interactor on an interactable"
        )
            .Field("Interactor", &InteractionReleaseSlotRequest::Interactor)
            .Describe("Uuid of the interactor releasing the slot")
            .Field("Target", &InteractionReleaseSlotRequest::Target)
            .Describe("Uuid of the Interactable entity")
            .Field("Slot", &InteractionReleaseSlotRequest::Slot)
            .Describe("Slot identifier; empty releases every slot the interactor holds on Target")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<InteractionMessage>(
            "InteractionMessage",
            "An interactor completed a validated interaction affordance on a target"
        )
            .Field("Player", &InteractionMessage::Player)
            .Describe("Uuid of the controlling player, if any")
            .Field("Interactor", &InteractionMessage::Interactor)
            .Describe("Uuid of the character that interacted")
            .Field("Target", &InteractionMessage::Target)
            .Describe("Uuid of the interactable target")
            .Field("Action", &InteractionMessage::Action)
            .Describe("Action identifier that completed")
            .Field("Slot", &InteractionMessage::Slot)
            .Describe("Slot identifier used, if any")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InteractionCanceledMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<InteractionCanceledMessage>(
                                                       "InteractionCanceledMessage",
                                                       "An active sustained interaction stopped before completion"
    )
                                                       .Field("Player", &InteractionCanceledMessage::Player)
                                                       .Field("Interactor", &InteractionCanceledMessage::Interactor)
                                                       .Field("Target", &InteractionCanceledMessage::Target)
                                                       .Field("Action", &InteractionCanceledMessage::Action)
                                                       .Field("Slot", &InteractionCanceledMessage::Slot)
                                                       .EnumField("Reason", &InteractionCanceledMessage::Reason)
                                                       .Build();
    return Descriptor;
}

InteractionActionItem* FindInteractionAction(
    InteractableComponent& Interactable,
    core::StringId Action,
    core::StringId Slot
) noexcept {
    for (InteractionActionItem& Entry : Interactable.Actions) {
        if (Entry.Action == Action && (Slot.IsEmpty() || Entry.Slot == Slot)) {
            return &Entry;
        }
    }
    return nullptr;
}

const InteractionActionItem* FindInteractionAction(
    const InteractableComponent& Interactable,
    core::StringId Action,
    core::StringId Slot
) noexcept {
    for (const InteractionActionItem& Entry : Interactable.Actions) {
        if (Entry.Action == Action && (Slot.IsEmpty() || Entry.Slot == Slot)) {
            return &Entry;
        }
    }
    return nullptr;
}

void SetInteractionActionAvailability(
    InteractableComponent& Interactable,
    core::StringId Action,
    InteractionAvailability Availability,
    core::StringId Slot
) noexcept {
    for (InteractionActionItem& Entry : Interactable.Actions) {
        if (Entry.Action == Action && (Slot.IsEmpty() || Entry.Slot == Slot)) {
            Entry.Availability = Availability;
        }
    }
}

const InteractionSlotItem* FindInteractionSlot(
    const InteractableComponent& Interactable,
    core::StringId Slot
) noexcept {
    for (const InteractionSlotItem& Entry : Interactable.Slots) {
        if (Entry.Slot == Slot) {
            return &Entry;
        }
    }
    return nullptr;
}

const InteractionSlotStateItem* FindInteractionSlotState(
    const InteractableRuntimeComponent& Runtime,
    core::StringId Slot
) noexcept {
    for (const InteractionSlotStateItem& Entry : Runtime.Slots) {
        if (Entry.Slot == Slot) {
            return &Entry;
        }
    }
    return nullptr;
}

core::WorldPosition64 ResolveInteractionSlotPosition(
    const world::GlobalTransformComponent& TargetTransform,
    const InteractionSlotItem& Slot
) noexcept {
    return TargetTransform.TransformPoint(Slot.LocalOffsetM);
}

core::Quat ResolveInteractionSlotRotation(
    const world::GlobalTransformComponent& TargetTransform,
    const InteractionSlotItem& Slot
) noexcept {
    const core::Quat YawTurn = glm::angleAxis(core::ToRadians(Slot.LocalYawDeg).Value, core::Axis::Up);
    return glm::normalize(TargetTransform.Rotation * YawTurn);
}

void RegisterInteractionTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<InteractableComponent>();
    TargetWorld.RegisterComponent<InteractableRuntimeComponent>();
    TargetWorld.RegisterComponent<InteractorComponent>();
    TargetWorld.RegisterComponent<InteractorAffordancesComponent>();
    TargetWorld.RegisterComponent<InteractorRuntimeComponent>();
    TargetWorld.RegisterRequest<InteractRequest>();
    TargetWorld.RegisterRequest<InteractionCancelRequest>();
    TargetWorld.RegisterRequest<InteractionClaimSlotRequest>();
    TargetWorld.RegisterRequest<InteractionReleaseSlotRequest>();
    TargetWorld.RegisterMessage<InteractionMessage>();
    TargetWorld.RegisterMessage<InteractionCanceledMessage>();
}

}  // namespace plana::gameplay
