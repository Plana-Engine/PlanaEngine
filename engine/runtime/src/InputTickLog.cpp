#include "plana/runtime/InputTickLog.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Reflection.h"

namespace plana::runtime {

namespace {

constexpr f64 TickTimeToleranceSec = 1.0e-9;

[[nodiscard]] f32 WithoutNegativeZero(f32 Value) noexcept {
    return std::bit_cast<u32>(Value) == 0x80000000u ? 0.0f : Value;
}

[[nodiscard]] core::Vec2 WithoutNegativeZero(const core::Vec2& Value) noexcept {
    return core::Vec2{WithoutNegativeZero(Value.x), WithoutNegativeZero(Value.y)};
}

[[nodiscard]] f64 WithoutNegativeZero(f64 Value) noexcept {
    return Value == 0.0 ? 0.0 : Value;
}

[[nodiscard]] platform::PointerState WithoutNegativeZero(const platform::PointerState& Value) noexcept {
    return platform::PointerState{
        .Pixels = WithoutNegativeZero(Value.Pixels),
        .RayOrigin =
            {WithoutNegativeZero(Value.RayOrigin.X),
             WithoutNegativeZero(Value.RayOrigin.Y),
             WithoutNegativeZero(Value.RayOrigin.Z)},
        .RayDirection =
            {WithoutNegativeZero(Value.RayDirection.x),
             WithoutNegativeZero(Value.RayDirection.y),
             WithoutNegativeZero(Value.RayDirection.z)},
        .OverUi = Value.OverUi,
    };
}

[[nodiscard]] std::vector<core::StringId> ListTrueNames(const platform::InputNameMap<bool>& Actions) {
    std::vector<core::StringId> Names;
    for (const auto& [Name, On] : Actions) {
        if (On) {
            Names.push_back(Name);
        }
    }
    std::ranges::sort(Names);
    return Names;
}

[[nodiscard]] platform::InputNameMap<bool> MakeTrueNames(const std::vector<core::StringId>& Names) {
    platform::InputNameMap<bool> Actions;
    for (const core::StringId Name : Names) {
        Actions[Name] = true;
    }
    return Actions;
}

}  // namespace

void InputTickLog::ClearNegativeZeros(platform::ResolvedInputActions& Actions) noexcept {
    Actions.MoveVector = WithoutNegativeZero(Actions.MoveVector);
    Actions.LookDelta = WithoutNegativeZero(Actions.LookDelta);
    for (auto& [Name, Value] : Actions.Axes) {
        Value = WithoutNegativeZero(Value);
    }
    if (Actions.Pointer.has_value()) {
        Actions.Pointer = WithoutNegativeZero(*Actions.Pointer);
    }
}

void InputTickLog::Reset(u64 MaxMovingTicks) {
    Runs.clear();
    TickCount = 0;
    MovingTickCount = 0;
    MaxMovingTickCount = MaxMovingTicks;
}

InputTickLog::TickInput InputTickLog::MakeTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    TickInput Input{
        .SimDeltaSec = SimDeltaSec,
        .MoveVector = WithoutNegativeZero(Actions.MoveVector),
        .LookDelta = WithoutNegativeZero(Actions.LookDelta),
        .Context = Actions.ActiveContext,
        .UiOverlayActive = Actions.UiOverlayActive,
        .WindowFocused = Actions.WindowFocused,
        .Down = ListTrueNames(Actions.ActionDown),
        .Pressed = ListTrueNames(Actions.ActionPressed),
        .Released = ListTrueNames(Actions.ActionReleased),
    };
    if (Actions.Pointer.has_value()) {
        Input.Pointer = WithoutNegativeZero(*Actions.Pointer);
    }
    for (const auto& [Name, Value] : Actions.Axes) {
        Input.Axes.emplace_back(Name, WithoutNegativeZero(Value));
    }
    std::ranges::sort(Input.Axes);
    return Input;
}

