#pragma once

#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Random.h"
#include "plana/core/Timer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::world {

namespace detail {

[[nodiscard]] inline bool StopsNow(WhilePaused InPause, const FixedTime& Time) noexcept {
    switch (InPause) {
        case WhilePaused::Stops:
            return Time.IsPaused();
        case WhilePaused::RunsInGamePause:
            return Time.IsPausedByTools();
        case WhilePaused::RunsInAnyPause:
            return false;
    }
    return false;
}

[[nodiscard]] inline core::Json ToJsonArray(const std::vector<std::string>& Values) {
    core::Json Array = core::Json::MakeArray();
    for (const std::string& Value : Values) {
        Array.PushBack(Value);
    }
    return Array;
}

[[nodiscard]] inline std::string JoinNames(const std::vector<std::string>& Names) {
    std::string Joined;
    for (const std::string& Name : Names) {
        Joined += std::format("{}{}", Joined.empty() ? "" : ", ", Name);
    }
    return Joined;
}

[[nodiscard]] inline std::vector<std::string> NamesInBoth(const SystemAccess& First, const SystemAccess& Second) {
    std::vector<std::string> Shared;
    std::ranges::copy_if(First.Names(), std::back_inserter(Shared), [&Second](const std::string& Name) {
        return Second.Contains(Name);
    });
    return Shared;
}

struct SharedAccess {
    std::vector<std::string> WrittenByBoth;
    std::vector<std::string> SecondReadsFromFirst;
    std::vector<std::string> FirstReadsFromSecond;

    template <typename DescriptionType>
    [[nodiscard]] static SharedAccess Between(const DescriptionType& First, const DescriptionType& Second) {
        SharedAccess Shared{
            .WrittenByBoth = NamesInBoth(First.Writes, Second.Writes),
            .SecondReadsFromFirst = NamesInBoth(First.Writes, Second.Reads),
            .FirstReadsFromSecond = NamesInBoth(Second.Writes, First.Reads),
        };
        std::erase_if(Shared.SecondReadsFromFirst, [&](const std::string& Name) {
            return Second.Writes.Contains(Name);
        });
        std::erase_if(Shared.FirstReadsFromSecond, [&](const std::string& Name) {
            return First.Writes.Contains(Name);
        });
        return Shared;
    }

    [[nodiscard]] bool IsEmpty() const noexcept {
        return WrittenByBoth.empty() && SecondReadsFromFirst.empty() && FirstReadsFromSecond.empty();
    }
    [[nodiscard]] bool OrdersFirstBeforeSecond() const noexcept {
        return WrittenByBoth.empty() && !SecondReadsFromFirst.empty() && FirstReadsFromSecond.empty();
    }
    [[nodiscard]] bool OrdersSecondBeforeFirst() const noexcept {
        return WrittenByBoth.empty() && SecondReadsFromFirst.empty() && !FirstReadsFromSecond.empty();
    }
};

}  // namespace detail

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddSystem(DescriptionType Description) {
    if (Running) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("cannot add system '{}' while a stage is running", Description.Name)
        );
    }
    if (Description.Name.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "system name must not be empty");
    }
    if (!Description.Run) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("system '{}' has no Run function", Description.Name)
        );
    }
    if (!IsFixedTickStage(Description.Stage) && Description.InPause != WhilePaused::Stops) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "system '{}' sets InPause, but it is in the per-frame stage {}, which runs in every pause: leave "
                "InPause out",
                Description.Name,
                core::EnumName(Description.Stage)
            )
        );
    }
    if (FindEntry(Description.Name) != nullptr) {
        return core::Fail(core::ErrorCode::Refused, std::format("system '{}' is already registered", Description.Name));
    }

    SystemEntry Entry{};
    Entry.Timing.Name = core::StringId::FromText(Description.Name);
    Entry.Description = std::move(Description);
    Systems.push_back(std::move(Entry));
    Dirty = true;
    return {};
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddSystems(std::vector<DescriptionType> Descriptions) {
    for (DescriptionType& Description : Descriptions) {
        if (core::Result<void> Added = AddSystem(std::move(Description)); !Added) {
            return Added;
        }
    }
    return {};
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddSyncPoint(std::string Name, StageType Stage) {
    if (!DescribeStage(Stage).ChangesStructure) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "sync point '{}' is in the stage {}, which does not change structure (StageRules)",
                Name,
                core::EnumName(Stage)
            )
        );
    }
    DescriptionType Description{
        .Name = std::move(Name),
        .Stage = Stage,
        .InPause = IsFixedTickStage(Stage) ? WhilePaused::RunsInAnyPause : WhilePaused::Stops,
        .Run = [](ContextType& Context) {
            Context.TargetWorld->ApplyCommands();
        },
    };
    if (core::Result<void> Added = AddSystem(std::move(Description)); !Added) {
        return Added;
    }
    Systems.back().IsSyncPoint = true;
    return {};
}

