#include "plana/gameplay/Interaction.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "GameplayWriteKey.h"
#include "InteractionCandidates.h"
#include "InteractionTarget.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using InteractionWorld = world::SystemWorld<
    world::Reads<
        InteractableComponent,
        InteractorComponent,
        InteractorOverridesComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        world::GlobalTransformComponent,
        physics::ColliderComponent,
        physics::PhysicsWorld>,
    world::Writes<
        InteractableRuntimeComponent,
        InteractorRuntimeComponent,
        InteractionMessage,
        InteractionCanceledMessage>,
    world::Sends<>,
    world::
        Takes<InteractRequest, InteractionCancelRequest, InteractionClaimSlotRequest, InteractionReleaseSlotRequest>>;

struct EvaluatedAction {
    InteractionOptionItem Option{};
    bool OncePerTick = false;
    bool RequiresLineOfSight = true;

    [[nodiscard]] bool IsAvailable() const noexcept {
        return Option.Availability == InteractionAvailability::Available;
    }
};

using EvaluatedActions = std::vector<EvaluatedAction>;

[[nodiscard]] InteractionSlotStateItem* FindSlotState(
    InteractableRuntimeComponent& Runtime,
    core::StringId Slot
) noexcept {
    const auto Found = std::ranges::find(Runtime.Slots, Slot, &InteractionSlotStateItem::Slot);
    return Found != Runtime.Slots.end() ? &*Found : nullptr;
}

[[nodiscard]] InteractionSlotStateItem* FindSlotOfAction(
    InteractableRuntimeComponent& Runtime,
    core::StringId ActionSlot
) noexcept {
    const bool UsesNoSlot = ActionSlot.IsEmpty();
    return UsesNoSlot ? nullptr : FindSlotState(Runtime, ActionSlot);
}

[[nodiscard]] bool HoldsSlot(
    const InteractionWorld& World,
    const InteractionSlotStateItem& Slot,
    world::EntityId Interactor
) {
    return Slot.Phase != InteractionSlotPhase::Free && World.Resolve(Slot.User) == Interactor;
}

void FreeSlot(InteractionSlotStateItem& Slot) {
    Slot.Phase = InteractionSlotPhase::Free;
    Slot.User = {};
}

void FreeSlotsHeldBy(const InteractionWorld& World, InteractableRuntimeComponent& Runtime, world::EntityId Interactor) {
    for (InteractionSlotStateItem& Slot : Runtime.Slots) {
        if (HoldsSlot(World, Slot, Interactor)) {
            FreeSlot(Slot);
        }
    }
}

// Slots follow the authored list; the slots of a disabled interactable and of a despawned user are free.
void SyncInteractableSlots(
    const InteractionWorld& World,
    const InteractableComponent& Interactable,
    InteractableRuntimeComponent& Runtime
) {
    std::vector<InteractionSlotStateItem> Updated;
    Updated.reserve(Interactable.Slots.size());
    for (const InteractionSlotItem& Definition : Interactable.Slots) {
        const InteractionSlotStateItem* Existing = FindSlotState(Runtime, Definition.Slot);
        const bool StaysHeld = Interactable.Enabled && Existing != nullptr && World.Resolve(Existing->User).IsValid();
        Updated.push_back(StaysHeld ? *Existing : InteractionSlotStateItem{.Slot = Definition.Slot});
    }
    Runtime.Slots = std::move(Updated);
}

void ReleaseSlot(InteractionWorld& World, const InteractionReleaseSlotRequest& Request) {
    const world::EntityId Interactor = World.Resolve(Request.Interactor);
    auto* Runtime = World.TryGet<InteractableRuntimeComponent>(Request.Target);
    if (!Interactor.IsValid() || Runtime == nullptr) {
        return;
    }
    if (Request.Slot.IsEmpty()) {
        FreeSlotsHeldBy(World, *Runtime, Interactor);
    } else if (
        InteractionSlotStateItem* Slot = FindSlotState(*Runtime, Request.Slot);
        Slot != nullptr && HoldsSlot(World, *Slot, Interactor)
    ) {
        FreeSlot(*Slot);
    }
}

