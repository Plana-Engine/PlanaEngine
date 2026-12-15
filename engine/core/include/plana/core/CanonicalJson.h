#pragma once

#include <string>

#include "plana/core/Json.h"

namespace plana::core {

[[nodiscard]] std::string ToCanonicalJsonText(const Json& Value);

[[nodiscard]] std::string ToCompactJsonText(const Json& Value);

}  // namespace plana::core