bool InputTickLog::Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    if (IsFull()) {
        return false;
    }
    TickInput Input = MakeTickInput(Actions, SimDeltaSec);
    if (Runs.empty() || Runs.back().Input != Input) {
        Runs.push_back(Run{.Input = std::move(Input), .FirstTick = TickCount});
    }
    ++Runs.back().Count;
    ++TickCount;
    MovingTickCount += SimDeltaSec > 0.0 ? 1u : 0u;
    return true;
}

void InputTickLog::KeepFirst(u64 Ticks) {
    TickCount = std::min(TickCount, Ticks);
    std::erase_if(Runs, [this](const Run& Source) {
        return Source.FirstTick >= TickCount;
    });
    if (!Runs.empty()) {
        Runs.back().Count = TickCount - Runs.back().FirstTick;
    }
    MovingTickCount = 0;
    for (const Run& Kept : Runs) {
        MovingTickCount += Kept.Input.SimDeltaSec > 0.0 ? Kept.Count : 0u;
    }
}

void InputTickLog::ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const {
    TickInput Input{.Context = platform::DefaultInputContext};
    if (Index < TickCount) {
        Input = std::prev(std::ranges::upper_bound(Runs, Index, {}, &Run::FirstTick))->Input;
    }
    OutSimDeltaSec = Input.SimDeltaSec;
    OutActions.ActiveContext = Input.Context;
    OutActions.UiOverlayActive = Input.UiOverlayActive;
    OutActions.WindowFocused = Input.WindowFocused;
    OutActions.MoveVector = Input.MoveVector;
    OutActions.LookDelta = Input.LookDelta;
    OutActions.ActionDown = MakeTrueNames(Input.Down);
    OutActions.ActionPressed = MakeTrueNames(Input.Pressed);
    OutActions.ActionReleased = MakeTrueNames(Input.Released);
    OutActions.Pointer = Input.Pointer;
    OutActions.Axes.clear();
    for (const auto& [Axis, Value] : Input.Axes) {
        OutActions.Axes[Axis] = Value;
    }
}

f64 InputTickLog::GetSimTimeSec(u64 Ticks) const noexcept {
    f64 Elapsed = 0.0;
    for (const Run& Source : Runs) {
        if (Source.FirstTick >= Ticks) {
            break;
        }
        Elapsed += static_cast<f64>(std::min(Source.Count, Ticks - Source.FirstTick)) * Source.Input.SimDeltaSec;
    }
    return Elapsed;
}

u64 InputTickLog::CountTicksForSimTime(f64 SimTimeSec) const noexcept {
    constexpr f64 Tolerance = TickTimeToleranceSec;
    f64 Elapsed = 0.0;
    for (const Run& Source : Runs) {
        if (Elapsed >= SimTimeSec - Tolerance) {
            return Source.FirstTick;
        }
        if (Source.Input.SimDeltaSec > 0.0) {
            const f64 Needed = std::ceil((SimTimeSec - Elapsed - Tolerance) / Source.Input.SimDeltaSec);
            if (Needed <= static_cast<f64>(Source.Count)) {
                return Source.FirstTick + static_cast<u64>(std::max(Needed, 1.0));
            }
        }
        Elapsed += static_cast<f64>(Source.Count) * Source.Input.SimDeltaSec;
    }
    return TickCount;
}

f64 InputTickLog::FindPreviousTickSec(f64 SimTimeSec) const noexcept {
    const f64 LatestSec = SimTimeSec - TickTimeToleranceSec;
    f64 RunStartSec = 0.0;
    f64 PreviousSec = 0.0;
    for (const Run& Source : Runs) {
        if (RunStartSec >= LatestSec) {
            break;
        }
        if (const f64 DeltaSec = Source.Input.SimDeltaSec; DeltaSec > 0.0) {
            const f64 Ticks = std::ceil((LatestSec - RunStartSec) / DeltaSec) - 1.0;
            PreviousSec = RunStartSec + (std::min(Ticks, static_cast<f64>(Source.Count)) * DeltaSec);
            RunStartSec += static_cast<f64>(Source.Count) * DeltaSec;
        }
    }
    return PreviousSec;
}