void ClaimSlot(InteractionWorld& World, const InteractionClaimSlotRequest& Request) {
    const world::EntityId Interactor = World.Resolve(Request.Interactor);
    const auto* Interactable = World.TryGet<InteractableComponent>(Request.Target);
    auto* Runtime = World.TryGet<InteractableRuntimeComponent>(Request.Target);
    const bool HasSlot = Interactable != nullptr &&
        (Request.Slot.IsEmpty() ||
         std::ranges::contains(Interactable->Slots, Request.Slot, &InteractionSlotItem::Slot));
    if (!World.Has<InteractorComponent>(Interactor) || !HasSlot) {
        PLANA_LOG_WARN(
            "InteractionClaimSlotRequest dropped: '{}' needs an Interactor, and '{}' an Interactable with slot '{}'",
            Request.Interactor.Id.ToString(),
            Request.Target.Id.ToString(),
            Request.Slot.GetText()
        );
        return;
    }
    if (!Interactable->Enabled || Runtime == nullptr) {
        return;
    }
    const auto IsHeld = [&](const InteractionSlotStateItem& Slot) {
        return HoldsSlot(World, Slot, Interactor);
    };
    const auto Wanted = std::ranges::find_if(Runtime->Slots, [&](const InteractionSlotStateItem& Slot) {
        const bool CanTake = Slot.Phase == InteractionSlotPhase::Free || IsHeld(Slot);
        return CanTake && (Request.Slot.IsEmpty() || Slot.Slot == Request.Slot);
    });
    const bool AnySlotWillDo = Request.Slot.IsEmpty();
    if (Wanted == Runtime->Slots.end() || (AnySlotWillDo && std::ranges::any_of(Runtime->Slots, IsHeld))) {
        return;
    }
    FreeSlotsHeldBy(World, *Runtime, Interactor);
    Wanted->Phase = InteractionSlotPhase::Claimed;
    Wanted->User = World.MakeRef(Interactor);
}

void ResetProgress(InteractorRuntimeComponent& Focus) {
    Focus.InProgress = false;
    Focus.ElapsedSec = 0.0f;
    Focus.DurationSec = 0.0f;
    Focus.ProgressFraction = 0.0f;
    Focus.ActivePlayer = {};
    Focus.ActiveInputAction = {};
    Focus.ActiveToggleMode = false;
}

void CancelProgress(
    InteractionWorld& World,
    world::EntityId Interactor,
    InteractorRuntimeComponent& Focus,
    InteractionCancelReason Reason
) {
    if (auto* Runtime = World.TryGet<InteractableRuntimeComponent>(Focus.Focused)) {
        InteractionSlotStateItem* Slot = FindSlotOfAction(*Runtime, Focus.SelectedSlot);
        if (Slot != nullptr && Slot->Phase == InteractionSlotPhase::Claimed && HoldsSlot(World, *Slot, Interactor)) {
            FreeSlot(*Slot);
        }
    }
    World.WriteMessage(
        InteractionCanceledMessage{
            .Player = Focus.ActivePlayer,
            .Interactor = World.MakeRef(Interactor),
            .Target = Focus.Focused,
            .Action = Focus.SelectedAction,
            .Slot = Focus.SelectedSlot,
            .Reason = Reason,
        }
    );
    ResetProgress(Focus);
}

// An override for the exact slot wins over one that names no slot.
[[nodiscard]] const InteractionOverrideItem* FindOverride(
    const InteractionWorld& World,
    world::EntityId Interactor,
    world::EntityId Target,
    const InteractionActionItem& Authored
) {
    const auto* Affordances = World.TryGet<InteractorOverridesComponent>(Interactor);
    if (Affordances == nullptr || World.Resolve(Affordances->Target) != Target) {
        return nullptr;
    }
    const InteractionOverrideItem* ForAnySlot = nullptr;
    for (const InteractionOverrideItem& Entry : Affordances->Overrides) {
        if (Entry.Action != Authored.Action) {
            continue;
        }
        if (Entry.Slot == Authored.Slot) {
            return &Entry;
        }
        if (Entry.Slot.IsEmpty()) {
            ForAnySlot = &Entry;
        }
    }
    return ForAnySlot;
}

