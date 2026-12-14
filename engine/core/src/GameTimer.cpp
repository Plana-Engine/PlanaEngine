#include "plana/core/GameTimer.h"

namespace plana::core {

bool GameTimer::Tick(const f32 DeltaSec) {
    if (IsFinished()) {
        return false;
    }
    ElapsedSec += DeltaSec;
    if (ElapsedSec < DurationSec) {
        return false;
    }
    ElapsedSec = Repeating && DurationSec > 0.0f ? ElapsedSec - DurationSec : DurationSec;
    return true;
}

bool GameTimer::IsFinished() const noexcept {
    return !Repeating && ElapsedSec >= DurationSec;
}

void GameTimer::Reset() noexcept {
    ElapsedSec = 0.0f;
}

const TypeDescriptor& GameTimer::DescribeType() {
    static const TypeDescriptor Descriptor =
        TypeBuilder<GameTimer>("GameTimer", "A game countdown a system advances with the tick's time")
            .Field("DurationSec", &GameTimer::DurationSec)
            .AtLeast(0.0)
            .Field("Repeating", &GameTimer::Repeating)
            .Field("ElapsedSec", &GameTimer::ElapsedSec, FieldFlags::Transient | FieldFlags::ReadOnly)
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

}  // namespace plana::core
