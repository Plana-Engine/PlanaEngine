#include "plana/world/SystemScheduler.h"

#include <algorithm>
#include <format>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Random.h"
#include "plana/core/Timer.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::world {

SystemAccess SystemAccess::With(const SystemAccess& Other) const {
    SystemAccess Result = *this;
    for (const std::string& Name : Other.NameList) {
        Result.Add(Name);
    }
    for (const std::string& Name : Other.MessageList) {
        AddUnique(Result.MessageList, Name);
    }
    return Result;
}

bool SystemAccess::Contains(std::string_view Name) const noexcept {
    return std::ranges::find(NameList, Name) != NameList.end();
}

void SystemAccess::Add(std::string_view Name) {
    AddUnique(NameList, Name);
}

void SystemAccess::AddUnique(std::vector<std::string>& List, std::string_view Name) {
    if (std::ranges::find(List, Name) == List.end()) {
        List.emplace_back(Name);
    }
}

namespace {

constexpr usize StageCount = static_cast<usize>(SystemStage::Count);

[[nodiscard]] bool IsValidStage(SystemStage Stage) noexcept {
    return static_cast<usize>(Stage) < StageCount;
}

[[nodiscard]] core::Json ToJsonArray(const std::vector<std::string>& Values) {
    core::Json Array = core::Json::MakeArray();
    for (const std::string& Value : Values) {
        Array.PushBack(Value);
    }
    return Array;
}

}  // namespace

const char* SystemStageToString(SystemStage Stage) noexcept {
    switch (Stage) {
        case SystemStage::Input:
            return "Input";
        case SystemStage::PrePhysics:
            return "PrePhysics";
        case SystemStage::Physics:
            return "Physics";
        case SystemStage::TransformSync:
            return "TransformSync";
        case SystemStage::PostPhysics:
            return "PostPhysics";
        case SystemStage::Animation:
            return "Animation";
        case SystemStage::RenderSync:
            return "RenderSync";
        case SystemStage::Render:
            return "Render";
        case SystemStage::Count:
            break;
    }
    return "Unknown";
}

bool SystemScheduler::AddSystem(SystemDescription Description, std::string& OutError) {
    if (Running) {
        OutError = std::format("cannot add system '{}' while a stage is running", Description.Name);
        return false;
    }
    if (Description.Name.empty()) {
        OutError = "system name must not be empty";
        return false;
    }
    if (!IsValidStage(Description.Stage)) {
        OutError = std::format("system '{}' has an invalid stage", Description.Name);
        return false;
    }
    if (!Description.Run) {
        OutError = std::format("system '{}' has no Run function", Description.Name);
        return false;
    }
    if (FindEntry(Description.Name) != nullptr) {
        OutError = std::format("system '{}' is already registered", Description.Name);
        return false;
    }

    SystemEntry Entry{};
    Entry.Description = std::move(Description);
    Systems.push_back(std::move(Entry));
    Dirty = true;
    return true;
}

bool SystemScheduler::AddSyncPoint(std::string Name, SystemStage Stage, std::string& OutError) {
    if (!IsFixedTickStage(Stage)) {
        OutError = std::format(
            "sync point '{}' is in the per-frame stage {}; entities change only in fixed-tick stages",
            Name,
            SystemStageToString(Stage)
        );
        return false;
    }
    SystemDescription Description{
        .Name = std::move(Name),
        .Stage = Stage,
        .Run = [](SystemContext& Context) {
            Context.TargetWorld->ApplyCommands();
        },
    };
    if (!AddSystem(std::move(Description), OutError)) {
        return false;
    }
    Systems.back().IsSyncPoint = true;
    return true;
}

void SystemScheduler::RunFrameStartSyncPoint(World& TargetWorld) {
    TargetWorld.ApplyCommands();
}