// None when the action is not to be shown at all: hidden, already taken this tick, or without its slot.
[[nodiscard]] std::optional<EvaluatedAction> EvaluateAction(
    const InteractionWorld& World,
    const InteractorBody& Interactor,
    const InteractionTarget& Target,
    const InteractableRuntimeComponent& TargetRuntime,
    const InteractionActionItem& Authored
) {
    const bool TakenThisTick =
        Authored.OncePerTick && std::ranges::contains(TargetRuntime.ActionsTakenThisTick, Authored.Action);
    if (Authored.Action.IsEmpty() || TakenThisTick) {
        return std::nullopt;
    }
    const bool TogglesInstead = Interactor.Settings.ToggleSustainedInteractions && Authored.DurationSec > 0.0f;
    EvaluatedAction Evaluated{
        .Option =
            {.Action = Authored.Action,
             .Slot = Authored.Slot,
             .InputAction = Authored.InputAction,
             .Prompt = Authored.Prompt,
             .DisabledReason = Authored.DisabledReason,
             .Availability = Authored.Availability,
             .Priority = Authored.Priority,
             .DurationSec = Authored.DurationSec,
             .InputMode = TogglesInstead ? InteractionInputMode::Toggle : Authored.InputMode},
        .OncePerTick = Authored.OncePerTick,
        .RequiresLineOfSight = Authored.RequiresLineOfSight,
    };
    InteractionOptionItem& Option = Evaluated.Option;
    if (const InteractionOverrideItem* Override = FindOverride(World, Interactor.Entity, Target.Entity, Authored)) {
        Option.Availability = Override->Availability.value_or(Option.Availability);
        Option.Prompt = Override->Prompt.empty() ? Option.Prompt : Override->Prompt;
        Option.DisabledReason = Override->DisabledReason.empty() ? Option.DisabledReason : Override->DisabledReason;
    }
    if (Option.Availability == InteractionAvailability::Hidden) {
        return std::nullopt;
    }
    if (!Authored.Slot.IsEmpty()) {
        const InteractionSlotItem* Definition = FindInteractionSlot(Target.Settings, Authored.Slot);
        const InteractionSlotStateItem* Slot = FindInteractionSlotState(TargetRuntime, Authored.Slot);
        if (Definition == nullptr || Slot == nullptr) {
            return std::nullopt;
        }
        if (Slot->Phase != InteractionSlotPhase::Free && !HoldsSlot(World, *Slot, Interactor.Entity)) {
            Option.Availability = InteractionAvailability::Disabled;
            Option.DisabledReason = Definition->BusyReason.empty() ? Option.DisabledReason : Definition->BusyReason;
        }
    }
    return Evaluated;
}

// What the target offers this interactor now, highest priority first; empty when it offers nothing or is disabled.
[[nodiscard]] EvaluatedActions EvaluateOptions(
    const InteractionWorld& World,
    const InteractorBody& Interactor,
    world::EntityId TargetEntity
) {
    const std::optional<InteractionTarget> Target = FindEnabledTarget(World, TargetEntity);
    const auto* TargetRuntime = World.TryGet<InteractableRuntimeComponent>(TargetEntity);
    if (!Target || TargetRuntime == nullptr) {
        return {};
    }
    EvaluatedActions Options;
    Options.reserve(Target->Settings.Actions.size());
    for (const InteractionActionItem& Authored : Target->Settings.Actions) {
        if (std::optional<EvaluatedAction> Option =
                EvaluateAction(World, Interactor, *Target, *TargetRuntime, Authored)) {
            Options.push_back(std::move(*Option));
        }
    }
    std::ranges::stable_sort(Options, std::ranges::greater{}, [](const EvaluatedAction& Entry) {
        return Entry.Option.Priority;
    });
    return Options;
}

[[nodiscard]] std::optional<usize> FindOption(
    const EvaluatedActions& Options,
    core::StringId Action,
    core::StringId Slot
) {
    const auto Found = std::ranges::find_if(Options, [&](const EvaluatedAction& Entry) {
        return Entry.Option.Action == Action && Entry.Option.Slot == Slot;
    });
    return Found != Options.end() ? std::optional(static_cast<usize>(Found - Options.begin())) : std::nullopt;
}

