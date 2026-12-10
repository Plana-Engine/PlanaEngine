#pragma once

#include <concepts>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EngineService.h"
#include "plana/world/Message.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {

class World;
class WorldAccessRecorder;

// The stages of the game World (ARCHITECTURE.md 3.3), shared by engine subsystems and game modules.
// Input..Animation run once per fixed simulation tick; RenderSync and Render run once per rendered frame.
enum class SystemStage : u8 {
    Input = 0,
    PrePhysics = 1,
    Physics = 2,
    TransformSync = 3,
    PostPhysics = 4,
    Animation = 5,
    RenderSync = 6,
    Render = 7,
};

// What drives a stage: the fixed simulation tick or the rendered frame (the caller of RunStage keeps to it).
enum class StageClock : u8 {
    FixedTick,
    Frame,
};

// How one stage runs. A stage enum (one per kind of World: SystemStage here, the UI world's own in plana::ui) lists its
// stages in run order, numbered from 0, and describes each with a DescribeStage overload next to it.
struct StageRules {
    StageClock Clock = StageClock::FixedTick;
    // Systems may create and destroy entities and add and remove components (queued through World::GetCommands); the
    // stage ends with a sync point that applies them. Otherwise the access check reports any such change.
    bool ChangesStructure = true;
};

[[nodiscard]] constexpr StageRules DescribeStage(SystemStage Stage) noexcept {
    switch (Stage) {
        case SystemStage::Input:
        case SystemStage::PrePhysics:
        case SystemStage::Physics:
        case SystemStage::TransformSync:
        case SystemStage::PostPhysics:
        case SystemStage::Animation:
            return StageRules{.Clock = StageClock::FixedTick, .ChangesStructure = true};
        case SystemStage::RenderSync:
        case SystemStage::Render:
            return StageRules{.Clock = StageClock::Frame, .ChangesStructure = false};
    }
    return StageRules{};
}

// A stage enum a scheduler can run: numbered 0..N-1 in run order, each described by DescribeStage.
template <typename StageType>
concept SchedulerStage = std::is_enum_v<StageType> && requires(StageType Stage) {
    { DescribeStage(Stage) } -> std::same_as<StageRules>;
};

// The stages of StageType in run order.
template <SchedulerStage StageType>
inline constexpr auto StagesOf = core::EnumValues<StageType>;

template <SchedulerStage StageType>
inline constexpr usize StageCount = StagesOf<StageType>.size();

// Only the stages of the simulation tick may change simulation state.
template <SchedulerStage StageType>
[[nodiscard]] constexpr bool IsFixedTickStage(StageType Stage) noexcept {
    return DescribeStage(Stage).Clock == StageClock::FixedTick;
}

// Per-invocation view handed to every system: the World and the stage. Time comes only from the World's resources
// (the game World: FixedTime and FrameTime, plana/world/Time.h); other per-tick data (input, tuning) are resources too.
template <SchedulerStage StageType>
struct BasicSystemContext {
    World* TargetWorld = nullptr;
    StageType Stage = StagesOf<StageType>.front();
};
using SystemContext = BasicSystemContext<SystemStage>;

// A World resource a system can declare in its Reads/Writes: the type names itself.
//   struct AudioClock { static constexpr std::string_view ResourceName = "AudioClock"; ... };
template <typename ResourceType>
concept NamedResource = requires {
    { ResourceType::ResourceName } -> std::convertible_to<std::string_view>;
};

