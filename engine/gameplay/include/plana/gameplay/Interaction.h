#pragma once

// Interaction framework: separates finding a candidate target from evaluating and choosing an affordance (action +
// optional slot) on that target, and runs player inputs and NPC/script requests through the same validation, progress
// and slot-reservation rules.
//   InteractableComponent         on the target object, listing its InteractionActionItems and optional smart-object
//                                 InteractionSlotItems
//   InteractorComponent           on the character (player-steered or NPC) with its probe mode, reach and input policy
//   InteractorAffordancesComponent optional per-interactor overrides written by a game system between
//                                 gameplay.interaction_candidates and gameplay.interaction
//   gameplay.interaction_candidates finds each interactor's candidate target (per-player camera sweep, body sweep or
//                                 proximity sensor with line-of-sight, hysteresis and UUID tie-breaking)
//   gameplay.interaction          prunes and updates slot reservations, resolves visible options, handles option
//                                 cycling, instant/hold/toggle progress, cancellation and InteractRequests, and writes
//                                 InteractionMessage / InteractionCanceledMessage
//   game execution systems        Read<InteractionMessage>, re-validate game state and apply game rules

#include <string>
#include <type_traits>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

inline constexpr core::StringId DefaultInteractAction = "interact"_id;
inline constexpr core::StringId DefaultInteractInputAction = "interact"_id;
inline constexpr core::StringId DefaultInteractCycleInputAction = "interact_next"_id;
inline constexpr core::StringId DefaultInteractAlternateInputAction = "interact_alternate"_id;

enum class InteractionAvailability : u8 {
    Available,
    Disabled,
    Hidden,
};

enum class InteractionInputMode : u8 {
    Hold,
    Toggle,
};

enum class InteractionProbeMode : u8 {
    Camera,
    CameraOrProximity,
    Proximity,
    BodyForward,
    Manual,
};

enum class InteractionSlotPhase : u8 {
    Free,
    Claimed,
    Occupied,
};

enum class InteractionCancelReason : u8 {
    InputReleased,
    Canceled,
    OutOfReach,
    TargetUnavailable,
    ConditionFailed,
    ControlLost,
    Paused,
};

struct InteractionActionItem {
    core::StringId Action = DefaultInteractAction;
    std::string Prompt;
    core::StringId InputAction = DefaultInteractInputAction;
    InteractionAvailability Availability = InteractionAvailability::Available;
    std::string DisabledReason;
    i32 Priority = 0;
    f32 DurationSec = 0.0f;
    InteractionInputMode InputMode = InteractionInputMode::Hold;
    bool SingleUse = false;
    bool RequiresLineOfSight = true;
    core::StringId Slot{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionSlotItem {
    core::StringId Slot{};
    core::Vec3 LocalOffsetM{0.0f, 0.0f, 0.0f};
    core::Degrees LocalYawDeg{0.0f};
    bool HoldAfterComplete = false;
    std::string BusyReason;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionSlotStateItem {
    core::StringId Slot{};
    InteractionSlotPhase Phase = InteractionSlotPhase::Free;
    world::EntityRef User{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionOverrideItem {
    core::StringId Action{};
    core::StringId Slot{};
    InteractionAvailability Availability = InteractionAvailability::Available;
    std::string Prompt;
    std::string DisabledReason;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionOptionItem {
    core::StringId Action{};
    core::StringId Slot{};
    core::StringId InputAction{};
    std::string Prompt;
    std::string DisabledReason;
    InteractionAvailability Availability = InteractionAvailability::Available;
    i32 Priority = 0;
    f32 DurationSec = 0.0f;
    InteractionInputMode InputMode = InteractionInputMode::Hold;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractableComponent {
    std::vector<InteractionActionItem> Actions;
    std::vector<InteractionSlotItem> Slots;
    f32 MaxDistanceM = 2.0f;
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

struct InteractableRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = InteractableComponent;

    std::vector<core::StringId> ConsumedActions;
    std::vector<InteractionSlotStateItem> Slots;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractorComponent {
    InteractionProbeMode ProbeMode = InteractionProbeMode::Camera;
    f32 ReachM = 2.5f;
    f32 ProbeRadiusM = 0.1f;
    core::Vec3 ProbeOffsetM{0.0f, 1.0f, 0.0f};
    f32 FocusStickinessWeight = 0.15f;
    world::EntityRef ProximitySensor{};
    core::StringId CycleAction = DefaultInteractCycleInputAction;
    bool ToggleSustainedInteractions = false;
    bool CancelOnPause = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractorAffordancesComponent {
    world::EntityRef Target{};
    std::vector<InteractionOverrideItem> Overrides;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractorRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = InteractorComponent;

    world::EntityRef Candidate{};
    world::EntityRef Focused{};
    std::vector<InteractionOptionItem> Options;
    u32 SelectedIndex = 0;
    core::StringId SelectedAction{};
    core::StringId SelectedSlot{};
    InteractionAvailability SelectedAvailability = InteractionAvailability::Hidden;
    std::string Prompt;
    std::string DisabledReason;
    bool InProgress = false;
    f32 ElapsedSec = 0.0f;
    f32 DurationSec = 0.0f;
    f32 ProgressFraction = 0.0f;
    world::EntityRef ActivePlayer{};
    core::StringId ActiveInputAction{};
    bool ActiveToggleMode = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractRequest {
    world::EntityRef Player{};
    world::EntityRef Interactor{};
    world::EntityRef Target{};
    core::StringId Action{};
    core::StringId Slot{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionCancelRequest {
    world::EntityRef Interactor{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionClaimSlotRequest {
    world::EntityRef Interactor{};
    world::EntityRef Target{};
    core::StringId Slot{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionReleaseSlotRequest {
    world::EntityRef Interactor{};
    world::EntityRef Target{};
    core::StringId Slot{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionMessage {
    using IsMessage = std::true_type;

    world::EntityRef Player{};
    world::EntityRef Interactor{};
    world::EntityRef Target{};
    core::StringId Action{};
    core::StringId Slot{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionCanceledMessage {
    using IsMessage = std::true_type;

    world::EntityRef Player{};
    world::EntityRef Interactor{};
    world::EntityRef Target{};
    core::StringId Action{};
    core::StringId Slot{};
    InteractionCancelReason Reason = InteractionCancelReason::Canceled;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] InteractionActionItem* FindInteractionAction(
    InteractableComponent& Interactable,
    core::StringId Action,
    core::StringId Slot = {}
) noexcept;

[[nodiscard]] const InteractionActionItem* FindInteractionAction(
    const InteractableComponent& Interactable,
    core::StringId Action,
    core::StringId Slot = {}
) noexcept;

void SetInteractionActionAvailability(
    InteractableComponent& Interactable,
    core::StringId Action,
    InteractionAvailability Availability,
    core::StringId Slot = {}
) noexcept;

[[nodiscard]] const InteractionSlotItem* FindInteractionSlot(
    const InteractableComponent& Interactable,
    core::StringId Slot
) noexcept;

[[nodiscard]] const InteractionSlotStateItem* FindInteractionSlotState(
    const InteractableRuntimeComponent& Runtime,
    core::StringId Slot
) noexcept;

[[nodiscard]] core::WorldPosition64 ResolveInteractionSlotPosition(
    const world::GlobalTransformComponent& TargetTransform,
    const InteractionSlotItem& Slot
) noexcept;

[[nodiscard]] core::Quat ResolveInteractionSlotRotation(
    const world::GlobalTransformComponent& TargetTransform,
    const InteractionSlotItem& Slot
) noexcept;

void RegisterInteractionTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