[[nodiscard]] bool CanReach(
    const InteractionWorld& World,
    const InteractorBody& Interactor,
    world::EntityId TargetEntity,
    const EvaluatedAction& Option
) {
    const std::optional<InteractionTarget> Target = FindEnabledTarget(World, TargetEntity);
    return Target && DistanceToTargetM(Interactor, *Target) <= AllowedReachM(Interactor, Target->Settings) &&
        (!Option.RequiresLineOfSight ||
         HasLineOfSight(World.GetResource<physics::PhysicsWorld>(), Interactor, *Target));
}

void ShowOptions(
    const InteractionWorld& World,
    world::EntityId Target,
    const EvaluatedActions& Options,
    usize SelectedIndex,
    InteractorRuntimeComponent& Focus
) {
    Focus.Options.clear();
    for (const EvaluatedAction& Entry : Options) {
        Focus.Options.push_back(Entry.Option);
    }
    const InteractionOptionItem Selected = Options.empty()
        ? InteractionOptionItem{.Availability = InteractionAvailability::Hidden}
        : Options[SelectedIndex].Option;
    Focus.Focused = Options.empty() ? world::EntityRef{} : World.MakeRef(Target);
    Focus.SelectedIndex = static_cast<u32>(SelectedIndex);
    Focus.SelectedAction = Selected.Action;
    Focus.SelectedSlot = Selected.Slot;
    Focus.SelectedAvailability = Selected.Availability;
    Focus.Prompt = Selected.Prompt;
    Focus.DisabledReason =
        Selected.Availability == InteractionAvailability::Disabled ? Selected.DisabledReason : std::string{};
}

void CompleteInteraction(
    InteractionWorld& World,
    world::EntityId Interactor,
    world::EntityId Target,
    const EvaluatedAction& Chosen,
    world::EntityRef Player,
    InteractorRuntimeComponent& Focus
) {
    auto& TargetRuntime = World.Get<InteractableRuntimeComponent>(Target);
    if (Chosen.OncePerTick) {
        TargetRuntime.ActionsTakenThisTick.push_back(Chosen.Option.Action);
    }
    if (InteractionSlotStateItem* Slot = FindSlotOfAction(TargetRuntime, Chosen.Option.Slot)) {
        const InteractionSlotItem* Definition =
            FindInteractionSlot(World.Get<InteractableComponent>(Target), Chosen.Option.Slot);
        if (Definition != nullptr && Definition->HoldAfterComplete) {
            Slot->Phase = InteractionSlotPhase::Occupied;
            Slot->User = World.MakeRef(Interactor);
        } else if (HoldsSlot(World, *Slot, Interactor)) {
            FreeSlot(*Slot);
        }
    }
    World.WriteMessage(
        InteractionMessage{
            .Player = Player,
            .Interactor = World.MakeRef(Interactor),
            .Target = World.MakeRef(Target),
            .Action = Chosen.Option.Action,
            .Slot = Chosen.Option.Slot,
        }
    );
    ResetProgress(Focus);
    if (!World.IsSteeredElsewhere(Interactor)) {
        ++Focus.CompletedCount;
        Focus.CompletedTarget = World.MakeRef(Target);
        Focus.CompletedAction = Chosen.Option.Action;
        Focus.CompletedSlot = Chosen.Option.Slot;
    }
    Focus.AnnouncedCount = Focus.CompletedCount;
}

// Adds DeltaSec to the held action and completes it at its duration.
void AdvanceProgress(
    InteractionWorld& World,
    world::EntityId Interactor,
    world::EntityId Target,
    const EvaluatedAction& Held,
    f32 DeltaSec,
    InteractorRuntimeComponent& Focus
) {
    constexpr f32 CompletionToleranceSec = 1.0e-5f;
    Focus.ElapsedSec = std::min(Focus.ElapsedSec + DeltaSec, Focus.DurationSec);
    if (Focus.ElapsedSec + CompletionToleranceSec >= Focus.DurationSec) {
        CompleteInteraction(World, Interactor, Target, Held, Focus.ActivePlayer, Focus);
        return;
    }
    Focus.ProgressFraction = Focus.ElapsedSec / Focus.DurationSec;
}

