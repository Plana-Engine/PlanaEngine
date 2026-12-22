#pragma once

#include <algorithm>
#include <format>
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

[[nodiscard]] inline core::Json ToJsonArray(const std::vector<std::string>& Values) {
    core::Json Array = core::Json::MakeArray();
    for (const std::string& Value : Values) {
        Array.PushBack(Value);
    }
    return Array;
}

[[nodiscard]] inline std::string DescribeSharedWrites(
    const SystemAccess& FirstReads,
    const SystemAccess& FirstWrites,
    const SystemAccess& SecondReads,
    const SystemAccess& SecondWrites
) {
    std::string Shared;
    const auto AddShared = [&Shared](const std::string& Name) {
        Shared += std::format("{}{}", Shared.empty() ? "" : ", ", Name);
    };
    for (const std::string& Name : FirstWrites.Names()) {
        if (SecondReads.Contains(Name) || SecondWrites.Contains(Name)) {
            AddShared(Name);
        }
    }
    for (const std::string& Name : SecondWrites.Names()) {
        if (FirstReads.Contains(Name) && !FirstWrites.Contains(Name)) {
            AddShared(Name);
        }
    }
    return Shared;
}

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
void BasicSystemScheduler<StageType>::RunFrameStartSyncPoint(World& TargetWorld) {
    TargetWorld.ApplyCommands();
}