template <typename StageType>
bool BasicSystemScheduler<StageType>::RemoveSystem(std::string_view Name) {
    if (Running) {
        PLANA_LOG_IN_CATEGORY(Error, World, "Cannot remove system '{}' while a stage is running", Name);
        return false;
    }
    const usize Removed = std::erase_if(Systems, [&](const SystemEntry& Entry) {
        return Entry.Description.Name == Name;
    });
    Dirty = Dirty || Removed > 0;
    return Removed > 0;
}

template <typename StageType>
usize BasicSystemScheduler<StageType>::RemoveSystemsWithPrefix(std::string_view Prefix) {
    if (Running) {
        PLANA_LOG_IN_CATEGORY(Error, World, "Cannot remove systems '{}*' while a stage is running", Prefix);
        return 0;
    }
    const usize Removed = std::erase_if(Systems, [&](const SystemEntry& Entry) {
        return Entry.Description.Name.starts_with(Prefix);
    });
    Dirty = Dirty || Removed > 0;
    return Removed;
}

template <typename StageType>
bool BasicSystemScheduler<StageType>::SetSystemEnabled(std::string_view Name, bool Enabled) {
    SystemEntry* Entry = FindEntry(Name);
    if (Entry == nullptr) {
        return false;
    }
    Entry->Enabled = Enabled;
    return true;
}

template <typename StageType>
bool BasicSystemScheduler<StageType>::HasSystem(std::string_view Name) const noexcept {
    return FindEntry(Name) != nullptr;
}