void StartInteraction(
    InteractionWorld& World,
    world::EntityId Interactor,
    world::EntityId Target,
    const EvaluatedAction& Chosen,
    world::EntityRef Player,
    core::StringId PressedInput,
    f32 DeltaSec,
    InteractorRuntimeComponent& Focus
) {
    if (InteractionSlotStateItem* Slot =
            FindSlotOfAction(World.Get<InteractableRuntimeComponent>(Target), Chosen.Option.Slot);
        Slot != nullptr && Slot->Phase == InteractionSlotPhase::Free) {
        Slot->Phase = InteractionSlotPhase::Claimed;
        Slot->User = World.MakeRef(Interactor);
    }
    if (Chosen.Option.DurationSec <= 0.0f) {
        CompleteInteraction(World, Interactor, Target, Chosen, Player, Focus);
        return;
    }
    Focus.Candidate = World.MakeRef(Target);
    Focus.InProgress = true;
    Focus.ElapsedSec = 0.0f;
    Focus.DurationSec = Chosen.Option.DurationSec;
    Focus.ActivePlayer = Player;
    Focus.ActiveInputAction = PressedInput;
    Focus.ActiveToggleMode = Chosen.Option.InputMode == InteractionInputMode::Toggle;
    AdvanceProgress(World, Interactor, Target, Chosen, DeltaSec, Focus);
}

// Input matters only to an interaction that an input started: a requested one runs to its end by itself.
[[nodiscard]] std::optional<InteractionCancelReason> FindInputCancelReason(
    const InteractionWorld& World,
    world::EntityId Interactor,
    const InteractorRuntimeComponent& Focus
) {
    if (!Focus.ActivePlayer.IsSet()) {
        return std::nullopt;
    }
    const world::EntityId Controlling = FindControllingPlayer(World, Interactor);
    if (!Controlling.IsValid() || Controlling != World.Resolve(Focus.ActivePlayer)) {
        return InteractionCancelReason::ControlLost;
    }
    if (Focus.ActiveInputAction.IsEmpty()) {
        return std::nullopt;
    }
    const platform::ResolvedInputActions& Input =
        World.GetResource<PlayerInputs>().ForPlayer(World.Get<PlayerComponent>(Controlling));
    if (Focus.ActiveToggleMode) {
        return Input.WasActionPressed(Focus.ActiveInputAction) ? std::optional(InteractionCancelReason::Canceled)
                                                               : std::nullopt;
    }
    return Input.IsActionDown(Focus.ActiveInputAction) ? std::nullopt
                                                       : std::optional(InteractionCancelReason::InputReleased);
}

[[nodiscard]] std::optional<InteractionCancelReason> FindCancelReason(
    const InteractionWorld& World,
    const InteractorBody& Interactor,
    const EvaluatedAction* Held,
    const InteractorRuntimeComponent& Focus
) {
    const world::EntityId Target = World.Resolve(Focus.Focused);
    if (!FindEnabledTarget(World, Target)) {
        return InteractionCancelReason::TargetUnavailable;
    }
    if (Held == nullptr || !Held->IsAvailable()) {
        return InteractionCancelReason::ConditionFailed;
    }
    if (!CanReach(World, Interactor, Target, *Held)) {
        return InteractionCancelReason::OutOfReach;
    }
    return FindInputCancelReason(World, Interactor.Entity, Focus);
}

enum class HoldStep : u8 {
    KeepsInteractorBusy,
    LetsInteractorAct,
};