template <typename StageType>
bool BasicSystemScheduler<StageType>::RemoveSystem(std::string_view Name) {
    if (Running) {
        PLANA_LOG_IN_CATEGORY(Error, World, "Cannot remove system '{}' while a stage is running", Name);
        return false;
    }
    const auto Found = std::ranges::find_if(Systems, [&](const SystemEntry& Entry) {
        return Entry.Description.Name == Name;
    });
    if (Found == Systems.end()) {
        return false;
    }
    Systems.erase(Found);
    Dirty = true;
    return true;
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
    if (Removed > 0) {
        Dirty = true;
    }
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
void BasicSystemScheduler<StageType>::SetEngineOrder(std::vector<std::string> Order) {
    EngineOrder = std::move(Order);
    Dirty = true;
}

template <typename StageType>
core::Result<void> BasicSystemScheduler<StageType>::Build() {
    if (Running) {
        return core::Fail(core::ErrorCode::Refused, "cannot rebuild the schedule while a stage is running");
    }

    const usize Count = Systems.size();
    auto IndexOf = [&](std::string_view Name) -> usize {
        for (usize Index = 0; Index < Count; ++Index) {
            if (Systems[Index].Description.Name == Name) {
                return Index;
            }
        }
        return Count;
    };

    std::vector<std::vector<usize>> Successors(Count);
    std::vector<usize> InDegree(Count, 0);
    auto Fail = [&](std::string Message) {
        LastBuildError = Message;
        StageOrder.clear();
        Dirty = true;
        PLANA_LOG_IN_CATEGORY(Error, World, "System schedule build failed: {}", LastBuildError);
        return core::Fail(core::ErrorCode::InvalidData, std::move(Message));
    };

    usize Previous = Count;
    for (const std::string& Name : EngineOrder) {
        const usize Current = IndexOf(Name);
        if (Current == Count) {
            return Fail(std::format("the engine order names unknown system '{}'", Name));
        }
        if (Previous != Count) {
            const StageType PreviousStage = Systems[Previous].Description.Stage;
            const StageType CurrentStage = Systems[Current].Description.Stage;
            if (CurrentStage < PreviousStage) {
                return Fail(
                    std::format(
                        "the engine order lists '{}' ({}) after '{}' of the later stage {}",
                        Name,
                        core::EnumName(CurrentStage),
                        Systems[Previous].Description.Name,
                        core::EnumName(PreviousStage)
                    )
                );
            }
            if (CurrentStage == PreviousStage) {
                Successors[Previous].push_back(Current);
                ++InDegree[Current];
            }
        }
        Previous = Current;
    }

    for (usize Index = 0; Index < Count; ++Index) {
        const DescriptionType& Description = Systems[Index].Description;
        for (const std::string& Name : Description.After) {
            const usize Other = IndexOf(Name);
            if (Other == Count) {
                return Fail(std::format("system '{}' runs After unknown system '{}'", Description.Name, Name));
            }
            if (Other == Index) {
                return Fail(std::format("system '{}' cannot run After itself", Description.Name));
            }
            const StageType OtherStage = Systems[Other].Description.Stage;
            if (OtherStage > Description.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs After '{}', which is in the later stage {}",
                        Description.Name,
                        core::EnumName(Description.Stage),
                        Name,
                        core::EnumName(OtherStage)
                    )
                );
            }
            if (OtherStage == Description.Stage) {
                Successors[Other].push_back(Index);
                ++InDegree[Index];
            }
        }
        for (const std::string& Name : Description.Before) {
            const usize Other = IndexOf(Name);
            if (Other == Count) {
                return Fail(std::format("system '{}' runs Before unknown system '{}'", Description.Name, Name));
            }
            if (Other == Index) {
                return Fail(std::format("system '{}' cannot run Before itself", Description.Name));
            }
            const StageType OtherStage = Systems[Other].Description.Stage;
            if (OtherStage < Description.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs Before '{}', which is in the earlier stage {}",
                        Description.Name,
                        core::EnumName(Description.Stage),
                        Name,
                        core::EnumName(OtherStage)
                    )
                );
            }
            if (OtherStage == Description.Stage) {
                Successors[Index].push_back(Other);
                ++InDegree[Other];
            }
        }
    }

    for (usize Reader = 0; Reader < Count; ++Reader) {
        const DescriptionType& ReaderDescription = Systems[Reader].Description;
        for (const std::string& Message : ReaderDescription.Reads.MessageNames()) {
            for (usize Writer = 0; Writer < Count; ++Writer) {
                const DescriptionType& WriterDescription = Systems[Writer].Description;
                if (Writer == Reader ||
                    std::ranges::find(WriterDescription.Writes.MessageNames(), Message) ==
                        WriterDescription.Writes.MessageNames().end()) {
                    continue;
                }
                if (WriterDescription.Stage > ReaderDescription.Stage) {
                    return Fail(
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
                    Successors[Writer].push_back(Reader);
                    ++InDegree[Reader];
                }
            }
        }
    }

    if (std::string RequestError = AddRequestEdges(Successors, InDegree); !RequestError.empty()) {
        return Fail(std::move(RequestError));
    }

    std::vector<u64> TiePriority(Count);
    for (usize Index = 0; Index < Count; ++Index) {
        TiePriority[Index] = TieOrderSeed.has_value()
            ? core::RandomStream::FromKeys({*TieOrderSeed, static_cast<u64>(Index)}).NextU64()
            : static_cast<u64>(Index);
    }
    std::vector<std::vector<usize>> NewOrder(StageCount<StageType>);
    std::vector<bool> Placed(Count, false);
    for (usize StageIndex = 0; StageIndex < StageCount<StageType>; ++StageIndex) {
        const auto Stage = StagesOf<StageType>[StageIndex];
        std::vector<usize>& Order = NewOrder[StageIndex];
        while (true) {
            usize Chosen = Count;
            for (usize Index = 0; Index < Count; ++Index) {
                if (Placed[Index] || Systems[Index].Description.Stage != Stage || InDegree[Index] != 0) {
                    continue;
                }
                if (Chosen == Count || TiePriority[Index] < TiePriority[Chosen]) {
                    Chosen = Index;
                }
            }
            if (Chosen == Count) {
                break;
            }
            Placed[Chosen] = true;
            Order.push_back(Chosen);
            for (const usize Next : Successors[Chosen]) {
                --InDegree[Next];
            }
        }

        std::string Cycle;
        for (usize Index = 0; Index < Count; ++Index) {
            if (!Placed[Index] && Systems[Index].Description.Stage == Stage) {
                Cycle += Cycle.empty() ? "" : ", ";
                Cycle += Systems[Index].Description.Name;
            }
        }
        if (!Cycle.empty()) {
            return Fail(std::format("ordering cycle in stage {} among: {}", core::EnumName(Stage), Cycle));
        }
    }

    if (std::string Unordered = DescribeUnorderedSharers(NewOrder, Successors); !Unordered.empty()) {
        return Fail(std::move(Unordered));
    }

    StageOrder = std::move(NewOrder);
    LastBuildError.clear();
    Dirty = false;
    return {};
}

template <typename StageType>
std::string BasicSystemScheduler<StageType>::AddRequestEdges(
    std::vector<std::vector<usize>>& Successors,
    std::vector<usize>& InDegree
) const {
    const usize Count = Systems.size();
    for (usize Taker = 0; Taker < Count; ++Taker) {
        const DescriptionType& TakerDescription = Systems[Taker].Description;
        for (const std::string& Request : TakerDescription.Takes.Names()) {
            for (usize Other = Taker + 1; Other < Count; ++Other) {
                if (Systems[Other].Description.Takes.Contains(Request)) {
                    return std::format(
                        "request {} is taken by both '{}' and '{}'; one system takes each request type",
                        Request,
                        TakerDescription.Name,
                        Systems[Other].Description.Name
                    );
                }
            }
            for (usize Sender = 0; Sender < Count; ++Sender) {
                if (Sender != Taker && Systems[Sender].Description.Stage == TakerDescription.Stage &&
                    Systems[Sender].Description.Sends.Contains(Request)) {
                    Successors[Sender].push_back(Taker);
                    ++InDegree[Taker];
                }
            }
        }
    }
    return {};
}