// A type a system can declare it reads or writes: a component (named by its reflection, TypeDescriptor::Name, the
// scene JSON key), a named World resource, an engine service (plana/world/EngineService.h) or a message
// (plana/world/Message.h).
template <typename AccessType>
concept DeclarableAccess =
    NamedResource<AccessType> || EngineService<AccessType> || NamedMessage<AccessType> || requires {
        { AccessType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// The components and resources one system reads or writes. Made only from types (world::Access<...>()), so a
// declaration cannot name something that does not exist or misspell it.
class SystemAccess {
public:
    SystemAccess() = default;

    template <DeclarableAccess... AccessTypes>
    [[nodiscard]] static SystemAccess Of() {
        SystemAccess Result;
        (Result.Add(NameOf<AccessTypes>()), ...);
        (Result.AddMessage<AccessTypes>(), ...);
        return Result;
    }

    // This access and Other together (shared lists: Access<...>().With(CommonReads)).
    [[nodiscard]] SystemAccess With(const SystemAccess& Other) const;

    [[nodiscard]] const std::vector<std::string>& Names() const noexcept {
        return NameList;
    }
    [[nodiscard]] bool Contains(std::string_view Name) const noexcept;
    // The message types among Names() (orders readers after writers in SystemScheduler::Build).
    [[nodiscard]] const std::vector<std::string>& MessageNames() const noexcept {
        return MessageList;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return NameList.empty();
    }

private:
    template <DeclarableAccess AccessType>
    [[nodiscard]] static std::string_view NameOf() {
        if constexpr (NamedResource<AccessType>) {
            return AccessType::ResourceName;
        } else if constexpr (EngineService<AccessType>) {
            return AccessType::ServiceName;
        } else if constexpr (NamedMessage<AccessType>) {
            return AccessType::MessageName;
        } else {
            return AccessType::DescribeType().Name;
        }
    }
    template <DeclarableAccess AccessType>
    void AddMessage() {
        if constexpr (NamedMessage<AccessType>) {
            AddUnique(MessageList, AccessType::MessageName);
        }
    }
    void Add(std::string_view Name);
    static void AddUnique(std::vector<std::string>& List, std::string_view Name);

    std::vector<std::string> NameList;
    std::vector<std::string> MessageList;
};

// world::Access<TransformComponent, AudioClock>(): the declaration of SystemDescription::Reads / Writes.
template <DeclarableAccess... AccessTypes>
[[nodiscard]] SystemAccess Access() {
    return SystemAccess::Of<AccessTypes...>();
}

// Declarative system registration. Order inside a stage comes only from After/Before (names of
// other systems); ties keep registration order, so the schedule is deterministic.
template <SchedulerStage StageType>
struct BasicSystemDescription {
    // Unique "<module>.<system>" name, e.g. "physics.step" or "first_person_sample.fire_projectiles".
    std::string Name{};
    StageType Stage = StagesOf<StageType>.front();
    // Systems that must run earlier. A name in an earlier stage is already satisfied; a later stage is an error.
    std::vector<std::string> After{};
    // Systems that must run later. A name in a later stage is already satisfied; an earlier stage is an error.
    std::vector<std::string> Before{};
    // Components and resources the system reads or writes (world::Access<...>()). Reported by Inspect(), verified by
    // the access check (SetAccessCheckEnabled), reserved for parallel execution.
    SystemAccess Reads{};
    SystemAccess Writes{};
    // Request types the system sends and takes (World::SendRequest / TakeRequests). One system takes each type; in its
    // stage the senders run before it, and a request sent after it ran (a later stage, outside the tick) waits for the
    // next tick.
    SystemAccess Sends{};
    SystemAccess Takes{};
    std::function<void(BasicSystemContext<StageType>&)> Run{};
};
using SystemDescription = BasicSystemDescription<SystemStage>;

// Ordered registry of the systems of one kind of World, whose stages StageType lists (SystemScheduler: the game World's
// engine and game systems). Instance-owned (one per Runtime), independent of any particular World so systems survive
// scene reloads. Structural edits are rejected while a stage runs. The member definitions are in
// plana/world/SystemSchedulerImpl.h, instantiated once per stage enum (SystemScheduler.cpp for SystemStage).
template <typename StageType>
class BasicSystemScheduler {
    static_assert(
        SchedulerStage<StageType>,
        "the stage type needs a DescribeStage overload (plana/world/SystemScheduler.h)"
    );

public:
    using DescriptionType = BasicSystemDescription<StageType>;
    using ContextType = BasicSystemContext<StageType>;

    BasicSystemScheduler() = default;
    ~BasicSystemScheduler() = default;

    BasicSystemScheduler(const BasicSystemScheduler&) = delete;
    BasicSystemScheduler& operator=(const BasicSystemScheduler&) = delete;

    // Validates the name/stage/function and registers the system; ordering is checked by Build().
    [[nodiscard]] bool AddSystem(DescriptionType Description, std::string& OutError);
    [[nodiscard]] bool RemoveSystem(std::string_view Name);
    // Removes every system whose name starts with Prefix (e.g. "first_person_sample."). Returns the count.
    usize RemoveSystemsWithPrefix(std::string_view Prefix);
    [[nodiscard]] bool SetSystemEnabled(std::string_view Name, bool Enabled);

    [[nodiscard]] bool HasSystem(std::string_view Name) const noexcept;
    [[nodiscard]] bool IsSystemEnabled(std::string_view Name) const noexcept;
    [[nodiscard]] usize GetSystemCount() const noexcept {
        return Systems.size();
    }

    // The engine's stage table: engine system names in run order, stages in StageType order. Each name runs after the
    // one before it in the same stage, on top of every system's own After/Before; Build fails on an unknown name or a
    // stage out of order. Modules register their systems with a stage only, and the runtime keeps their order here.
    void SetEngineOrder(std::vector<std::string> Order);

    // Sync points: where the structural changes systems queue (World::GetCommands) take effect (World::ApplyCommands).
    // The scheduler owns all of them: the end of every stage that changes structure (StageRules, RunStage after the
    // stage's systems), the frame start (RunFrameStartSyncPoint) and each one added here, which sits in such a stage
    // and is ordered like a system (the engine order, After/Before), e.g. "world.apply_commands" between the game's
    // PrePhysics systems and physics.sync_from_world. Inspect lists every sync point under "sync_points".
    [[nodiscard]] bool AddSyncPoint(std::string Name, StageType Stage, std::string& OutError);
    void RunFrameStartSyncPoint(World& TargetWorld);

    // Resolves After/Before into a per-stage order. Fails on unknown names, self references,
    // cross-stage contradictions, and cycles (the error names the systems involved).
    [[nodiscard]] bool Build(std::string& OutError);
    [[nodiscard]] bool IsBuilt() const noexcept {
        return !Dirty;
    }

    // Builds if needed, then runs the stage's enabled systems in order, then (in a stage that changes structure) its
    // end sync point. Returns false (and runs nothing) when the schedule cannot be built or the stage is invalid.
    [[nodiscard]] bool RunStage(StageType Stage, ContextType& Context);
    [[nodiscard]] bool IsRunning() const noexcept {
        return Running;
    }

    // Tie-order shuffle for tests: with a seed, systems that After/Before leave unordered against each other run in
    // a seeded random order instead of registration order (Bevy's schedule shuffle). A simulation whose result
    // changes with the seed depends on an order nobody declared. std::nullopt (the default) restores registration
    // order. Takes effect at the next Build().
    void SetTieOrderSeed(std::optional<u64> Seed) noexcept;
    [[nodiscard]] std::optional<u64> GetTieOrderSeed() const noexcept {
        return TieOrderSeed;
    }

    // Resolved order of a stage (empty until Build() succeeds).
    [[nodiscard]] std::vector<std::string> GetStageOrder(StageType Stage) const;
    // Sorted, unique Writes of every registered system of a stage, enabled or not (works before Build()).
    [[nodiscard]] std::vector<std::string> GetStageWrites(StageType Stage) const;

    // Schedule per stage with each system's constraints, access declarations and timings.
    [[nodiscard]] core::Json Inspect() const;

    // Access check: while on, RunStage records every component a system touches through its World
    // (WorldAccessRecorder) and reports components missing from the system's Reads/Writes, components
    // added or removed without being in Writes ("Name (write)"), and any component added or removed or
    // entity created or destroyed in a stage that does not change structure (StageRules). Off by default; Runtime turns
    // it on in builds with asserts. Violations accumulate until cleared.
    struct AccessViolation {
        std::string System;
        // Sorted entries: undeclared component names, "Name (write)" for a component added or removed
        // without being in Writes (or in a stage that does not change structure), "entities (create/destroy)" there.
        std::vector<std::string> Components;
    };
    void SetAccessCheckEnabled(bool Enabled) noexcept {
        AccessCheckEnabled = Enabled;
    }
    [[nodiscard]] bool IsAccessCheckEnabled() const noexcept {
        return AccessCheckEnabled;
    }
    [[nodiscard]] std::vector<AccessViolation> GetAccessViolations() const;
    void ClearAccessViolations() noexcept;

    // Called right before (Finished false) and after (Finished true) every system run, so a test can see what each
    // system changes (the write-owner audit). Empty = none.
    using RunObserver = std::function<void(const DescriptionType& System, bool Finished)>;
    void SetRunObserver(RunObserver InObserver) {
        Observer = std::move(InObserver);
    }

private:
    struct SystemEntry {
        DescriptionType Description;
        // A sync point (AddSyncPoint): applies queued commands, touches whatever they touch, so the access check skips
        // it.
        bool IsSyncPoint = false;
        bool Enabled = true;
        u64 RunCount = 0;
        f64 LastMs = 0.0;
        f64 TotalMs = 0.0;
        f64 MaxMs = 0.0;
        // Sorted components touched but not declared (access check).
        std::vector<std::string> UndeclaredAccess;
    };

    // Build's request edges (DescriptionType::Takes): sender -> taker within a stage. The error when two systems take
    // one request type, otherwise empty.
    [[nodiscard]] std::string AddRequestEdges(
        std::vector<std::vector<usize>>& Successors,
        std::vector<usize>& InDegree
    ) const;
    [[nodiscard]] SystemEntry* FindEntry(std::string_view Name) noexcept;
    void RecordUndeclaredAccess(SystemEntry& Entry, const WorldAccessRecorder& Recorder);
    [[nodiscard]] const SystemEntry* FindEntry(std::string_view Name) const noexcept;

    // Registration order; ties in a stage's order fall back to it.
    std::vector<SystemEntry> Systems;
    std::vector<std::string> EngineOrder;
    // Indices into Systems per stage, valid while !Dirty.
    std::vector<std::vector<usize>> StageOrder;
    bool Dirty = true;
    bool Running = false;
    bool AccessCheckEnabled = false;
    std::optional<u64> TieOrderSeed;
    std::string LastBuildError;
    RunObserver Observer;
};

// SystemScheduler (the game World's) is declared in plana/world/SystemSchedulerFwd.h.
extern template class BasicSystemScheduler<SystemStage>;

}  // namespace plana::world
