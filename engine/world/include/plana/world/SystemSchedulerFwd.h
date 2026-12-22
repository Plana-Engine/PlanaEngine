#pragma once

#include "plana/core/Types.h"

namespace plana::world {

enum class SystemStage : u8;

template <typename StageType>
class BasicSystemScheduler;

using SystemScheduler = BasicSystemScheduler<SystemStage>;

}  // namespace plana::world