template <typename StageType>
std::string BasicSystemScheduler<StageType>::DescribeUnorderedSharers(
    const std::vector<std::vector<usize>>& Order,
    const std::vector<std::vector<usize>>& Successors
) const {
    std::string Result;
    std::vector<std::vector<bool>> RunsBefore(Systems.size(), std::vector<bool>(Systems.size(), false));
    for (const std::vector<usize>& Stage : Order) {
        for (usize Position = Stage.size(); Position-- > 0;) {
            const usize Earlier = Stage[Position];
            for (const usize Next : Successors[Earlier]) {
                RunsBefore[Earlier][Next] = true;
                for (const usize Later : Stage) {
                    RunsBefore[Earlier][Later] = RunsBefore[Earlier][Later] || RunsBefore[Next][Later];
                }
            }
            const DescriptionType& First = Systems[Earlier].Description;
            for (usize LaterPosition = Position + 1; LaterPosition < Stage.size(); ++LaterPosition) {
                const usize Later = Stage[LaterPosition];
                const DescriptionType& Second = Systems[Later].Description;
                const std::string Shared =
                    detail::DescribeSharedWrites(First.Reads, First.Writes, Second.Reads, Second.Writes);
                if (RunsBefore[Earlier][Later] || First.OnlyIn.Excludes(Second.OnlyIn) || Shared.empty()) {
                    continue;
                }
                Result += std::format(
                    "{}systems '{}' and '{}' ({}) have no order, but one writes what the other uses ({}): add After or "
                    "Before to one of them",
                    Result.empty() ? "" : "; ",
                    First.Name,
                    Second.Name,
                    core::EnumName(First.Stage),
                    Shared
                );
            }
        }
    }
    return Result;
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
    const u64 LogTick = (Time != nullptr) ? Time->Tick : 0;

    Context.Stage = Stage;
    core::Timer SystemTimer;
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        SystemEntry& Entry = Systems[Index];
        if (!Entry.Enabled) {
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
    core::Json Stages = core::Json::MakeObject();
    for (usize StageIndex = 0; StageIndex < StageCount<StageType>; ++StageIndex) {
        const auto Stage = StagesOf<StageType>[StageIndex];
        std::vector<usize> Indices;
        if (!Dirty) {
            Indices = StageOrder[StageIndex];
        } else {
            for (usize Index = 0; Index < Systems.size(); ++Index) {
                if (Systems[Index].Description.Stage == Stage) {
                    Indices.push_back(Index);
                }
            }
        }

        core::Json StageSystems = core::Json::MakeArray();
        for (const usize Index : Indices) {
            const SystemEntry& Entry = Systems[Index];
            StageSystems.PushBack(
                core::Json{
                    {"name", Entry.Description.Name},
                    {"sync_point", Entry.IsSyncPoint},
                    {"enabled", Entry.Enabled},
                    {"after", detail::ToJsonArray(Entry.Description.After)},
                    {"before", detail::ToJsonArray(Entry.Description.Before)},
                    {"reads", detail::ToJsonArray(Entry.Description.Reads.Names())},
                    {"writes", detail::ToJsonArray(Entry.Description.Writes.Names())},
                    {"sends", detail::ToJsonArray(Entry.Description.Sends.Names())},
                    {"takes", detail::ToJsonArray(Entry.Description.Takes.Names())},
                    {"run_count", Entry.Timing.RunCount},
                }
            );
        }
        Stages[std::string(core::EnumName(Stage))] = std::move(StageSystems);
    }

    core::Json SyncPoints = core::Json::MakeArray();
    SyncPoints.PushBack("frame_start");
    for (usize StageIndex = 0; StageIndex < StageCount<StageType>; ++StageIndex) {
        const auto Stage = StagesOf<StageType>[StageIndex];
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
        {"engine_order", detail::ToJsonArray(EngineOrder)},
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

template <typename StageType>
typename BasicSystemScheduler<StageType>::SystemEntry* BasicSystemScheduler<StageType>::FindEntry(
    std::string_view Name
) noexcept {
    for (SystemEntry& Entry : Systems) {
        if (Entry.Description.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

template <typename StageType>
const typename BasicSystemScheduler<StageType>::SystemEntry* BasicSystemScheduler<StageType>::FindEntry(
    std::string_view Name
) const noexcept {
    for (const SystemEntry& Entry : Systems) {
        if (Entry.Description.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace plana::world