std::optional<f64> InputTickLog::FindNextTickSec(f64 SimTimeSec) const noexcept {
    const f64 EarliestSec = SimTimeSec + TickTimeToleranceSec;
    f64 RunStartSec = 0.0;
    for (const Run& Source : Runs) {
        const f64 DeltaSec = Source.Input.SimDeltaSec;
        const f64 RunEndSec = RunStartSec + (static_cast<f64>(Source.Count) * DeltaSec);
        if (DeltaSec > 0.0 && RunEndSec > EarliestSec) {
            return RunStartSec + ((std::floor(std::max(EarliestSec - RunStartSec, 0.0) / DeltaSec) + 1.0) * DeltaSec);
        }
        RunStartSec = RunEndSec;
    }
    return std::nullopt;
}

std::vector<InputActionSpan> InputTickLog::ListActionSpans() const {
    const core::StringId Move = core::StringId::FromText("move");
    std::vector<InputActionSpan> Spans;
    std::vector<std::pair<core::StringId, usize>> Open;
    std::vector<core::StringId> Held;
    f64 StartSec = 0.0;
    for (const Run& Source : Runs) {
        const f64 EndSec = StartSec + (static_cast<f64>(Source.Count) * Source.Input.SimDeltaSec);
        Held = Source.Input.Down;
        if (Source.Input.MoveVector != core::Vec2{0.0f, 0.0f}) {
            Held.push_back(Move);
        }
        std::erase_if(Open, [&Held](const std::pair<core::StringId, usize>& Entry) {
            return !std::ranges::contains(Held, Entry.first);
        });
        for (const core::StringId Action : Held) {
            const auto Found = std::ranges::find(Open, Action, &std::pair<core::StringId, usize>::first);
            if (Found != Open.end()) {
                Spans[Found->second].EndSec = EndSec;
            } else {
                Open.emplace_back(Action, Spans.size());
                Spans.push_back(InputActionSpan{.Action = Action, .StartSec = StartSec, .EndSec = EndSec});
            }
        }
        for (const core::StringId Action : Source.Input.Pressed) {
            Spans.push_back(InputActionSpan{.Action = Action, .StartSec = StartSec, .EndSec = StartSec});
        }
        StartSec = EndSec;
    }
    return Spans;
}

namespace {

[[nodiscard]] core::Json PointerToJson(const platform::PointerState& Pointer) {
    core::Json Json{
        {"pixels", core::FieldCodec<core::Vec2>::ToJson(Pointer.Pixels)},
        {"ray_origin", core::FieldCodec<core::WorldPosition64>::ToJson(Pointer.RayOrigin)},
        {"ray_direction", core::FieldCodec<core::Vec3>::ToJson(Pointer.RayDirection)},
    };
    if (Pointer.OverUi) {
        Json["over_ui"] = true;
    }
    return Json;
}

void ReadActionNames(core::JsonObjectReader& Reader, std::string_view Key, platform::InputNameMap<bool>& OutActions) {
    std::vector<std::string> Names;
    Reader.Read(Key, Names);
    for (const std::string& Name : Names) {
        OutActions[core::StringId::FromText(Name)] = true;
    }
}

[[nodiscard]] platform::PointerState ReadPointer(core::JsonObjectReader& Reader) {
    platform::PointerState Pointer;
    core::Json RayOrigin;
    Reader.ReadRequired("pixels", Pointer.Pixels);
    Reader.ReadRequired("ray_origin", RayOrigin);
    Reader.ReadRequired("ray_direction", Pointer.RayDirection);
    Reader.Read("over_ui", Pointer.OverUi);
    if (const core::Result<core::WorldPosition64> Origin =
            core::FieldCodec<core::WorldPosition64>::FromJson(RayOrigin)) {
        Pointer.RayOrigin = *Origin;
    } else {
        Reader.Fail("ray_origin", Origin.error().Message);
    }
    return Pointer;
}

}  // namespace

