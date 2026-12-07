#pragma once

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::world {

class World;
class WorldAccessRecorder;

// Fixed frame pipeline stages shared by engine subsystems and game modules (ARCHITECTURE.md §3.3).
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
    Count = 8,
};

[[nodiscard]] const char* SystemStageToString(SystemStage Stage) noexcept;

// Input..Animation: run once per fixed simulation tick (the only stages that may change simulation state).
[[nodiscard]] constexpr bool IsFixedTickStage(SystemStage Stage) noexcept {
    return Stage < SystemStage::RenderSync;
}

// Per-invocation view handed to every system. Engine services and per-tick data (input, step
// info, tuning) reach systems as World resources (World::SetResource) or lambda captures.
struct SystemContext {
    World* TargetWorld = nullptr;
    SystemStage Stage = SystemStage::Input;
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 DeltaSec = 0.0;
};

using SystemFunction = std::function<void(SystemContext&)>;

// Declarative system registration. Order inside a stage comes only from After/Before (names of
// other systems); ties keep registration order, so the schedule is deterministic.
struct SystemDescription {
    // Unique "<module>.<system>" name, e.g. "physics.step" or "first_person_sample.fire_projectiles".
    std::string Name{};
    SystemStage Stage = SystemStage::PrePhysics;
    // Systems that must run earlier. A name in an earlier stage is already satisfied; a later stage is an error.
    std::vector<std::string> After{};
    // Systems that must run later. A name in a later stage is already satisfied; an earlier stage is an error.
    std::vector<std::string> Before{};
    // Component / resource names the system reads or writes. Components use their reflection names
    // (TypeDescriptor::Name, the scene JSON key: "Transform", "RigidBody"). Reported by Inspect(),
    // verified by the access check (SetAccessCheckEnabled), reserved for parallel execution.
    std::vector<std::string> Reads{};
    std::vector<std::string> Writes{};
    SystemFunction Run{};
};

// Ordered registry of engine and game systems. Instance-owned (one per Runtime), independent of any
// particular World so systems survive scene reloads. Structural edits are rejected while a stage runs.
class SystemScheduler {
public:
    SystemScheduler() = default;
    ~SystemScheduler() = default;

    SystemScheduler(const SystemScheduler&) = delete;
    SystemScheduler& operator=(const SystemScheduler&) = delete;

    // Validates the name/stage/function and registers the system; ordering is checked by Build().
    [[nodiscard]] bool AddSystem(SystemDescription Description, std::string& OutError);
    [[nodiscard]] bool RemoveSystem(std::string_view Name);
    // Removes every system whose name starts with Prefix (e.g. "first_person_sample."). Returns the count.
    usize RemoveSystemsWithPrefix(std::string_view Prefix);
    [[nodiscard]] bool SetSystemEnabled(std::string_view Name, bool Enabled);

    [[nodiscard]] bool HasSystem(std::string_view Name) const noexcept;
    [[nodiscard]] bool IsSystemEnabled(std::string_view Name) const noexcept;
    [[nodiscard]] usize GetSystemCount() const noexcept {
        return Systems.size();
    }

    // Resolves After/Before into a per-stage order. Fails on unknown names, self references,
    // cross-stage contradictions, and cycles (the error names the systems involved).
    [[nodiscard]] bool Build(std::string& OutError);
    [[nodiscard]] bool IsBuilt() const noexcept {
        return !Dirty;
    }

    // Builds if needed, then runs the stage's enabled systems in order. Returns false (and runs
    // nothing) when the schedule cannot be built or the stage is invalid.
    [[nodiscard]] bool RunStage(SystemStage Stage, SystemContext& Context);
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
    [[nodiscard]] std::vector<std::string> GetStageOrder(SystemStage Stage) const;
    // Sorted, unique Writes of every registered system of a stage, enabled or not (works before Build()).
    [[nodiscard]] std::vector<std::string> GetStageWrites(SystemStage Stage) const;

    // Schedule per stage with each system's constraints, access declarations and timings.
    [[nodiscard]] nlohmann::json Inspect() const;

    // Access check: while on, RunStage records every component a system touches through its World
    // (WorldAccessRecorder) and reports components missing from the system's Reads/Writes, components
    // added or removed without being in Writes ("Name (write)"), and any component added or removed or
    // entity created or destroyed in a per-frame stage. Off by default; Runtime turns it on in builds
    // with asserts. Violations accumulate until cleared.
    struct AccessViolation {
        std::string System;
        // Sorted entries: undeclared component names, "Name (write)" for a component added or removed
        // without being in Writes (or in a per-frame stage), "entities (create/destroy)" in a per-frame stage.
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
    using RunObserver = std::function<void(const SystemDescription& System, bool Finished)>;
    void SetRunObserver(RunObserver InObserver) {
        Observer = std::move(InObserver);
    }

private:
    struct SystemEntry {
        SystemDescription Description;
        bool Enabled = true;
        u64 RunCount = 0;
        f64 LastMs = 0.0;
        f64 TotalMs = 0.0;
        f64 MaxMs = 0.0;
        // Sorted components touched but not declared (access check).
        std::vector<std::string> UndeclaredAccess;
    };

    [[nodiscard]] SystemEntry* FindEntry(std::string_view Name) noexcept;
    void RecordUndeclaredAccess(SystemEntry& Entry, const WorldAccessRecorder& Recorder);
    [[nodiscard]] const SystemEntry* FindEntry(std::string_view Name) const noexcept;

    // Registration order; ties in a stage's order fall back to it.
    std::vector<SystemEntry> Systems;
    // Indices into Systems per stage, valid while !Dirty.
    std::vector<std::vector<usize>> StageOrder;
    bool Dirty = true;
    bool Running = false;
    bool AccessCheckEnabled = false;
    std::optional<u64> TieOrderSeed;
    std::string LastBuildError;
    RunObserver Observer;
};

}  // namespace plana::world
