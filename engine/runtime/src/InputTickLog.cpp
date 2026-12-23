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

namespace plana::runtime {

namespace {

[[nodiscard]] f32 WithoutNegativeZero(f32 Value) noexcept {
    return std::bit_cast<u32>(Value) == 0x80000000u ? 0.0f : Value;
}

[[nodiscard]] core::Vec2 WithoutNegativeZero(const core::Vec2& Value) noexcept {
    return core::Vec2{WithoutNegativeZero(Value.x), WithoutNegativeZero(Value.y)};
}

}  // namespace

void InputTickLog::ClearNegativeZeros(platform::ResolvedInputActions& Actions) noexcept {
    Actions.MoveVector = WithoutNegativeZero(Actions.MoveVector);
    Actions.LookDelta = WithoutNegativeZero(Actions.LookDelta);
    for (auto& [Name, Value] : Actions.Axes) {
        Value = WithoutNegativeZero(Value);
    }
}

void InputTickLog::Reset(u64 MaxTicks) {
    Runs.clear();
    TickCount = 0;
    MaxTickCount = MaxTicks;
}

InputTickLog::TickInput InputTickLog::MakeTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    TickInput Input{
        .SimDeltaSec = SimDeltaSec,
        .MoveVector = WithoutNegativeZero(Actions.MoveVector),
        .LookDelta = WithoutNegativeZero(Actions.LookDelta),
        .Context = Actions.ActiveContext,
        .UiOverlayActive = Actions.UiOverlayActive,
    };
    for (const auto& [Name, Down] : Actions.ActionDown) {
        if (Down) {
            Input.Down.push_back(Name);
        }
    }
    for (const auto& [Name, Pressed] : Actions.ActionPressed) {
        if (Pressed) {
            Input.Pressed.push_back(Name);
        }
    }
    for (const auto& [Name, Value] : Actions.Axes) {
        Input.Axes.emplace_back(Name, WithoutNegativeZero(Value));
    }
    std::ranges::sort(Input.Down);
    std::ranges::sort(Input.Pressed);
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
    return true;
}

void InputTickLog::KeepFirst(u64 Ticks) {
    if (Ticks >= TickCount) {
        return;
    }
    while (!Runs.empty() && Runs.back().FirstTick >= Ticks) {
        Runs.pop_back();
    }
    if (!Runs.empty()) {
        Runs.back().Count = Ticks - Runs.back().FirstTick;
    }
    TickCount = Ticks;
}

void InputTickLog::ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const {
    TickInput Input{.Context = platform::DefaultInputContext};
    if (Index < TickCount) {
        Input = std::prev(std::ranges::upper_bound(Runs, Index, {}, &Run::FirstTick))->Input;
    }
    OutSimDeltaSec = Input.SimDeltaSec;
    OutActions.ActiveContext = Input.Context;
    OutActions.UiOverlayActive = Input.UiOverlayActive;
    OutActions.MoveVector = Input.MoveVector;
    OutActions.LookDelta = Input.LookDelta;
    OutActions.ActionDown.clear();
    OutActions.ActionPressed.clear();
    OutActions.Axes.clear();
    for (const core::StringId Action : Input.Down) {
        OutActions.ActionDown[Action] = true;
    }
    for (const core::StringId Action : Input.Pressed) {
        OutActions.ActionPressed[Action] = true;
    }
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
    constexpr f64 Tolerance = 1.0e-9;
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
        std::vector<std::string> Down;
        std::vector<std::string> Pressed;
        Entry.ReadRequired("count", Count);
        Entry.Read("sim_delta_sec", SimDeltaSec);
        Entry.Read("context", Actions.ActiveContext);
        Entry.Read("ui_overlay", Actions.UiOverlayActive);
        Entry.Read("move", Actions.MoveVector);
        Entry.Read("look", Actions.LookDelta);
        Entry.Read("down", Down);
        Entry.Read("pressed", Pressed);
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
        for (const std::string& Name : Down) {
            Actions.ActionDown[core::StringId::FromText(Name)] = true;
        }
        for (const std::string& Name : Pressed) {
            Actions.ActionPressed[core::StringId::FromText(Name)] = true;
        }
        Runs.push_back(Run{.Input = MakeTickInput(Actions, SimDeltaSec), .FirstTick = TickCount, .Count = Count});
        TickCount += Count;
    }
    return {};
}

}  // namespace plana::runtime
