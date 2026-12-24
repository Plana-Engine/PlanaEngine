#pragma once

#include <array>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/gameplay/Player.h"
#include "plana/runtime/InputTickLog.h"

namespace plana::runtime {

// What the local players other than player 0 did on each recorded tick, beside player 0's InputTickLog.
class OtherPlayersTickLog {
public:
    void Reset(u64 MaxTicks);
    // Inputs and OutInputs hold every player; player 0's is left alone.
    void Append(const gameplay::PlayerInputs& Inputs, f64 SimDeltaSec);
    void KeepFirst(u64 Ticks);
    void ReadTick(u64 Index, gameplay::PlayerInputs& OutInputs) const;

    [[nodiscard]] core::Json ToJson(f64 DefaultSimDeltaSec) const;
    [[nodiscard]] core::Result<void> FromJson(const core::Json& Players, f64 DefaultSimDeltaSec);

private:
    std::array<InputTickLog, gameplay::MaxPlayerSlots - 1u> Logs;
};

}  // namespace plana::runtime
