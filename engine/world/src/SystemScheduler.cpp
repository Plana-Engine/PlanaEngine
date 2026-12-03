#include "plana/world/SystemScheduler.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>

#include "plana/core/Log.h"
#include "plana/core/Timer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr usize StageCount = static_cast<usize>(SystemStage::Count);

[[nodiscard]] bool IsValidStage(SystemStage Stage) noexcept {
    return static_cast<usize>(Stage) < StageCount;
}

[[nodiscard]] nlohmann::json ToJsonArray(const std::vector<std::string>& Values) {
    nlohmann::json Array = nlohmann::json::array();
    for (const std::string& Value : Values) {
        Array.push_back(Value);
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
        case SystemStage::Anim:
            return "Anim";
        case SystemStage::RenderSync:
            return "RenderSync";
        case SystemStage::Render:
            return "Render";
        case SystemStage::Count:
            break;
    }
    return "Unknown";
}

bool SystemScheduler::AddSystem(SystemDesc Desc, std::string& OutError) {
    if (Running) {
        OutError = std::format("cannot add system '{}' while a stage is running", Desc.Name);
        return false;
    }
    if (Desc.Name.empty()) {
        OutError = "system name must not be empty";
        return false;
    }
    if (!IsValidStage(Desc.Stage)) {
        OutError = std::format("system '{}' has an invalid stage", Desc.Name);
        return false;
    }
    if (!Desc.Run) {
        OutError = std::format("system '{}' has no Run function", Desc.Name);
        return false;
    }
    if (FindEntry(Desc.Name) != nullptr) {
        OutError = std::format("system '{}' is already registered", Desc.Name);
        return false;
    }

    SystemEntry Entry{};
    Entry.Desc = std::move(Desc);
    Systems.push_back(std::move(Entry));
    Dirty = true;
    return true;
}

