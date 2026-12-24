#include "OtherPlayersTickLog.h"

#include <format>
#include <utility>

#include "plana/core/Assert.h"

namespace plana::runtime {

void OtherPlayersTickLog::Reset(u64 MaxTicks) {
    for (InputTickLog& Log : Logs) {
        Log.Reset(MaxTicks);
    }
}

void OtherPlayersTickLog::Append(const gameplay::PlayerInputs& Inputs, f64 SimDeltaSec) {
    for (usize Index = 0; Index < Logs.size(); ++Index) {
        if (!Logs[Index].IsFull()) {
            PLANA_VERIFY(Logs[Index].Append(Inputs.Slots[Index + 1u], SimDeltaSec), "a log with room takes the tick");
        }
    }
}

void OtherPlayersTickLog::KeepFirst(u64 Ticks) {
    for (InputTickLog& Log : Logs) {
        Log.KeepFirst(Ticks);
    }
}

void OtherPlayersTickLog::ReadTick(u64 Index, gameplay::PlayerInputs& OutInputs) const {
    for (usize LogIndex = 0; LogIndex < Logs.size(); ++LogIndex) {
        f64 IgnoredSimDeltaSec = 0.0;
        Logs[LogIndex].ReadTick(Index, OutInputs.Slots[LogIndex + 1u], IgnoredSimDeltaSec);
    }
}

core::Json OtherPlayersTickLog::ToJson(f64 DefaultSimDeltaSec) const {
    core::Json Players = core::Json::MakeArray();
    for (const InputTickLog& Log : Logs) {
        Players.PushBack(Log.ToJson(DefaultSimDeltaSec));
    }
    return Players;
}

core::Result<void> OtherPlayersTickLog::FromJson(const core::Json& Players, f64 DefaultSimDeltaSec) {
    if (!Players.IsArray() || Players.Size() != Logs.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("other_player_ticks: must be an array of {} tick lists", Logs.size())
        );
    }
    for (usize Index = 0; Index < Logs.size(); ++Index) {
        if (core::Result<void> Read = Logs[Index].FromJson(Players[Index], DefaultSimDeltaSec); !Read) {
            return core::Fail(std::move(Read).error().WithContext(std::format("other_player_ticks[{}]", Index)));
        }
    }
    return {};
}

}  // namespace plana::runtime