// Runs one tick of the interaction in progress. The press that stops a toggled one must not start it again, so that
// interactor stays busy for the rest of the tick.
[[nodiscard]] HoldStep StepHeldInteraction(
    InteractionWorld& World,
    const InteractorBody& Interactor,
    InteractorRuntimeComponent& Focus
) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const world::EntityId Target = World.Resolve(Focus.Focused);
    const EvaluatedActions Options = EvaluateOptions(World, Interactor, Target);
    const std::optional<usize> Held = FindOption(Options, Focus.SelectedAction, Focus.SelectedSlot);
    if (Time.IsPaused()) {
        if (Interactor.Settings.CancelOnPause) {
            CancelProgress(World, Interactor.Entity, Focus, InteractionCancelReason::Paused);
            return HoldStep::LetsInteractorAct;
        }
        if (Held) {
            ShowOptions(World, Target, Options, *Held, Focus);
        }
        return HoldStep::KeepsInteractorBusy;
    }
    if (const std::optional<InteractionCancelReason> Reason =
            FindCancelReason(World, Interactor, Held ? &Options[*Held] : nullptr, Focus)) {
        CancelProgress(World, Interactor.Entity, Focus, *Reason);
        return *Reason == InteractionCancelReason::Canceled ? HoldStep::KeepsInteractorBusy
                                                            : HoldStep::LetsInteractorAct;
    }
    if (Held) {
        ShowOptions(World, Target, Options, *Held, Focus);
        AdvanceProgress(World, Interactor.Entity, Target, Options[*Held], Time.DeltaSec, Focus);
    }
    return Focus.InProgress ? HoldStep::KeepsInteractorBusy : HoldStep::LetsInteractorAct;
}

// Stays on the previously selected option of the same target, else takes the first available one.
[[nodiscard]] usize ChooseSelectedOption(
    const EvaluatedActions& Options,
    bool SameTarget,
    core::StringId PreviousAction,
    core::StringId PreviousSlot
) {
    if (SameTarget && !PreviousAction.IsEmpty()) {
        if (const std::optional<usize> Previous = FindOption(Options, PreviousAction, PreviousSlot)) {
            return *Previous;
        }
    }
    const auto Available = std::ranges::find_if(Options, &EvaluatedAction::IsAvailable);
    return Available != Options.end() ? static_cast<usize>(Available - Options.begin()) : 0u;
}

[[nodiscard]] std::optional<usize> FindRequestedOption(
    const EvaluatedActions& Options,
    const InteractRequest& Request
) {
    const auto Found = std::ranges::find_if(Options, [&](const EvaluatedAction& Entry) {
        const bool ActionMatches = Request.Action.IsEmpty() || Entry.Option.Action == Request.Action;
        const bool SlotMatches = Request.Slot.IsEmpty() || Entry.Option.Slot == Request.Slot;
        return Entry.IsAvailable() && ActionMatches && SlotMatches;
    });
    return Found != Options.end() ? std::optional(static_cast<usize>(Found - Options.begin())) : std::nullopt;
}

[[nodiscard]] bool TryStartRequested(
    InteractionWorld& World,
    const InteractorBody& Interactor,
    const InteractRequest& Request,
    f32 DeltaSec,
    InteractorRuntimeComponent& Focus
) {
    const world::EntityId Target = World.Resolve(Request.Target);
    const EvaluatedActions Options = EvaluateOptions(World, Interactor, Target);
    const std::optional<usize> Chosen = FindRequestedOption(Options, Request);
    if (!Chosen || !CanReach(World, Interactor, Target, Options[*Chosen])) {
        PLANA_LOG_DEBUG(
            "InteractRequest refused: '{}' on entity {} is {}",
            Request.Action.GetText(),
            Request.Target.Id.ToString(),
            Chosen ? "out of reach or out of sight" : "not an available action"
        );
        return false;
    }
    world::EntityRef Player = Request.Player;
    if (const world::EntityId Controlling = FindControllingPlayer(World, Interactor.Entity);
        !Player.IsSet() && Controlling.IsValid()) {
        Player = World.MakeRef(Controlling);
    }
    ShowOptions(World, Target, Options, *Chosen, Focus);
    StartInteraction(World, Interactor.Entity, Target, Options[*Chosen], Player, {}, DeltaSec, Focus);
    return true;
}