bool SystemScheduler::RemoveSystem(std::string_view Name) {
    if (Running) {
        PLANA_LOG_ERROR("World", "Cannot remove system '{}' while a stage is running", Name);
        return false;
    }
    const auto Found = std::ranges::find_if(Systems, [&](const SystemEntry& Entry) {
        return Entry.Desc.Name == Name;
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
        PLANA_LOG_ERROR("World", "Cannot remove systems '{}*' while a stage is running", Prefix);
        return 0;
    }
    const usize Removed = std::erase_if(Systems, [&](const SystemEntry& Entry) {
        return Entry.Desc.Name.starts_with(Prefix);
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

bool SystemScheduler::Build(std::string& OutError) {
    if (Running) {
        OutError = "cannot rebuild the schedule while a stage is running";
        return false;
    }

    const usize Count = Systems.size();
    auto IndexOf = [&](std::string_view Name) -> usize {
        for (usize Index = 0; Index < Count; ++Index) {
            if (Systems[Index].Desc.Name == Name) {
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
        PLANA_LOG_ERROR("World", "System schedule build failed: {}", LastBuildError);
        return false;
    };

    for (usize Index = 0; Index < Count; ++Index) {
        const SystemDesc& Desc = Systems[Index].Desc;
        for (const std::string& Name : Desc.After) {
            const usize Other = IndexOf(Name);
            if (Other == Count) {
                return Fail(std::format("system '{}' runs After unknown system '{}'", Desc.Name, Name));
            }
            if (Other == Index) {
                return Fail(std::format("system '{}' cannot run After itself", Desc.Name));
            }
            const SystemStage OtherStage = Systems[Other].Desc.Stage;
            if (OtherStage > Desc.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs After '{}', which is in the later stage {}",
                        Desc.Name,
                        SystemStageToString(Desc.Stage),
                        Name,
                        SystemStageToString(OtherStage)
                    )
                );
            }
            if (OtherStage == Desc.Stage) {
                Successors[Other].push_back(Index);
                ++InDegree[Index];
            }
        }
        for (const std::string& Name : Desc.Before) {
            const usize Other = IndexOf(Name);
            if (Other == Count) {
                return Fail(std::format("system '{}' runs Before unknown system '{}'", Desc.Name, Name));
            }
            if (Other == Index) {
                return Fail(std::format("system '{}' cannot run Before itself", Desc.Name));
            }
            const SystemStage OtherStage = Systems[Other].Desc.Stage;
            if (OtherStage < Desc.Stage) {
                return Fail(
                    std::format(
                        "system '{}' ({}) runs Before '{}', which is in the earlier stage {}",
                        Desc.Name,
                        SystemStageToString(Desc.Stage),
                        Name,
                        SystemStageToString(OtherStage)
                    )
                );
            }
            if (OtherStage == Desc.Stage) {
                Successors[Index].push_back(Other);
                ++InDegree[Other];
            }
        }
    }

    // A per-frame system runs a different number of times per tick depending on the frame rate, so it must
    // not write a component that a fixed-tick system reads: the simulation would then depend on the frame rate.
    for (const SystemEntry& FrameEntry : Systems) {
        if (IsFixedTickStage(FrameEntry.Desc.Stage)) {
            continue;
        }
        for (const std::string& Written : FrameEntry.Desc.Writes) {
            for (const SystemEntry& TickEntry : Systems) {
                if (IsFixedTickStage(TickEntry.Desc.Stage) &&
                    std::ranges::find(TickEntry.Desc.Reads, Written) != TickEntry.Desc.Reads.end()) {
                    return Fail(
                        std::format(
                            "system '{}' ({}) writes '{}', which the fixed-tick system '{}' reads; per-frame "
                            "systems may only write what no simulation system reads",
                            FrameEntry.Desc.Name,
                            SystemStageToString(FrameEntry.Desc.Stage),
                            Written,
                            TickEntry.Desc.Name
                        )
                    );
                }
            }
        }
    }

    // Kahn's algorithm per stage; among ready systems the earliest registered runs first.
    std::vector<std::vector<usize>> NewOrder(StageCount);
    std::vector<bool> Placed(Count, false);
    for (usize StageIndex = 0; StageIndex < StageCount; ++StageIndex) {
        const auto Stage = static_cast<SystemStage>(StageIndex);
        std::vector<usize>& Order = NewOrder[StageIndex];
        bool Progress = true;
        while (Progress) {
            Progress = false;
            for (usize Index = 0; Index < Count; ++Index) {
                if (Placed[Index] || Systems[Index].Desc.Stage != Stage || InDegree[Index] != 0) {
                    continue;
                }
                Placed[Index] = true;
                Order.push_back(Index);
                for (const usize Next : Successors[Index]) {
                    --InDegree[Next];
                }
                Progress = true;
                break;
            }
        }

        std::string Cycle;
        for (usize Index = 0; Index < Count; ++Index) {
            if (!Placed[Index] && Systems[Index].Desc.Stage == Stage) {
                Cycle += Cycle.empty() ? "" : ", ";
                Cycle += Systems[Index].Desc.Name;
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

    Context.Stage = Stage;
    core::Timer SystemTimer;
    for (const usize Index : StageOrder[static_cast<usize>(Stage)]) {
        SystemEntry& Entry = Systems[Index];
        if (!Entry.Enabled) {
            continue;
        }
        World* const CheckedWorld = AccessCheckEnabled ? Context.TargetWorld : nullptr;
        WorldAccessRecorder Recorder;
        WorldAccessRecorder* PreviousRecorder = nullptr;
        if (CheckedWorld != nullptr) {
            PreviousRecorder = CheckedWorld->GetAccessRecorder();
            CheckedWorld->SetAccessRecorder(&Recorder);
        }
        SystemTimer.Reset();
        Entry.Desc.Run(Context);
        const f64 ElapsedMs = SystemTimer.ElapsedMillis();
        if (CheckedWorld != nullptr) {
            CheckedWorld->SetAccessRecorder(PreviousRecorder);
            RecordUndeclaredAccess(Entry, Recorder);
        }
        ++Entry.RunCount;
        Entry.LastMs = ElapsedMs;
        Entry.TotalMs += ElapsedMs;
        Entry.MaxMs = std::max(Entry.MaxMs, ElapsedMs);
    }
    return true;
}

void SystemScheduler::RecordUndeclaredAccess(SystemEntry& Entry, const WorldAccessRecorder& Recorder) {
    const auto IsDeclared = [&Entry](const std::string& Name) {
        return std::ranges::find(Entry.Desc.Reads, Name) != Entry.Desc.Reads.end() ||
            std::ranges::find(Entry.Desc.Writes, Name) != Entry.Desc.Writes.end();
    };
    const auto Report = [&Entry](std::string Item, std::string_view Why) {
        if (std::ranges::binary_search(Entry.UndeclaredAccess, Item)) {
            return;
        }
        PLANA_LOG_WARN("World", "System '{}': {} {}", Entry.Desc.Name, Item, Why);
        Entry.UndeclaredAccess.insert(std::ranges::upper_bound(Entry.UndeclaredAccess, Item), std::move(Item));
    };
    for (std::string& Name : Recorder.GetTouchedNames()) {
        if (!IsDeclared(Name)) {
            Report(std::move(Name), "was touched without being declared in Reads/Writes");
        }
    }
    // Adding or removing a component is a write: Reads alone does not cover it.
    const bool FrameStage = !IsFixedTickStage(Entry.Desc.Stage);
    for (const std::string& Name : Recorder.GetWrittenNames()) {
        if (FrameStage) {
            Report(std::format("{} (write)", Name), "was added or removed in a per-frame stage");
        } else if (std::ranges::find(Entry.Desc.Writes, Name) == Entry.Desc.Writes.end()) {
            Report(std::format("{} (write)", Name), "was added or removed without being declared in Writes");
        }
    }
    // Entities are simulation state: only fixed-tick stages create or destroy them.
    if (FrameStage && Recorder.HasStructuralChange()) {
        Report("entities (create/destroy)", "were created or destroyed in a per-frame stage");
    }
}

std::vector<SystemScheduler::AccessViolation> SystemScheduler::GetAccessViolations() const {
    std::vector<AccessViolation> Violations;
    for (const SystemEntry& Entry : Systems) {
        if (!Entry.UndeclaredAccess.empty()) {
            Violations.push_back(AccessViolation{.System = Entry.Desc.Name, .Components = Entry.UndeclaredAccess});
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
        Names.push_back(Systems[Index].Desc.Name);
    }
    return Names;
}

nlohmann::json SystemScheduler::Inspect() const {
    nlohmann::json Stages = nlohmann::json::object();
    for (usize StageIndex = 0; StageIndex < StageCount; ++StageIndex) {
        const auto Stage = static_cast<SystemStage>(StageIndex);
        // Built: resolved order. Not built: registration order (the error says why).
        std::vector<usize> Indices;
        if (!Dirty) {
            Indices = StageOrder[StageIndex];
        } else {
            for (usize Index = 0; Index < Systems.size(); ++Index) {
                if (Systems[Index].Desc.Stage == Stage) {
                    Indices.push_back(Index);
                }
            }
        }

        nlohmann::json StageSystems = nlohmann::json::array();
        for (const usize Index : Indices) {
            const SystemEntry& Entry = Systems[Index];
            StageSystems.push_back(
                nlohmann::json{
                    {"name", Entry.Desc.Name},
                    {"enabled", Entry.Enabled},
                    {"after", ToJsonArray(Entry.Desc.After)},
                    {"before", ToJsonArray(Entry.Desc.Before)},
                    {"reads", ToJsonArray(Entry.Desc.Reads)},
                    {"writes", ToJsonArray(Entry.Desc.Writes)},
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

    return nlohmann::json{
        {"subsystem", "plana::world::SystemScheduler"},
        {"built", !Dirty},
        {"build_error", LastBuildError},
        {"system_count", Systems.size()},
        {"access_check", AccessCheckEnabled},
        {"stages", std::move(Stages)},
    };
}

SystemScheduler::SystemEntry* SystemScheduler::FindEntry(std::string_view Name) noexcept {
    for (SystemEntry& Entry : Systems) {
        if (Entry.Desc.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

const SystemScheduler::SystemEntry* SystemScheduler::FindEntry(std::string_view Name) const noexcept {
    for (const SystemEntry& Entry : Systems) {
        if (Entry.Desc.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace plana::world
