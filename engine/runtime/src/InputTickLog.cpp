// Run-length encoded per-tick input of a play session (InputTickLog.h).

#include "plana/runtime/InputTickLog.h"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <string_view>

#include "plana/core/Json.h"

namespace plana::runtime {

namespace {

// Bit equality (two NaNs of different payloads never share a run): a replay must hand systems the same bits.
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

constexpr std::string_view DefaultContextName = "Default";

// Compares bits instead of adding +0, which compilers may fold away when they ignore signed zeros.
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
    Names.clear();
    NameIndices.clear();
    Runs.clear();
    NameList.clear();
    AxisList.clear();
    TickCount = 0;
    MaxTickCount = MaxTicks;
    (void)InternName(std::string(DefaultContextName));
}

u32 InputTickLog::InternName(const std::string& Name) {
    const auto [It, Inserted] = NameIndices.try_emplace(Name, static_cast<u32>(Names.size()));
    if (Inserted) {
        Names.push_back(Name);
    }
    return It->second;
}

void InputTickLog::StagePending(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    PendingRun = Run{};
    PendingRun.SimDeltaSec = SimDeltaSec;
    PendingRun.MoveVector = WithoutNegativeZero(Actions.MoveVector);
    PendingRun.LookDelta = WithoutNegativeZero(Actions.LookDelta);
    PendingRun.Context = InternName(Actions.ActiveContext);
    PendingRun.UiOverlayActive = Actions.UiOverlayActive;
    PendingDown.clear();
    PendingPressed.clear();
    PendingAxes.clear();
    for (const auto& [Name, Down] : Actions.ActionDown) {
        if (Down) {
            PendingDown.push_back(InternName(Name));
        }
    }
    for (const auto& [Name, Pressed] : Actions.ActionPressed) {
        if (Pressed) {
            PendingPressed.push_back(InternName(Name));
        }
    }
    for (const auto& [Name, Value] : Actions.Axes) {
        PendingAxes.emplace_back(InternName(Name), WithoutNegativeZero(Value));
    }
    std::ranges::sort(PendingDown);
    std::ranges::sort(PendingPressed);
    std::ranges::sort(PendingAxes, {}, &std::pair<u32, f32>::first);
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
        const std::pair<u32, f32>& Stored = AxisList[Last.FirstAxis + Index];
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
    if (Names.empty()) {
        Reset(MaxTickCount);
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

void InputTickLog::ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const {
    const auto Found = std::ranges::upper_bound(Runs, Index, {}, &Run::FirstTick);
    OutActions.ActionDown.clear();
    OutActions.ActionPressed.clear();
    OutActions.Axes.clear();
    if (Found == Runs.begin() || Index >= TickCount) {
        OutActions.ActiveContext = std::string(DefaultContextName);
        OutActions.UiOverlayActive = false;
        OutActions.MoveVector = core::Vec2{0.0f, 0.0f};
        OutActions.LookDelta = core::Vec2{0.0f, 0.0f};
        OutSimDeltaSec = 0.0;
        return;
    }
    const Run& Source = *(Found - 1);
    OutActions.ActiveContext = Names[Source.Context];
    OutActions.UiOverlayActive = Source.UiOverlayActive;
    OutActions.MoveVector = Source.MoveVector;
    OutActions.LookDelta = Source.LookDelta;
    for (u32 Offset = 0; Offset < Source.DownCount; ++Offset) {
        OutActions.ActionDown[Names[NameList[Source.FirstDown + Offset]]] = true;
    }
    for (u32 Offset = 0; Offset < Source.PressedCount; ++Offset) {
        OutActions.ActionPressed[Names[NameList[Source.FirstPressed + Offset]]] = true;
    }
    for (u32 Offset = 0; Offset < Source.AxisCount; ++Offset) {
        const std::pair<u32, f32>& Axis = AxisList[Source.FirstAxis + Offset];
        OutActions.Axes[Names[Axis.first]] = Axis.second;
    }
    OutSimDeltaSec = Source.SimDeltaSec;
}

core::Json InputTickLog::ToJson(f64 DefaultSimDeltaSec) const {
    core::Json Out = core::Json::MakeArray();
    for (const Run& Source : Runs) {
        core::Json Entry = core::Json{{"count", Source.Count}};
        if (!SameBits(Source.SimDeltaSec, DefaultSimDeltaSec)) {
            Entry["sim_delta_sec"] = Source.SimDeltaSec;
        }
        if (Names[Source.Context] != DefaultContextName) {
            Entry["context"] = Names[Source.Context];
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
                List.PushBack(Names[NameList[First + Offset]]);
            }
            Entry[Key] = std::move(List);
        };
        WriteNames("down", Source.FirstDown, Source.DownCount);
        WriteNames("pressed", Source.FirstPressed, Source.PressedCount);
        if (Source.AxisCount != 0) {
            core::Json Axes = core::Json::MakeObject();
            for (u32 Offset = 0; Offset < Source.AxisCount; ++Offset) {
                const std::pair<u32, f32>& Axis = AxisList[Source.FirstAxis + Offset];
                Axes[Names[Axis.first]] = Axis.second;
            }
            Entry["axes"] = std::move(Axes);
        }
        Out.PushBack(std::move(Entry));
    }
    return Out;
}

bool InputTickLog::FromJson(const core::Json& Ticks, f64 DefaultSimDeltaSec, std::string& OutError) {
    if (!Ticks.IsArray()) {
        OutError = "ticks: must be an array";
        return false;
    }
    Reset(0);
    platform::ResolvedInputActions Actions{};
    for (usize Index = 0; Index < Ticks.Size(); ++Index) {
        const core::Json& Entry = Ticks[Index];
        const auto Fail = [&](std::string_view Key, std::string_view Problem) {
            OutError = std::format("ticks[{}].{}: {}", Index, Key, Problem);
            return false;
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
        const bool CountIsPositive = Entry.Contains("count") && Entry["count"].IsInteger() &&
            (Entry["count"].IsInteger() ? Entry["count"].AsU64().value_or(0) > 0u
                                        : Entry["count"].AsI64().value_or(0) > 0);
        if (!CountIsPositive) {
            return Fail("count", "must be a whole number of ticks, at least 1");
        }
        Actions = platform::ResolvedInputActions{};
        Actions.ActiveContext = Entry.StringOr("context", DefaultContextName);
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
                Actions.ActionDown[Name] = true;
            }
        }
        NameScratch.clear();
        if (Entry.Contains("pressed")) {
            if (!ReadNameArray(Entry["pressed"], NameScratch)) {
                return Fail("pressed", "must be an array of action names");
            }
            for (const std::string& Name : NameScratch) {
                Actions.ActionPressed[Name] = true;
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
                Actions.Axes[Name] = Value.AsF32().value_or(0.0f);
            }
        }
        StagePending(Actions, SimDeltaSec);
        PushPendingRun(Entry["count"].AsU64().value_or(0));
    }
    return true;
}

}  // namespace plana::runtime
