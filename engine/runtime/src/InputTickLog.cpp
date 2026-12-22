#include "plana/runtime/InputTickLog.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"

namespace plana::runtime {

namespace {

[[nodiscard]] bool SameBits(f32 Lhs, f32 Rhs) noexcept {
    return std::bit_cast<u32>(Lhs) == std::bit_cast<u32>(Rhs);
}

[[nodiscard]] bool SameBits(f64 Lhs, f64 Rhs) noexcept {
    return std::bit_cast<u64>(Lhs) == std::bit_cast<u64>(Rhs);
}

[[nodiscard]] bool SameBits(core::Vec2 Lhs, core::Vec2 Rhs) noexcept {
    return SameBits(Lhs.x, Rhs.x) && SameBits(Lhs.y, Rhs.y);
}

[[nodiscard]] bool IsPositiveZero(core::Vec2 Value) noexcept {
    return SameBits(Value, core::Vec2{0.0f, 0.0f});
}

[[nodiscard]] bool ReadVec2(const core::Json& Value, core::Vec2& Out) {
    if (!Value.IsArray() || Value.Size() != 2u || !Value[0].IsNumber() || !Value[1].IsNumber()) {
        return false;
    }
    Out = core::Vec2{Value[0].AsF32().value_or(0.0f), Value[1].AsF32().value_or(0.0f)};
    return true;
}

[[nodiscard]] bool ReadNameArray(const core::Json& Value, std::vector<std::string>& Out) {
    if (!Value.IsArray()) {
        return false;
    }
    for (const core::Json& Name : Value.Elements()) {
        if (!Name.IsString()) {
            return false;
        }
        Out.push_back(*Name.AsString());
    }
    return true;
}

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
    NameList.clear();
    AxisList.clear();
    TickCount = 0;
    MaxTickCount = MaxTicks;
}

void InputTickLog::StagePending(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    PendingRun = Run{};
    PendingRun.SimDeltaSec = SimDeltaSec;
    PendingRun.MoveVector = WithoutNegativeZero(Actions.MoveVector);
    PendingRun.LookDelta = WithoutNegativeZero(Actions.LookDelta);
    PendingRun.Context = Actions.ActiveContext;
    PendingRun.UiOverlayActive = Actions.UiOverlayActive;
    PendingDown.clear();
    PendingPressed.clear();
    PendingAxes.clear();
    for (const auto& [Name, Down] : Actions.ActionDown) {
        if (Down) {
            PendingDown.push_back(Name);
        }
    }
    for (const auto& [Name, Pressed] : Actions.ActionPressed) {
        if (Pressed) {
            PendingPressed.push_back(Name);
        }
    }
    for (const auto& [Name, Value] : Actions.Axes) {
        PendingAxes.emplace_back(Name, WithoutNegativeZero(Value));
    }
    std::ranges::sort(PendingDown);
    std::ranges::sort(PendingPressed);
    std::ranges::sort(PendingAxes, {}, &std::pair<core::StringId, f32>::first);
}

bool InputTickLog::PendingEqualsLastRun() const {
    if (Runs.empty()) {
        return false;
    }
    const Run& Last = Runs.back();
    if (!SameBits(Last.SimDeltaSec, PendingRun.SimDeltaSec) || !SameBits(Last.MoveVector, PendingRun.MoveVector) ||
        !SameBits(Last.LookDelta, PendingRun.LookDelta) || Last.Context != PendingRun.Context ||
        Last.UiOverlayActive != PendingRun.UiOverlayActive || Last.DownCount != PendingDown.size() ||
        Last.PressedCount != PendingPressed.size() || Last.AxisCount != PendingAxes.size()) {
        return false;
    }
    if (!std::equal(PendingDown.begin(), PendingDown.end(), NameList.begin() + Last.FirstDown) ||
        !std::equal(PendingPressed.begin(), PendingPressed.end(), NameList.begin() + Last.FirstPressed)) {
        return false;
    }
    for (usize Index = 0; Index < PendingAxes.size(); ++Index) {
        const std::pair<core::StringId, f32>& Stored = AxisList[Last.FirstAxis + Index];
        if (Stored.first != PendingAxes[Index].first || !SameBits(Stored.second, PendingAxes[Index].second)) {
            return false;
        }
    }
    return true;
}

void InputTickLog::PushPendingRun(u64 Count) {
    Run NewRun = PendingRun;
    NewRun.FirstTick = TickCount;
    NewRun.Count = Count;
    NewRun.FirstDown = static_cast<u32>(NameList.size());
    NewRun.DownCount = static_cast<u32>(PendingDown.size());
    NameList.insert(NameList.end(), PendingDown.begin(), PendingDown.end());
    NewRun.FirstPressed = static_cast<u32>(NameList.size());
    NewRun.PressedCount = static_cast<u32>(PendingPressed.size());
    NameList.insert(NameList.end(), PendingPressed.begin(), PendingPressed.end());
    NewRun.FirstAxis = static_cast<u32>(AxisList.size());
    NewRun.AxisCount = static_cast<u32>(PendingAxes.size());
    AxisList.insert(AxisList.end(), PendingAxes.begin(), PendingAxes.end());
    Runs.push_back(NewRun);
    TickCount += Count;
}

bool InputTickLog::Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    if (IsFull()) {
        return false;
    }
    StagePending(Actions, SimDeltaSec);
    if (PendingEqualsLastRun()) {
        ++Runs.back().Count;
        ++TickCount;
        return true;
    }
    PushPendingRun(1);
    return true;
}