// The selected option wins when several options answer to the pressed input.
[[nodiscard]] std::optional<usize> FindPressedOption(
    const EvaluatedActions& Options,
    usize SelectedIndex,
    const platform::ResolvedInputActions& Input
) {
    const auto IsPressed = [&](const EvaluatedAction& Entry) {
        return Entry.IsAvailable() && !Entry.Option.InputAction.IsEmpty() &&
            Input.WasActionPressed(Entry.Option.InputAction);
    };
    const EvaluatedAction& Selected = Options[SelectedIndex];
    if (IsPressed(Selected)) {
        return SelectedIndex;
    }
    const auto Pressed = std::ranges::find_if(Options, [&](const EvaluatedAction& Entry) {
        return Entry.Option.InputAction != Selected.Option.InputAction && IsPressed(Entry);
    });
    return Pressed != Options.end() ? std::optional(static_cast<usize>(Pressed - Options.begin())) : std::nullopt;
}

void ShowCandidateOptions(
    const InteractionWorld& World,
    const InteractorBody& Interactor,
    world::EntityId Candidate,
    InteractorRuntimeComponent& Focus
) {
    const EvaluatedActions Options = EvaluateOptions(World, Interactor, Candidate);
    const usize Selected = ChooseSelectedOption(Options, true, Focus.SelectedAction, Focus.SelectedSlot);
    ShowOptions(World, Candidate, Options, Selected, Focus);
}

// Starts what the controlling player pressed; returns whether an interaction started.
[[nodiscard]] bool TryStartPressed(
    InteractionWorld& World,
    const InteractorBody& Interactor,
    world::EntityId Player,
    const platform::ResolvedInputActions& Input,
    world::EntityId Candidate,
    const EvaluatedActions& Options,
    InteractorRuntimeComponent& Focus
) {
    if (Options.empty()) {
        return false;
    }
    const std::optional<usize> Pressed = FindPressedOption(Options, Focus.SelectedIndex, Input);
    if (!Pressed || !CanReach(World, Interactor, Candidate, Options[*Pressed])) {
        return false;
    }
    ShowOptions(World, Candidate, Options, *Pressed, Focus);
    const EvaluatedAction& Chosen = Options[*Pressed];
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    StartInteraction(
        World,
        Interactor.Entity,
        Candidate,
        Chosen,
        World.MakeRef(Player),
        Chosen.Option.InputAction,
        DeltaSec,
        Focus
    );
    return true;
}

// The machine that steers the interactor checked the reach. Here the interaction happens too, if the target still
// allows it.
void RepeatInteractionOfOther(
    InteractionWorld& World,
    const InteractorBody& Interactor,
    InteractorRuntimeComponent& Focus
) {
    const u32 Announced = Focus.AnnouncedCount.value_or(Focus.CompletedCount);
    Focus.AnnouncedCount = Focus.CompletedCount;
    if (Announced == Focus.CompletedCount) {
        return;
    }
    const world::EntityId Target = World.Resolve(Focus.CompletedTarget);
    const EvaluatedActions Options = EvaluateOptions(World, Interactor, Target);
    const std::optional<usize> Chosen = FindOption(Options, Focus.CompletedAction, Focus.CompletedSlot);
    if (Chosen && Options[*Chosen].IsAvailable()) {
        const world::EntityRef Player = World.MakeRef(FindControllingPlayer(World, Interactor.Entity));
        CompleteInteraction(World, Interactor.Entity, Target, Options[*Chosen], Player, Focus);
    }
}