core::Json InputTickLog::ToJson(f64 DefaultSimDeltaSec) const {
    const auto NamesToJson = [](const std::vector<core::StringId>& Names) {
        core::Json List = core::Json::MakeArray();
        for (const core::StringId Name : Names) {
            List.PushBack(Name.GetText());
        }
        return List;
    };
    core::Json Out = core::Json::MakeArray();
    for (const Run& Source : Runs) {
        const TickInput& Input = Source.Input;
        core::Json Entry{{"count", Source.Count}};
        if (Input.SimDeltaSec != DefaultSimDeltaSec) {
            Entry["sim_delta_sec"] = Input.SimDeltaSec;
        }
        if (Input.Context != platform::DefaultInputContext) {
            Entry["context"] = Input.Context.GetText();
        }
        if (Input.UiOverlayActive) {
            Entry["ui_overlay"] = true;
        }
        if (!Input.WindowFocused) {
            Entry["window_focused"] = false;
        }
        if (Input.MoveVector != core::Vec2{0.0f, 0.0f}) {
            Entry["move"] = core::Json::MakeArray({Input.MoveVector.x, Input.MoveVector.y});
        }
        if (Input.LookDelta != core::Vec2{0.0f, 0.0f}) {
            Entry["look"] = core::Json::MakeArray({Input.LookDelta.x, Input.LookDelta.y});
        }
        if (!Input.Down.empty()) {
            Entry["down"] = NamesToJson(Input.Down);
        }
        if (!Input.Pressed.empty()) {
            Entry["pressed"] = NamesToJson(Input.Pressed);
        }
        if (!Input.Released.empty()) {
            Entry["released"] = NamesToJson(Input.Released);
        }
        if (Input.Pointer.has_value()) {
            Entry["pointer"] = PointerToJson(*Input.Pointer);
        }
        for (const auto& [Axis, Value] : Input.Axes) {
            Entry["axes"][Axis.GetText()] = Value;
        }
        Out.PushBack(std::move(Entry));
    }
    return Out;
}

core::Result<void> InputTickLog::FromJson(const core::Json& Ticks, f64 DefaultSimDeltaSec) {
    if (!Ticks.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "ticks: must be an array");
    }
    Reset(0);
    for (usize Index = 0; Index < Ticks.Size(); ++Index) {
        core::JsonObjectReader Entry(Ticks[Index], std::format("ticks[{}]", Index));
        u64 Count = 0;
        f64 SimDeltaSec = DefaultSimDeltaSec;
        platform::ResolvedInputActions Actions{};
        Entry.ReadRequired("count", Count);
        Entry.Read("sim_delta_sec", SimDeltaSec);
        Entry.Read("context", Actions.ActiveContext);
        Entry.Read("ui_overlay", Actions.UiOverlayActive);
        Entry.Read("window_focused", Actions.WindowFocused);
        Entry.Read("move", Actions.MoveVector);
        Entry.Read("look", Actions.LookDelta);
        ReadActionNames(Entry, "down", Actions.ActionDown);
        ReadActionNames(Entry, "pressed", Actions.ActionPressed);
        ReadActionNames(Entry, "released", Actions.ActionReleased);
        Entry.ReadObject("pointer", [&Actions](core::JsonObjectReader& Pointer) {
            Actions.Pointer = ReadPointer(Pointer);
        });
        Entry.ReadObject("axes", [&Actions](core::JsonObjectReader& Axes) {
            for (const std::string& Axis : Axes.Keys()) {
                Axes.Read(Axis, Actions.Axes[core::StringId::FromText(Axis)]);
            }
        });
        if (Count == 0) {
            Entry.Fail("count", "must be at least 1");
        }
        if (SimDeltaSec < 0.0) {
            Entry.Fail("sim_delta_sec", "must be 0 or more");
        }
        if (core::Result<void> Read = Entry.Finish(); !Read) {
            return Read;
        }
        Runs.push_back(Run{.Input = MakeTickInput(Actions, SimDeltaSec), .FirstTick = TickCount, .Count = Count});
        TickCount += Count;
    }
    return {};
}

}  // namespace plana::runtime
