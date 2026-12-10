#pragma once

// The game World's scheduler, for headers that take one by reference without using it
// (plana/world/SystemScheduler.h defines it).

#include "plana/core/Types.h"

namespace plana::world {

enum class SystemStage : u8;

template <typename StageType>
class BasicSystemScheduler;

using SystemScheduler = BasicSystemScheduler<SystemStage>;

}  // namespace plana::world