bool SystemScheduler::RemoveSystem(std::string_view Name) {
    if (Running) {
        PLANA_LOG_ERROR(World, "Cannot remove system '{}' while a stage is running", Name);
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

usize SystemScheduler::RemoveSystemsWithPrefix(std::string_view Prefix) {
    if (Running) {
        PLANA_LOG_ERROR(World, "Cannot remove systems '{}*' while a stage is running", Prefix);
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

bool SystemScheduler::SetSystemEnabled(std::string_view Name, bool Enabled) {
    SystemEntry* Entry = FindEntry(Name);
    if (Entry == nullptr) {
        return false;
    }
    Entry->Enabled = Enabled;
    return true;
}

bool SystemScheduler::HasSystem(std::string_view Name) const noexcept {
    return FindEntry(Name) != nullptr;
}

bool SystemScheduler::IsSystemEnabled(std::string_view Name) const noexcept {
    const SystemEntry* Entry = FindEntry(Name);
    return Entry != nullptr && Entry->Enabled;
}

void SystemScheduler::SetEngineOrder(std::vector<std::string> Order) {
    EngineOrder = std::move(Order);
    Dirty = true;
}

bool SystemScheduler::Build(std::string& OutError) {
    if (Running) {
        OutError = "cannot rebuild the schedule while a stage is running";
        return false;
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

    // Same-stage edges From -> To (From runs first); cross-stage references are validated only.
    std::vector<std::vector<usize>> Successors(Count);
    std::vector<usize> InDegree(Count, 0);
    auto Fail = [&](std::string Message) {
        OutError = std::move(Message);
        LastBuildError = OutError;
        StageOrder.clear();
        Dirty = true;
        PLANA_LOG_ERROR(World, "System schedule build failed: {}", LastBuildError);
        return false;
    };

    // The engine stage table (SetEngineOrder): a name runs after the one before it in the same stage.
    usize Previous = Count;
    for (const std::string& Name : EngineOrder) {
        const usize Current = IndexOf(Name);
        if (Current == Count) {
            return Fail(std::format("the engine order names unknown system '{}'", Name));
        }
        if (Previous != Count) {
            const SystemStage PreviousStage = Systems[Previous].Description.Stage;
            const SystemStage CurrentStage = Systems[Current].Description.Stage;
            if (CurrentStage < PreviousStage) {
                return Fail(
                    std::format(
                        "the engine order lists '{}' ({}) after '{}' of the later stage {}",
                        Name,
                        SystemStageToString(CurrentStage),
                        Systems[Previous].Description.Name,
                        SystemStageToString(PreviousStage)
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
        const SystemDescription& Description = Systems[Index].Description;
        for (const std::string& Name : Description.After) {
            const usize Other = IndexOf(Name);
            if (Other == Count) {
                return Fail(std::format("system '{}' runs After unknown system '{}'", Description.Name, Name));
            }
            if (Other == Index) {
                return Fail(std::format("system '{}' cannot run After itself", Description.Name));
            }
            const SystemStage OtherStage = Systems[Other].Description.Stage;
            if (OtherStage > Description.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs After '{}', which is in the later stage {}",
                        Description.Name,
                        SystemStageToString(Description.Stage),
                        Name,
                        SystemStageToString(OtherStage)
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
            const SystemStage OtherStage = Systems[Other].Description.Stage;
            if (OtherStage < Description.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs Before '{}', which is in the earlier stage {}",
                        Description.Name,
                        SystemStageToString(Description.Stage),
                        Name,
                        SystemStageToString(OtherStage)
                    )
                );
            }
            if (OtherStage == Description.Stage) {
                Successors[Index].push_back(Other);
                ++InDegree[Other];
            }
        }
    }

    // Messages (plana/world/Message.h): every reader runs after every writer of the message in the tick, so it sees
    // each message once, in the tick it happened. Same stage: the writer goes first; an earlier stage cannot read it.
    for (usize Reader = 0; Reader < Count; ++Reader) {
        const SystemDescription& ReaderDescription = Systems[Reader].Description;
        for (const std::string& Message : ReaderDescription.Reads.MessageNames()) {
            for (usize Writer = 0; Writer < Count; ++Writer) {
                const SystemDescription& WriterDescription = Systems[Writer].Description;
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
                            SystemStageToString(ReaderDescription.Stage),
                            Message,
                            WriterDescription.Name,
                            SystemStageToString(WriterDescription.Stage),
                            SystemStageToString(WriterDescription.Stage)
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

    // Kahn's algorithm per stage; among ready systems the lowest tie priority runs first. The priority is the
    // registration index, or a seeded random key per system while a tie-order seed is set.
    std::vector<u64> TiePriority(Count);
    for (usize Index = 0; Index < Count; ++Index) {
        TiePriority[Index] = TieOrderSeed.has_value()
            ? core::RandomStream::FromKeys({*TieOrderSeed, static_cast<u64>(Index)}).NextU64()
            : static_cast<u64>(Index);
    }
    std::vector<std::vector<usize>> NewOrder(StageCount);
    std::vector<bool> Placed(Count, false);
    for (usize StageIndex = 0; StageIndex < StageCount; ++StageIndex) {
        const auto Stage = static_cast<SystemStage>(StageIndex);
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
            return Fail(std::format("ordering cycle in stage {} among: {}", SystemStageToString(Stage), Cycle));
        }
    }

    StageOrder = std::move(NewOrder);
    LastBuildError.clear();
    Dirty = false;
    return true;
}

bool SystemScheduler::RunStage(SystemStage Stage, SystemContext& Context) {
    if (!IsValidStage(Stage) || Running) {
        return false;
    }
    if (Dirty) {
        std::string Error;
        if (!Build(Error)) {
            return false;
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

    // Log lines of the systems carry the simulated tick (the last fixed tick during RenderSync).
    const auto* const Time =
        (Context.TargetWorld != nullptr) ? std::as_const(*Context.TargetWorld).TryGetResource<FixedTime>() : nullptr;
    const u64 LogTick = (Time != nullptr) ? Time->Tick : 0;

    Context.Stage = Stage;
    core::Timer SystemTimer;
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        SystemEntry& Entry = Systems[Index];
        if (!Entry.Enabled) {
            continue;
        }
        World* const CheckedWorld = (AccessCheckEnabled && !Entry.IsSyncPoint) ? Context.TargetWorld : nullptr;
        WorldAccessRecorder Recorder;
        WorldAccessRecorder* PreviousRecorder = nullptr;
        if (CheckedWorld != nullptr) {
            PreviousRecorder = CheckedWorld->GetAccessRecorder();
            CheckedWorld->SetAccessRecorder(&Recorder);
        }
        SystemTimer.Reset();
        if (Observer) {
            Observer(Entry.Description, false);
        }
        {
            const core::LogContextScope LogScope(Entry.Description.Name, LogTick);
            Entry.Description.Run(Context);
        }
        if (Observer) {
            Observer(Entry.Description, true);
        }
        const f64 ElapsedMs = SystemTimer.ElapsedMs();
        if (CheckedWorld != nullptr) {
            CheckedWorld->SetAccessRecorder(PreviousRecorder);
            RecordUndeclaredAccess(Entry, Recorder);
        }
        ++Entry.RunCount;
        Entry.LastMs = ElapsedMs;
        Entry.TotalMs += ElapsedMs;
        Entry.MaxMs = std::max(Entry.MaxMs, ElapsedMs);
    }
    // The stage's end sync point: what its systems queued is in before the next stage.
    if (IsFixedTickStage(Stage) && Context.TargetWorld != nullptr) {
        Context.TargetWorld->ApplyCommands();
    }
    return true;
}

void SystemScheduler::RecordUndeclaredAccess(SystemEntry& Entry, const WorldAccessRecorder& Recorder) {
    const auto IsDeclared = [&Entry](const std::string& Name) {
        return Entry.Description.Reads.Contains(Name) || Entry.Description.Writes.Contains(Name);
    };
    const auto Report = [&Entry](std::string Item, std::string_view Why) {
        if (std::ranges::binary_search(Entry.UndeclaredAccess, Item)) {
            return;
        }
        PLANA_LOG_WARN(World, "System '{}': {} {}", Entry.Description.Name, Item, Why);
        Entry.UndeclaredAccess.insert(std::ranges::upper_bound(Entry.UndeclaredAccess, Item), std::move(Item));
    };
    for (std::string& Name : Recorder.GetTouchedNames()) {
        if (!IsDeclared(Name)) {
            Report(std::move(Name), "was touched without being declared in Reads/Writes");
        }
    }
    // Adding or removing a component is a write: Reads alone does not cover it.
    const bool IsPerFrameStage = !IsFixedTickStage(Entry.Description.Stage);
    for (const std::string& Name : Recorder.GetWrittenNames()) {
        if (IsPerFrameStage) {
            Report(std::format("{} (write)", Name), "was added or removed in a per-frame stage");
        } else if (!Entry.Description.Writes.Contains(Name)) {
            Report(std::format("{} (write)", Name), "was added or removed without being declared in Writes");
        }
    }
    // Entities are simulation state: only fixed-tick stages create or destroy them.
    if (IsPerFrameStage && Recorder.HasStructuralChange()) {
        Report("entities (create/destroy)", "were created or destroyed in a per-frame stage");
    }
}

std::vector<SystemScheduler::AccessViolation> SystemScheduler::GetAccessViolations() const {
    std::vector<AccessViolation> Violations;
    for (const SystemEntry& Entry : Systems) {
        if (!Entry.UndeclaredAccess.empty()) {
            Violations.push_back(
                AccessViolation{.System = Entry.Description.Name, .Components = Entry.UndeclaredAccess}
            );
        }
    }
    return Violations;
}

void SystemScheduler::ClearAccessViolations() noexcept {
    for (SystemEntry& Entry : Systems) {
        Entry.UndeclaredAccess.clear();
    }
}

std::vector<std::string> SystemScheduler::GetStageOrder(SystemStage Stage) const {
    std::vector<std::string> Names;
    if (Dirty || !IsValidStage(Stage)) {
        return Names;
    }
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        Names.push_back(Systems[Index].Description.Name);
    }
    return Names;
}

std::vector<std::string> SystemScheduler::GetStageWrites(SystemStage Stage) const {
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

core::Json SystemScheduler::Inspect() const {
    core::Json Stages = core::Json::MakeObject();
    for (usize StageIndex = 0; StageIndex < StageCount; ++StageIndex) {
        const auto Stage = static_cast<SystemStage>(StageIndex);
        // Built: resolved order. Not built: registration order (the error says why).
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
                    {"after", ToJsonArray(Entry.Description.After)},
                    {"before", ToJsonArray(Entry.Description.Before)},
                    {"reads", ToJsonArray(Entry.Description.Reads.Names())},
                    {"writes", ToJsonArray(Entry.Description.Writes.Names())},
                    {"undeclared_access", ToJsonArray(Entry.UndeclaredAccess)},
                    {"run_count", Entry.RunCount},
                    {"last_ms", Entry.LastMs},
                    {"avg_ms", Entry.RunCount > 0 ? Entry.TotalMs / static_cast<f64>(Entry.RunCount) : 0.0},
                    {"max_ms", Entry.MaxMs},
                }
            );
        }
        Stages[SystemStageToString(Stage)] = std::move(StageSystems);
    }

    // Every sync point: the frame start, then per fixed-tick stage its named ones (where they run: the stage's order
    // above) and its end.
    core::Json SyncPoints = core::Json::MakeArray();
    SyncPoints.PushBack("frame_start");
    for (usize StageIndex = 0; StageIndex < StageCount; ++StageIndex) {
        const auto Stage = static_cast<SystemStage>(StageIndex);
        if (!IsFixedTickStage(Stage)) {
            continue;
        }
        for (const SystemEntry& Entry : Systems) {
            if (Entry.IsSyncPoint && Entry.Description.Stage == Stage) {
                SyncPoints.PushBack(Entry.Description.Name);
            }
        }
        SyncPoints.PushBack(std::format("{}.end", SystemStageToString(Stage)));
    }

    return core::Json{
        {"subsystem", "plana::world::SystemScheduler"},
        {"built", !Dirty},
        {"engine_order", ToJsonArray(EngineOrder)},
        {"sync_points", std::move(SyncPoints)},
        {"build_error", LastBuildError},
        {"system_count", Systems.size()},
        {"access_check", AccessCheckEnabled},
        {"tie_order_seed", TieOrderSeed.has_value() ? core::Json(*TieOrderSeed) : core::Json(nullptr)},
        {"stages", std::move(Stages)},
    };
}

void SystemScheduler::SetTieOrderSeed(std::optional<u64> Seed) noexcept {
    if (TieOrderSeed != Seed) {
        TieOrderSeed = Seed;
        Dirty = true;
    }
}

SystemScheduler::SystemEntry* SystemScheduler::FindEntry(std::string_view Name) noexcept {
    for (SystemEntry& Entry : Systems) {
        if (Entry.Description.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

const SystemScheduler::SystemEntry* SystemScheduler::FindEntry(std::string_view Name) const noexcept {
    for (const SystemEntry& Entry : Systems) {
        if (Entry.Description.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace plana::world