void StepInteractor(
    InteractionWorld& World,
    const InteractorBody& Interactor,
    const std::vector<InteractRequest>& Requests,
    InteractorRuntimeComponent& Focus
) {
    const world::EntityId PreviousFocused = World.Resolve(Focus.Focused);
    const core::StringId PreviousAction = Focus.SelectedAction;
    const core::StringId PreviousSlot = Focus.SelectedSlot;
    if (Focus.InProgress && StepHeldInteraction(World, Interactor, Focus) == HoldStep::KeepsInteractorBusy) {
        return;
    }

    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const world::EntityId Candidate = World.Resolve(Focus.Candidate);
    const EvaluatedActions Options = EvaluateOptions(World, Interactor, Candidate);
    const bool SameTarget = Candidate == PreviousFocused;
    usize Selected = ChooseSelectedOption(Options, SameTarget, PreviousAction, PreviousSlot);

    const world::EntityId PlayerEntity = FindControllingPlayer(World, Interactor.Entity);
    const auto* Player = World.TryGet<PlayerComponent>(PlayerEntity);
    const platform::ResolvedInputActions* Input =
        Player != nullptr && !Time.IsPaused() ? &World.GetResource<PlayerInputs>().ForPlayer(*Player) : nullptr;
    const core::StringId CycleInputAction = Interactor.Settings.CycleInputAction;
    if (Input != nullptr && Options.size() > 1u && !CycleInputAction.IsEmpty() &&
        Input->WasActionPressed(CycleInputAction)) {
        Selected = (Selected + 1u) % Options.size();
    }
    ShowOptions(World, Candidate, Options, Selected, Focus);

    bool Started = false;
    for (const InteractRequest& Request : Requests) {
        Started = Started ||
            (World.Resolve(Request.Interactor) == Interactor.Entity &&
             TryStartRequested(World, Interactor, Request, Time.DeltaSec, Focus));
    }
    if (!Started && Input != nullptr) {
        Started = TryStartPressed(World, Interactor, PlayerEntity, *Input, Candidate, Options, Focus);
    }
    if (Started && !Focus.InProgress && Candidate.IsValid()) {
        ShowCandidateOptions(World, Interactor, Candidate, Focus);
    }
}

void StepInteraction(InteractionWorld& World) {
    World.Each<InteractableComponent, InteractableRuntimeComponent>(
        [&](world::EntityId, const InteractableComponent& Interactable, InteractableRuntimeComponent& Runtime) {
            Runtime.ActionsTakenThisTick.clear();
            SyncInteractableSlots(World, Interactable, Runtime);
        }
    );
    for (const InteractionReleaseSlotRequest& Request : World.TakeRequests<InteractionReleaseSlotRequest>()) {
        ReleaseSlot(World, Request);
    }
    for (const InteractionClaimSlotRequest& Request : World.TakeRequests<InteractionClaimSlotRequest>()) {
        ClaimSlot(World, Request);
    }
    for (const InteractionCancelRequest& Request : World.TakeRequests<InteractionCancelRequest>()) {
        auto* Focus = World.TryGet<InteractorRuntimeComponent>(Request.Interactor);
        if (Focus != nullptr && Focus->InProgress) {
            CancelProgress(World, World.Resolve(Request.Interactor), *Focus, InteractionCancelReason::Canceled);
        }
    }

    const std::vector<InteractRequest> Requests = World.GetResource<world::FixedTime>().IsPaused()
        ? std::vector<InteractRequest>{}
        : World.TakeRequests<InteractRequest>();
    std::vector<world::EntityId> ByUuid;
    World.Each<InteractorComponent, InteractorRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const InteractorComponent&,
            const InteractorRuntimeComponent&,
            const world::GlobalTransformComponent&) {
            ByUuid.push_back(Entity);
        }
    );
    std::ranges::sort(ByUuid, {}, [&World](world::EntityId Entity) {
        return World.GetUuid(Entity);
    });
    for (const world::EntityId Entity : ByUuid) {
        const InteractorBody Interactor{
            .Entity = Entity,
            .Settings = World.Get<InteractorComponent>(Entity),
            .Transform = World.Get<world::GlobalTransformComponent>(Entity),
        };
        auto& Focus = World.Get<InteractorRuntimeComponent>(Entity);
        if (World.IsSteeredElsewhere(Entity)) {
            RepeatInteractionOfOther(World, Interactor, Focus);
        } else {
            StepInteractor(World, Interactor, Requests, Focus);
        }
    }
}

}  // namespace

core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystems({
        DescribeInteractionCandidatesSystem(),
        world::MakeSystem(
            {.Name = "gameplay.interaction",
             .Stage = world::SystemStage::Gameplay,
             .After = {"gameplay.interaction_candidates"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &StepInteraction,
            GameplayWrite
        ),
    });
}

}  // namespace plana::gameplay
