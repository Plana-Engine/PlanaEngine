#pragma once

#include <string>
#include <vector>

#include "plana/core/Types.h"

namespace plana::runtime {

struct ContentProblem {
    std::string Path;
    std::string Message;
};

struct ContentCheck {
    u32 CheckedFiles = 0;
    std::vector<ContentProblem> Problems;
};

}  // namespace plana::runtime