template <typename StageType>
bool BasicSystemScheduler<StageType>::IsSystemEnabled(std::string_view Name) const noexcept {
    const SystemEntry* Entry = FindEntry(Name);
    return Entry != nullptr && Entry->Enabled;
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::Build() {
    if (Running) {
        return core::Fail(core::ErrorCode::Refused, "cannot rebuild the schedule while a stage is running");
    }

    std::vector<OrderEdge> NewEdges;
    const auto OrderSystems = [&]() -> core::Result<StageOrders> {
        if (core::Result<void> Added = AddDeclaredEdges(NewEdges); !Added) {
            return core::Fail(std::move(Added).error());
        }
        if (core::Result<void> Added = AddMessageEdges(NewEdges); !Added) {
            return core::Fail(std::move(Added).error());
        }
        if (core::Result<void> Added = AddRequestEdges(NewEdges); !Added) {
            return core::Fail(std::move(Added).error());
        }
        core::Result<StageOrders> ByDeclaration = SortStages(NewEdges);
        if (!ByDeclaration) {
            return ByDeclaration;
        }
        AddAccessEdges(*ByDeclaration, NewEdges);
        if (core::Result<void> Added = AddScopeEdges(NewEdges); !Added) {
            return core::Fail(std::move(Added).error());
        }
        core::Result<StageOrders> ByAccess = SortStages(NewEdges);
        if (!ByAccess) {
            return ByAccess;
        }
        if (core::Result<void> Checked = CheckSharersAreOrdered(*ByAccess, NewEdges); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
        return ByAccess;
    };
    core::Result<StageOrders> Ordered = OrderSystems();
    if (!Ordered) {
        LastBuildError = Ordered.error().Message;
        StageOrder.clear();
        Edges.clear();
        Dirty = true;
        PLANA_LOG_IN_CATEGORY(Error, World, "System schedule build failed: {}", LastBuildError);
        return core::Fail(std::move(Ordered).error());
    }

    StageOrder = *std::move(Ordered);
    Edges = std::move(NewEdges);
    LastBuildError.clear();
    Dirty = false;
    return {};
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddDeclaredEdges(std::vector<OrderEdge>& OutEdges) const {
    const auto AddDeclared = [&](usize Index, const std::string& Name, bool RunsAfter) -> core::Result<void> {
        const DescriptionType& Description = Systems[Index].Description;
        const std::string_view Relation = RunsAfter ? "After" : "Before";
        const SystemEntry* const Found = FindEntry(Name);
        if (Found == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("system '{}' runs {} unknown system '{}'", Description.Name, Relation, Name)
            );
        }
        const auto Other = static_cast<usize>(Found - Systems.data());
        if (Other == Index) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("system '{}' cannot run {} itself", Description.Name, Relation)
            );
        }
        const StageType OtherStage = Found->Description.Stage;
        if (RunsAfter ? OtherStage > Description.Stage : OtherStage < Description.Stage) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "system '{}' ({}) runs {} '{}', which is in the {} stage {}",
                    Description.Name,
                    core::EnumName(Description.Stage),
                    Relation,
                    Name,
                    RunsAfter ? "later" : "earlier",
                    core::EnumName(OtherStage)
                )
            );
        }
        if (OtherStage == Description.Stage) {
            OutEdges.push_back({
                .From = RunsAfter ? Other : Index,
                .To = RunsAfter ? Index : Other,
                .Reason = std::format("{} in {}", Relation, Description.Name),
            });
        }
        return {};
    };
    for (usize Index = 0; Index < Systems.size(); ++Index) {
        for (const std::string& Name : Systems[Index].Description.After) {
            if (core::Result<void> Added = AddDeclared(Index, Name, true); !Added) {
                return Added;
            }
        }
        for (const std::string& Name : Systems[Index].Description.Before) {
            if (core::Result<void> Added = AddDeclared(Index, Name, false); !Added) {
                return Added;
            }
        }
    }
    return {};
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddMessageEdges(std::vector<OrderEdge>& OutEdges) const {
    for (usize Reader = 0; Reader < Systems.size(); ++Reader) {
        const DescriptionType& ReaderDescription = Systems[Reader].Description;
        for (const std::string& Message : ReaderDescription.Reads.MessageNames()) {
            for (usize Writer = 0; Writer < Systems.size(); ++Writer) {
                const DescriptionType& WriterDescription = Systems[Writer].Description;
                if (Writer == Reader ||
                    std::ranges::find(WriterDescription.Writes.MessageNames(), Message) ==
                        WriterDescription.Writes.MessageNames().end()) {
                    continue;
                }
                if (WriterDescription.Stage > ReaderDescription.Stage) {
                    return core::Fail(
                        core::ErrorCode::InvalidData,
                        std::format(
                            "system '{}' ({}) reads {}, which '{}' writes in the later stage {}: move the reader to "
                            "{} or later",
                            ReaderDescription.Name,
                            core::EnumName(ReaderDescription.Stage),
                            Message,
                            WriterDescription.Name,
                            core::EnumName(WriterDescription.Stage),
                            core::EnumName(WriterDescription.Stage)
                        )
                    );
                }
                if (WriterDescription.Stage == ReaderDescription.Stage) {
                    OutEdges.push_back({.From = Writer, .To = Reader, .Reason = std::format("reads {}", Message)});
                }
            }
        }
    }
    return {};
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddRequestEdges(std::vector<OrderEdge>& OutEdges) const {
    std::map<std::string, usize> Takers;
    for (const auto& [Index, System] : std::views::enumerate(Systems)) {
        for (const std::string& Request : System.Description.Takes.Names()) {
            const auto [Taker, IsFirst] = Takers.try_emplace(Request, static_cast<usize>(Index));
            if (!IsFirst) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "request {} is taken by both '{}' and '{}'; one system takes each request type",
                        Request,
                        Systems[Taker->second].Description.Name,
                        System.Description.Name
                    )
                );
            }
        }
    }
    for (const auto& [Index, Sender] : std::views::enumerate(Systems)) {
        for (const std::string& Request : Sender.Description.Sends.Names()) {
            const auto Taker = Takers.find(Request);
            if (Taker != Takers.end() && Taker->second != static_cast<usize>(Index) &&
                Systems[Taker->second].Description.Stage == Sender.Description.Stage) {
                OutEdges.push_back({
                    .From = static_cast<usize>(Index),
                    .To = Taker->second,
                    .Reason = std::format("takes {}", Request),
                });
            }
        }
    }
    return {};
}

