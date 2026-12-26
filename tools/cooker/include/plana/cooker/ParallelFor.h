#pragma once

#include <functional>

#include "plana/core/Types.h"

namespace plana::cooker {

// Calls Body for every index below Count, on this thread and the cores that no other ParallelFor of this process uses,
// so that a body may call it again.
void ParallelFor(usize Count, const std::function<void(usize Index)>& Body);

}  // namespace plana::cooker