void InputTickLog::KeepFirst(u64 Ticks) {
    if (Ticks >= TickCount) {
        return;
    }
    while (!Runs.empty() && Runs.back().FirstTick >= Ticks) {
        Runs.pop_back();
    }
    if (Runs.empty()) {
        NameList.clear();
        AxisList.clear();
    } else {
        Run& Last = Runs.back();
        Last.Count = Ticks - Last.FirstTick;
        NameList.resize(Last.FirstPressed + Last.PressedCount);
        AxisList.resize(Last.FirstAxis + Last.AxisCount);
    }
    TickCount = Ticks;
}

void InputTickLog::ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const {
    const auto Found = std::ranges::upper_bound(Runs, Index, {}, &Run::FirstTick);
    OutActions.ActionDown.clear();
    OutActions.ActionPressed.clear();
    OutActions.Axes.clear();
    if (Found == Runs.begin() || Index >= TickCount) {
        OutActions.ActiveContext = platform::DefaultInputContext;
        OutActions.UiOverlayActive = false;
        OutActions.MoveVector = core::Vec2{0.0f, 0.0f};
        OutActions.LookDelta = core::Vec2{0.0f, 0.0f};
        OutSimDeltaSec = 0.0;
        return;
    }
    const Run& Source = *(Found - 1);
    OutActions.ActiveContext = Source.Context;
    OutActions.UiOverlayActive = Source.UiOverlayActive;
    OutActions.MoveVector = Source.MoveVector;
    OutActions.LookDelta = Source.LookDelta;
    for (u32 Offset = 0; Offset < Source.DownCount; ++Offset) {
        OutActions.ActionDown[NameList[Source.FirstDown + Offset]] = true;
    }
    for (u32 Offset = 0; Offset < Source.PressedCount; ++Offset) {
        OutActions.ActionPressed[NameList[Source.FirstPressed + Offset]] = true;
    }
    for (u32 Offset = 0; Offset < Source.AxisCount; ++Offset) {
        const std::pair<core::StringId, f32>& Axis = AxisList[Source.FirstAxis + Offset];
        OutActions.Axes[Axis.first] = Axis.second;
    }
    OutSimDeltaSec = Source.SimDeltaSec;
}