template <typename StageType>
void BasicSystemScheduler<StageType>::AddAccessEdges(const StageOrders& Order, std::vector<OrderEdge>& OutEdges) const {
    for (const UnorderedPair& Pair : ListUnorderedPairs(Order, OutEdges)) {
        if (Pair.Shared.OrdersFirstBeforeSecond()) {
            OutEdges.push_back({
                .From = Pair.First,
                .To = Pair.Second,
                .Reason = std::format("reads {}", detail::JoinNames(Pair.Shared.SecondReadsFromFirst)),
            });
        } else if (Pair.Shared.OrdersSecondBeforeFirst()) {
            OutEdges.push_back({
                .From = Pair.Second,
                .To = Pair.First,
                .Reason = std::format("reads {}", detail::JoinNames(Pair.Shared.FirstReadsFromSecond)),
            });
        }
    }
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::AddScopeEdges(std::vector<OrderEdge>& OutEdges) const {
    for (usize Scoped = 0; Scoped < Systems.size(); ++Scoped) {
        const DescriptionType& ScopedDescription = Systems[Scoped].Description;
        const WriteScope& Scope = ScopedDescription.WritesOnly;
        for (usize Other = 0; Other < Systems.size() && !Scope.OnlyWith.IsEmpty(); ++Other) {
            const DescriptionType& OtherDescription = Systems[Other].Description;
            const std::vector<std::string> WrittenByBoth =
                detail::NamesInBoth(ScopedDescription.Writes, OtherDescription.Writes);
            if (Other == Scoped || ScopedDescription.OnlyIn.Excludes(OtherDescription.OnlyIn) ||
                OtherDescription.Stage != ScopedDescription.Stage || WrittenByBoth.empty() ||
                !detail::NamesInBoth(Scope.OnlyWith, OtherDescription.Reads.With(OtherDescription.Writes)).empty()) {
                continue;
            }
            // Sorted again for each pair: an edge added before may already order this one.
            const core::Result<StageOrders> Order = SortStages(OutEdges);
            if (!Order) {
                return core::Fail(Order.error());
            }
            const std::vector<std::vector<bool>> RunsBefore = FindRunsBefore(*Order, OutEdges);
            if (RunsBefore[Scoped][Other] || RunsBefore[Other][Scoped]) {
                continue;
            }
            const bool OthersFirst = Scope.Order == ScopeOrder::AfterOthers;
            OutEdges.push_back({
                .From = OthersFirst ? Other : Scoped,
                .To = OthersFirst ? Scoped : Other,
                .Reason = std::format(
                    "'{}' writes {} only with {}",
                    ScopedDescription.Name,
                    detail::JoinNames(WrittenByBoth),
                    detail::JoinNames(Scope.OnlyWith.Names())
                ),
            });
        }
    }
    return {};
}

template <typename StageType>
std::vector<usize> BasicSystemScheduler<StageType>::ListSystemsIn(StageType Stage) const {
    std::vector<usize> Found;
    for (const auto& [Index, System] : std::views::enumerate(Systems)) {
        if (System.Description.Stage == Stage) {
            Found.push_back(static_cast<usize>(Index));
        }
    }
    return Found;
}

template <typename StageType>
auto BasicSystemScheduler<StageType>::SortStages(const std::vector<OrderEdge>& UsedEdges) const
    -> core::Result<StageOrders> {
    const usize Count = Systems.size();
    std::vector<std::vector<usize>> Successors(Count);
    std::vector<usize> InDegree(Count, 0);
    for (const OrderEdge& Edge : UsedEdges) {
        Successors[Edge.From].push_back(Edge.To);
        ++InDegree[Edge.To];
    }
    const auto TiePriority = [this](usize Index) {
        return TieOrderSeed.has_value()
            ? core::RandomStream::FromKeys({*TieOrderSeed, static_cast<u64>(Index)}).NextU64()
            : static_cast<u64>(Index);
    };
    StageOrders Order;
    for (const StageType Stage : StagesOf<StageType>) {
        std::vector<usize> Waiting = ListSystemsIn(Stage);
        std::ranges::stable_sort(Waiting, {}, TiePriority);
        std::vector<usize>& Placed = Order.emplace_back();
        while (!Waiting.empty()) {
            const auto Ready = std::ranges::find(Waiting, 0u, [&InDegree](usize Index) {
                return InDegree[Index];
            });
            if (Ready == Waiting.end()) {
                return core::Fail(core::ErrorCode::InvalidData, DescribeCycle(Waiting, UsedEdges));
            }
            Placed.push_back(*Ready);
            Waiting.erase(Ready);
            for (const usize Next : Successors[Placed.back()]) {
                --InDegree[Next];
            }
        }
    }
    return Order;
}

template <typename StageType>
std::string BasicSystemScheduler<StageType>::DescribeCycle(
    const std::vector<usize>& Waiting,
    const std::vector<OrderEdge>& UsedEdges
) const {
    std::vector<const OrderEdge*> Path;
    std::vector<usize> Visited;
    usize Current = Waiting.back();
    while (std::ranges::find(Visited, Current) == Visited.end()) {
        Visited.push_back(Current);
        const auto Incoming = std::ranges::find_if(UsedEdges, [&](const OrderEdge& Edge) {
            return Edge.To == Current && std::ranges::contains(Waiting, Edge.From);
        });
        Path.push_back(&*Incoming);
        Current = Incoming->From;
    }
    const auto Start = static_cast<usize>(std::ranges::find(Visited, Current) - Visited.begin());
    std::string Cycle = std::format("'{}'", Systems[Current].Description.Name);
    for (usize Step = Path.size(); Step-- > Start;) {
        Cycle += std::format(" -> '{}' ({})", Systems[Path[Step]->To].Description.Name, Path[Step]->Reason);
    }
    return std::format(
        "ordering cycle in stage {}: {}. A system runs after the writers of what it reads; to read the value of the "
        "last tick instead, add Before with the writer's name",
        core::EnumName(Systems[Current].Description.Stage),
        Cycle
    );
}

template <typename StageType>
std::vector<std::vector<bool>> BasicSystemScheduler<StageType>::FindRunsBefore(
    const StageOrders& Order,
    const std::vector<OrderEdge>& UsedEdges
) const {
    std::vector<std::vector<usize>> Successors(Systems.size());
    for (const OrderEdge& Edge : UsedEdges) {
        Successors[Edge.From].push_back(Edge.To);
    }
    std::vector<std::vector<bool>> RunsBefore(Systems.size(), std::vector<bool>(Systems.size(), false));
    for (const std::vector<usize>& Stage : Order) {
        for (const usize Earlier : std::views::reverse(Stage)) {
            for (const usize Next : Successors[Earlier]) {
                RunsBefore[Earlier][Next] = true;
                for (const usize Later : Stage) {
                    RunsBefore[Earlier][Later] = RunsBefore[Earlier][Later] || RunsBefore[Next][Later];
                }
            }
        }
    }
    return RunsBefore;
}

template <typename StageType>
struct BasicSystemScheduler<StageType>::UnorderedPair {
    usize First = 0;
    usize Second = 0;
    detail::SharedAccess Shared;
};

template <typename StageType>
auto BasicSystemScheduler<StageType>::ListUnorderedPairs(
    const StageOrders& Order,
    const std::vector<OrderEdge>& UsedEdges
) const -> std::vector<UnorderedPair> {
    const std::vector<std::vector<bool>> RunsBefore = FindRunsBefore(Order, UsedEdges);
    std::vector<UnorderedPair> Pairs;
    for (const std::vector<usize>& Stage : Order) {
        std::span<const usize> Later = Stage;
        while (!Later.empty()) {
            const usize First = Later.front();
            Later = Later.subspan(1);
            for (const usize Second : Later) {
                const DescriptionType& FirstDescription = Systems[First].Description;
                const DescriptionType& SecondDescription = Systems[Second].Description;
                if (RunsBefore[First][Second] || FirstDescription.OnlyIn.Excludes(SecondDescription.OnlyIn)) {
                    continue;
                }
                auto Shared = detail::SharedAccess::Between(FirstDescription, SecondDescription);
                if (!Shared.IsEmpty()) {
                    Pairs.push_back({.First = First, .Second = Second, .Shared = std::move(Shared)});
                }
            }
        }
    }
    return Pairs;
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::CheckSharersAreOrdered(
    const StageOrders& Order,
    const std::vector<OrderEdge>& UsedEdges
) const {
    std::string Unordered;
    for (const UnorderedPair& Pair : ListUnorderedPairs(Order, UsedEdges)) {
        const DescriptionType& First = Systems[Pair.First].Description;
        const detail::SharedAccess& Shared = Pair.Shared;
        const std::string Conflict = Shared.WrittenByBoth.empty()
            ? std::format(
                  "each reads what the other writes ({}, {})",
                  detail::JoinNames(Shared.FirstReadsFromSecond),
                  detail::JoinNames(Shared.SecondReadsFromFirst)
              )
            : std::format("both write {}", detail::JoinNames(Shared.WrittenByBoth));
        Unordered += std::format(
            "{}systems '{}' and '{}' ({}) have no order, but {}: add After or Before to one of them",
            Unordered.empty() ? "" : "; ",
            First.Name,
            Systems[Pair.Second].Description.Name,
            core::EnumName(First.Stage),
            Conflict
        );
    }
    if (!Unordered.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Unordered));
    }
    return {};
}

