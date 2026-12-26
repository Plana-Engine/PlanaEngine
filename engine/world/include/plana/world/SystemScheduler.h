#pragma once

#include <algorithm>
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
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/EngineService.h"
#include "plana/world/Message.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {

class World;

enum class SystemStage : u8 {
    Input = 0,  // turn input, UI and cutscenes into what characters should do
    PrePhysics = 1,  // move things physics must see this tick
    Physics = 2,  // Transforms into physics, the step, and back
    PostPhysics = 3,  // correct what physics placed, before the camera and the game rules see it
    Gameplay = 4,  // the camera, interaction, AI and the game rules
    Animation = 5,  // poses, then the particles and sounds they place
    StateTransition = 6,  // game state changes (AddOnEnter, AddOnExit)
    FrameUpdate = 7,  // engine only, once per frame: what to draw between two ticks
    Extract = 8,  // engine only: the data the renderer takes
    Render = 9,  // no systems, only the time drawing takes
};

enum class StageClock : u8 {
    FixedTick,
    Frame,
};

struct StageRules {
    StageClock Clock = StageClock::FixedTick;
    bool ChangesStructure = true;
};

[[nodiscard]] constexpr StageRules DescribeStage(SystemStage Stage) noexcept {
    switch (Stage) {
        case SystemStage::Input:
        case SystemStage::PrePhysics:
        case SystemStage::Physics:
        case SystemStage::PostPhysics:
        case SystemStage::Gameplay:
        case SystemStage::Animation:
        case SystemStage::StateTransition:
            return StageRules{.Clock = StageClock::FixedTick, .ChangesStructure = true};
        case SystemStage::FrameUpdate:
        case SystemStage::Extract:
        case SystemStage::Render:
            return StageRules{.Clock = StageClock::Frame, .ChangesStructure = false};
    }
    return StageRules{};
}

template <typename StageType>
concept SchedulerStage = std::is_enum_v<StageType> && requires(StageType Stage) {
    { DescribeStage(Stage) } -> std::same_as<StageRules>;
};

template <SchedulerStage StageType>
inline constexpr auto StagesOf = core::EnumValues<StageType>;

template <SchedulerStage StageType>
inline constexpr usize StageCount = StagesOf<StageType>.size();

template <SchedulerStage StageType>
[[nodiscard]] constexpr bool IsFixedTickStage(StageType Stage) noexcept {
    return DescribeStage(Stage).Clock == StageClock::FixedTick;
}

template <SchedulerStage StageType>
struct BasicSystemContext {
    World* TargetWorld = nullptr;
    StageType Stage = StagesOf<StageType>.front();
};
using SystemContext = BasicSystemContext<SystemStage>;

template <typename ResourceType>
concept NamedResource = requires {
    { ResourceType::ResourceName } -> std::convertible_to<std::string_view>;
};

template <typename AccessType>
concept DeclarableAccess = NamedResource<AccessType> || EngineService<AccessType> || requires {
    { AccessType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
};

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

    [[nodiscard]] SystemAccess With(const SystemAccess& Other) const;

    [[nodiscard]] const std::vector<std::string>& Names() const noexcept {
        return NameList;
    }
    [[nodiscard]] bool Contains(std::string_view Name) const noexcept;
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
        } else {
            return AccessType::DescribeType().Name;
        }
    }
    template <DeclarableAccess AccessType>
    void AddMessage() {
        if constexpr (ReflectableMessage<AccessType>) {
            AddUnique(MessageList, AccessType::DescribeType().Name);
        }
    }
    void Add(std::string_view Name);
    static void AddUnique(std::vector<std::string>& List, std::string_view Name);

    std::vector<std::string> NameList;
    std::vector<std::string> MessageList;
};

template <DeclarableAccess... AccessTypes>
[[nodiscard]] SystemAccess Access() {
    return SystemAccess::Of<AccessTypes...>();
}

// Systems with different Cases of one Switch never run in the same tick, so they need no order between them.
struct SystemCase {
    core::StringId Switch{};
    core::StringId Case{};

    [[nodiscard]] bool Excludes(const SystemCase& Other) const noexcept {
        return !Switch.IsEmpty() && Switch == Other.Switch && Case != Other.Case;
    }
};

enum class ScopeOrder : u8 {
    AfterOthers,
    BeforeOthers,
};

// For a system that writes only entities with one of these components: the camera rig moves cameras, nothing else.
// A system that writes the same data and names none of them means other entities, so it needs no After or Before; this
// system runs on the side given here.
struct WriteScope {
    SystemAccess OnlyWith{};
    ScopeOrder Order = ScopeOrder::AfterOthers;
};

// Only for a fixed-tick system: the systems of a per-frame stage run in every pause. It stops with the simulation
// unless it says how much further it runs. GamePause: a menu or another paused game state. AnyPause: also a pause from
// the Editor or an agent, and a frame that shows edits without a tick.
enum class WhilePaused : u8 {
    Stops,
    RunsInGamePause,
    RunsInAnyPause,
};

// HostOnly: a system that decides what happens to everyone, such as spawning a wave or ending the match. The others see
// what it changed in replicated entities and resources. A system that moves entities or draws them runs on every
// machine and leaves alone what another machine steers (IsSteeredElsewhere).
enum class RunsOn : u8 {
    EveryMachine,
    HostOnly,
};

template <SchedulerStage StageType>
struct BasicSystemDescription {
    std::string Name{};
    StageType Stage = StagesOf<StageType>.front();
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
    SystemAccess Reads{};
    SystemAccess Writes{};
    SystemAccess Sends{};
    SystemAccess Takes{};
    WriteScope WritesOnly{};
    SystemCase OnlyIn{};
    WhilePaused InPause = WhilePaused::Stops;
    RunsOn Machines = RunsOn::EveryMachine;
    std::function<void(BasicSystemContext<StageType>&)> Run{};
};
using SystemDescription = BasicSystemDescription<SystemStage>;