f64 InputTickLog::GetSimTimeSec(u64 Ticks) const noexcept {
    f64 Elapsed = 0.0;
    for (const Run& Source : Runs) {
        if (Source.FirstTick >= Ticks) {
            break;
        }
        Elapsed += static_cast<f64>(std::min(Source.Count, Ticks - Source.FirstTick)) * Source.SimDeltaSec;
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
        if (Source.SimDeltaSec > 0.0) {
            const f64 Needed = std::ceil((SimTimeSec - Elapsed - Tolerance) / Source.SimDeltaSec);
            if (Needed <= static_cast<f64>(Source.Count)) {
                return Source.FirstTick + static_cast<u64>(std::max(Needed, 1.0));
            }
        }
        Elapsed += static_cast<f64>(Source.Count) * Source.SimDeltaSec;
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
        const f64 EndSec = StartSec + (static_cast<f64>(Source.Count) * Source.SimDeltaSec);
        Held.assign(NameList.begin() + Source.FirstDown, NameList.begin() + Source.FirstDown + Source.DownCount);
        if (!IsPositiveZero(Source.MoveVector)) {
            Held.push_back(Move);
        }
        std::erase_if(Open, [&Held](const std::pair<core::StringId, usize>& Entry) {
            return std::ranges::find(Held, Entry.first) == Held.end();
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
        for (u32 Offset = 0; Offset < Source.PressedCount; ++Offset) {
            const core::StringId Action = NameList[Source.FirstPressed + Offset];
            Spans.push_back(InputActionSpan{.Action = Action, .StartSec = StartSec, .EndSec = StartSec});
        }
        StartSec = EndSec;
    }
    return Spans;
}

core::Json InputTickLog::ToJson(f64 DefaultSimDeltaSec) const {
    core::Json Out = core::Json::MakeArray();
    for (const Run& Source : Runs) {
        core::Json Entry = core::Json{{"count", Source.Count}};
        if (!SameBits(Source.SimDeltaSec, DefaultSimDeltaSec)) {
            Entry["sim_delta_sec"] = Source.SimDeltaSec;
        }
        if (Source.Context != platform::DefaultInputContext) {
            Entry["context"] = Source.Context.GetText();
        }
        if (Source.UiOverlayActive) {
            Entry["ui_overlay"] = true;
        }
        if (!IsPositiveZero(Source.MoveVector)) {
            Entry["move"] = core::Json::MakeArray({Source.MoveVector.x, Source.MoveVector.y});
        }
        if (!IsPositiveZero(Source.LookDelta)) {
            Entry["look"] = core::Json::MakeArray({Source.LookDelta.x, Source.LookDelta.y});
        }
        const auto WriteNames = [&](const char* Key, u32 First, u32 Count) {
            if (Count == 0) {
                return;
            }
            core::Json List = core::Json::MakeArray();
            for (u32 Offset = 0; Offset < Count; ++Offset) {
                List.PushBack(NameList[First + Offset].GetText());
            }
            Entry[Key] = std::move(List);
        };
        WriteNames("down", Source.FirstDown, Source.DownCount);
        WriteNames("pressed", Source.FirstPressed, Source.PressedCount);
        if (Source.AxisCount != 0) {
            core::Json Axes = core::Json::MakeObject();
            for (u32 Offset = 0; Offset < Source.AxisCount; ++Offset) {
                const std::pair<core::StringId, f32>& Axis = AxisList[Source.FirstAxis + Offset];
                Axes[Axis.first.GetText()] = Axis.second;
            }
            Entry["axes"] = std::move(Axes);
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
    platform::ResolvedInputActions Actions{};
    for (usize Index = 0; Index < Ticks.Size(); ++Index) {
        const core::Json& Entry = Ticks[Index];
        const auto Fail = [Index](std::string_view Key, std::string_view Problem) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("ticks[{}].{}: {}", Index, Key, Problem));
        };
        if (!Entry.IsObject()) {
            return Fail("", "must be an object");
        }
        for (const auto& [Key, Value] : Entry.Members()) {
            (void)Value;
            static constexpr std::array<std::string_view, 9> KnownKeys =
                {"count", "sim_delta_sec", "context", "ui_overlay", "move", "look", "down", "pressed", "axes"};
            if (std::ranges::find(KnownKeys, Key) == KnownKeys.end()) {
                return Fail(
                    Key,
                    "unknown key (known: count, sim_delta_sec, context, ui_overlay, move, look, down, "
                    "pressed, axes)"
                );
            }
        }
        const bool CountIsPositive = Entry["count"].AsU64().value_or(0) > 0u;
        if (!CountIsPositive) {
            return Fail("count", "must be a whole number of ticks, at least 1");
        }
        Actions = platform::ResolvedInputActions{};
        Actions.ActiveContext =
            core::StringId::FromText(Entry.StringOr("context", platform::DefaultInputContext.GetText()));
        f64 SimDeltaSec = DefaultSimDeltaSec;
        if (Entry.Contains("sim_delta_sec")) {
            if (!Entry["sim_delta_sec"].IsNumber() || Entry["sim_delta_sec"].AsF64().value_or(0.0) < 0.0) {
                return Fail("sim_delta_sec", "must be a number >= 0");
            }
            SimDeltaSec = Entry["sim_delta_sec"].AsF64().value_or(0.0);
        }
        if (Entry.Contains("ui_overlay")) {
            if (!Entry["ui_overlay"].IsBool()) {
                return Fail("ui_overlay", "must be true or false");
            }
            Actions.UiOverlayActive = Entry["ui_overlay"].AsBool().value_or(false);
        }
        if (Entry.Contains("move") && !ReadVec2(Entry["move"], Actions.MoveVector)) {
            return Fail("move", "must be [x, y]");
        }
        if (Entry.Contains("look") && !ReadVec2(Entry["look"], Actions.LookDelta)) {
            return Fail("look", "must be [x, y]");
        }
        std::vector<std::string> NameScratch;
        if (Entry.Contains("down")) {
            if (!ReadNameArray(Entry["down"], NameScratch)) {
                return Fail("down", "must be an array of action names");
            }
            for (const std::string& Name : NameScratch) {
                Actions.ActionDown[core::StringId::FromText(Name)] = true;
            }
        }
        NameScratch.clear();
        if (Entry.Contains("pressed")) {
            if (!ReadNameArray(Entry["pressed"], NameScratch)) {
                return Fail("pressed", "must be an array of action names");
            }
            for (const std::string& Name : NameScratch) {
                Actions.ActionPressed[core::StringId::FromText(Name)] = true;
            }
        }
        if (Entry.Contains("axes")) {
            if (!Entry["axes"].IsObject()) {
                return Fail("axes", "must be an object of axis name -> value");
            }
            for (const auto& [Name, Value] : Entry["axes"].Members()) {
                if (!Value.IsNumber()) {
                    return Fail("axes", std::format("'{}' must be a number", Name));
                }
                Actions.Axes[core::StringId::FromText(Name)] = Value.AsF32().value_or(0.0f);
            }
        }
        StagePending(Actions, SimDeltaSec);
        PushPendingRun(Entry["count"].AsU64().value_or(0));
    }
    return {};
}

}  // namespace plana::runtime