template <typename StageType>
core::Json BasicSystemScheduler<StageType>::DescribeRunsAfter(
    usize Index,
    const std::vector<std::vector<bool>>& RunsBefore
) const {
    core::Json RunsAfter = core::Json::MakeArray();
    for (const OrderEdge& Edge : Edges) {
        const bool Implied = std::ranges::any_of(Edges, [&](const OrderEdge& Other) {
            return Other.To == Index && RunsBefore[Edge.From][Other.From];
        });
        if (Edge.To == Index && !Implied) {
            RunsAfter.PushBack(core::Json{{"system", Systems[Edge.From].Description.Name}, {"because", Edge.Reason}});
        }
    }
    return RunsAfter;
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::RunStage(StageType Stage, ContextType& Context) {
    if (Running) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("stage {} cannot run while another stage is running", core::EnumName(Stage))
        );
    }
    if (Dirty) {
        if (core::Result<void> Built = Build(); !Built) {
            return core::Fail(std::move(Built).error().WithContext("the system schedule does not build"));
        }
    }

    struct RunningScope {
        bool& Flag;
        explicit RunningScope(bool& InFlag) noexcept
            : Flag(InFlag) {
            Flag = true;
        }
        ~RunningScope() noexcept {
            Flag = false;
        }
        RunningScope(const RunningScope&) = delete;
        RunningScope& operator=(const RunningScope&) = delete;
        RunningScope(RunningScope&&) = delete;
        RunningScope& operator=(RunningScope&&) = delete;
    } const Scope(Running);

    const auto* const Time = (Context.TargetWorld != nullptr)
        ? std::as_const(*Context.TargetWorld).template TryGetResource<FixedTime>()
        : nullptr;
    const bool OnHost = Context.TargetWorld == nullptr || Context.TargetWorld->IsHost();
    const u64 LogTick = (Time != nullptr) ? Time->Tick : 0;

    Context.Stage = Stage;
    core::Timer SystemTimer;
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        SystemEntry& Entry = Systems[Index];
        if (!Entry.Enabled || (Entry.Description.Machines == RunsOn::HostOnly && !OnHost) ||
            (Time != nullptr && IsFixedTickStage(Stage) && detail::StopsNow(Entry.Description.InPause, *Time))) {
            continue;
        }
        SystemTimer.Reset();
        if (Observer) {
            Observer(Entry.Description, false);
        }
        {
            PLANA_PROFILE_SCOPE_TEXT(Entry.Description.Name);
            const core::LogContextScope LogScope(Entry.Description.Name, LogTick);
            Entry.Description.Run(Context);
        }
        if (Observer) {
            Observer(Entry.Description, true);
        }
        const f64 ElapsedMs = SystemTimer.ElapsedMs();
        SystemTiming& Timing = Entry.Timing;
        ++Timing.RunCount;
        Timing.LastMs = ElapsedMs;
        Timing.FrameMs += ElapsedMs;
        Timing.TotalMs += ElapsedMs;
        Timing.MaxMs = std::max(Timing.MaxMs, ElapsedMs);
    }
    if (DescribeStage(Stage).ChangesStructure && Context.TargetWorld != nullptr) {
        Context.TargetWorld->ApplyCommands();
    }
    return {};
}

