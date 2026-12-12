#pragma once

// The engine's one hash of file contents: cooked asset containers and their sources (plana::asset, the cooker) and
// the shader cache's sources (rhi::ShaderCompiler) use it to tell whether bytes changed. Not cryptographic.

#include <span>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

// A 128-bit hash of Bytes; never all zero.
[[nodiscard]] Uuid ComputeContentHash128(std::span<const u8> Bytes) noexcept;

}  // namespace plana::core