struct SystemTiming {
    core::StringId Name{};
    u64 RunCount = 0;
    f64 LastMs = 0.0;
    f64 FrameMs = 0.0;
    f64 TotalMs = 0.0;
    f64 MaxMs = 0.0;
};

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

    [[nodiscard]] core::Result<void> AddSystem(DescriptionType Description);
    // Adds them in this order and stops at the first one it refuses.
    [[nodiscard]] core::Result<void> AddSystems(std::vector<DescriptionType> Descriptions);
    [[nodiscard]] bool RemoveSystem(std::string_view Name);
    usize RemoveSystemsWithPrefix(std::string_view Prefix);
    [[nodiscard]] bool SetSystemEnabled(std::string_view Name, bool Enabled);

    [[nodiscard]] bool HasSystem(std::string_view Name) const noexcept;
    [[nodiscard]] bool IsSystemEnabled(std::string_view Name) const noexcept;
    [[nodiscard]] usize GetSystemCount() const noexcept {
        return Systems.size();
    }

    [[nodiscard]] core::Result<void> AddSyncPoint(std::string Name, StageType Stage);

    [[nodiscard]] core::Result<void> Build();
    [[nodiscard]] bool IsBuilt() const noexcept {
        return !Dirty;
    }

    [[nodiscard]] core::Result<void> RunStage(StageType Stage, ContextType& Context);
    [[nodiscard]] bool IsRunning() const noexcept {
        return Running;
    }

    void SetTieOrderSeed(std::optional<u64> Seed) noexcept;
    [[nodiscard]] std::optional<u64> TryGetTieOrderSeed() const noexcept {
        return TieOrderSeed;
    }

    [[nodiscard]] std::vector<std::string> GetStageOrder(StageType Stage) const;
    [[nodiscard]] std::vector<std::string> GetStageWrites(StageType Stage) const;

    [[nodiscard]] core::Json Inspect() const;

    template <typename Visitor>
    void ForEachSystemTiming(Visitor&& Visit) const {
        for (const SystemEntry& Entry : Systems) {
            Visit(Entry.Description, Entry.Timing);
        }
    }
    void EndTimingFrame() noexcept {
        for (SystemEntry& Entry : Systems) {
            Entry.Timing.FrameMs = 0.0;
        }
    }
    void ResetTimingPeaks() noexcept {
        for (SystemEntry& Entry : Systems) {
            Entry.Timing.MaxMs = Entry.Timing.LastMs;
        }
    }

    using RunObserver = std::function<void(const DescriptionType& System, bool Finished)>;
    void SetRunObserver(RunObserver InObserver) {
        Observer = std::move(InObserver);
    }

private:
    struct SystemEntry {
        DescriptionType Description;
        bool IsSyncPoint = false;
        bool Enabled = true;
        SystemTiming Timing{};
    };

    struct OrderEdge {
        usize From = 0;
        usize To = 0;
        std::string Reason;
    };

    // The system indices of each stage in the order they run.
    using StageOrders = std::vector<std::vector<usize>>;
    // Two systems of one stage that share data and have no order, first and second as they run now.
    struct UnorderedPair;

    [[nodiscard]] core::Result<void> AddDeclaredEdges(std::vector<OrderEdge>& OutEdges) const;
    [[nodiscard]] core::Result<void> AddMessageEdges(std::vector<OrderEdge>& OutEdges) const;
    [[nodiscard]] core::Result<void> AddRequestEdges(std::vector<OrderEdge>& OutEdges) const;
    void AddAccessEdges(const StageOrders& Order, std::vector<OrderEdge>& OutEdges) const;
    [[nodiscard]] core::Result<void> AddScopeEdges(std::vector<OrderEdge>& OutEdges) const;
    [[nodiscard]] std::vector<usize> ListSystemsIn(StageType Stage) const;
    [[nodiscard]] core::Result<StageOrders> SortStages(const std::vector<OrderEdge>& UsedEdges) const;
    [[nodiscard]] std::string DescribeCycle(
        const std::vector<usize>& Waiting,
        const std::vector<OrderEdge>& UsedEdges
    ) const;
    [[nodiscard]] std::vector<std::vector<bool>> FindRunsBefore(
        const StageOrders& Order,
        const std::vector<OrderEdge>& UsedEdges
    ) const;
    [[nodiscard]] std::vector<UnorderedPair> ListUnorderedPairs(
        const StageOrders& Order,
        const std::vector<OrderEdge>& UsedEdges
    ) const;
    [[nodiscard]] core::Result<void> CheckSharersAreOrdered(
        const StageOrders& Order,
        const std::vector<OrderEdge>& UsedEdges
    ) const;
    [[nodiscard]] core::Json DescribeRunsAfter(usize Index, const std::vector<std::vector<bool>>& RunsBefore) const;
    [[nodiscard]] auto* FindEntry(this auto& Self, std::string_view Name) noexcept {
        const auto Found = std::ranges::find(Self.Systems, Name, [](const SystemEntry& Entry) -> std::string_view {
            return Entry.Description.Name;
        });
        return Found != Self.Systems.end() ? &*Found : nullptr;
    }

    std::vector<SystemEntry> Systems;
    std::vector<OrderEdge> Edges;
    StageOrders StageOrder;
    bool Dirty = true;
    bool Running = false;
    std::optional<u64> TieOrderSeed;
    std::string LastBuildError;
    RunObserver Observer;
};

extern template class BasicSystemScheduler<SystemStage>;

}  // namespace plana::world