template <typename StageType>
std::vector<std::string> BasicSystemScheduler<StageType>::GetStageOrder(StageType Stage) const {
    std::vector<std::string> Names;
    if (Dirty) {
        return Names;
    }
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        Names.push_back(Systems[Index].Description.Name);
    }
    return Names;
}

template <typename StageType>
std::vector<std::string> BasicSystemScheduler<StageType>::GetStageWrites(StageType Stage) const {
    std::vector<std::string> Writes;
    for (const SystemEntry& Entry : Systems) {
        if (Entry.Description.Stage == Stage) {
            const std::vector<std::string>& Declared = Entry.Description.Writes.Names();
            Writes.insert(Writes.end(), Declared.begin(), Declared.end());
        }
    }
    std::ranges::sort(Writes);
    const auto Duplicates = std::ranges::unique(Writes);
    Writes.erase(Duplicates.begin(), Duplicates.end());
    return Writes;
}

template <typename StageType>
core::Json BasicSystemScheduler<StageType>::Inspect() const {
    const std::vector<std::vector<bool>> RunsBefore =
        Dirty ? std::vector<std::vector<bool>>{} : FindRunsBefore(StageOrder, Edges);
    core::Json Stages = core::Json::MakeObject();
    for (const StageType Stage : StagesOf<StageType>) {
        core::Json StageSystems = core::Json::MakeArray();
        for (const usize Index : Dirty ? ListSystemsIn(Stage) : StageOrder[static_cast<usize>(Stage)]) {
            const SystemEntry& Entry = Systems[Index];
            core::Json Described{
                {"name", Entry.Description.Name},
                {"sync_point", Entry.IsSyncPoint},
                {"enabled", Entry.Enabled},
                {"after", detail::ToJsonArray(Entry.Description.After)},
                {"before", detail::ToJsonArray(Entry.Description.Before)},
                {"runs_after", Dirty ? core::Json::MakeArray() : DescribeRunsAfter(Index, RunsBefore)},
                {"reads", detail::ToJsonArray(Entry.Description.Reads.Names())},
                {"writes", detail::ToJsonArray(Entry.Description.Writes.Names())},
                {"sends", detail::ToJsonArray(Entry.Description.Sends.Names())},
                {"takes", detail::ToJsonArray(Entry.Description.Takes.Names())},
                {"runs_on", core::EnumName(Entry.Description.Machines)},
                {"run_count", Entry.Timing.RunCount},
            };
            if (IsFixedTickStage(Stage)) {
                Described["while_paused"] = core::EnumName(Entry.Description.InPause);
            }
            StageSystems.PushBack(std::move(Described));
        }
        Stages[std::string(core::EnumName(Stage))] = std::move(StageSystems);
    }

    core::Json SyncPoints = core::Json::MakeArray();
    SyncPoints.PushBack("frame_start");
    for (const StageType Stage : StagesOf<StageType>) {
        if (!DescribeStage(Stage).ChangesStructure) {
            continue;
        }
        for (const SystemEntry& Entry : Systems) {
            if (Entry.IsSyncPoint && Entry.Description.Stage == Stage) {
                SyncPoints.PushBack(Entry.Description.Name);
            }
        }
        SyncPoints.PushBack(std::format("{}.end", core::EnumName(Stage)));
    }

    return core::Json{
        {"subsystem", "plana::world::SystemScheduler"},
        {"built", !Dirty},
        {"sync_points", std::move(SyncPoints)},
        {"build_error", LastBuildError},
        {"system_count", Systems.size()},
        {"tie_order_seed", TieOrderSeed.has_value() ? core::Json(*TieOrderSeed) : core::Json(nullptr)},
        {"stages", std::move(Stages)},
    };
}

template <typename StageType>
void BasicSystemScheduler<StageType>::SetTieOrderSeed(std::optional<u64> Seed) noexcept {
    if (TieOrderSeed != Seed) {
        TieOrderSeed = Seed;
        Dirty = true;
    }
}

}  // namespace plana::world
