#pragma once

#include <cstddef>
#include <span>

#include "GltfCookJob.h"
#include "plana/core/Result.h"

namespace plana::cooker {

// The bytes of a glTF data source that is in memory; empty for one that is not.
[[nodiscard]] std::span<const std::byte> LoadedBytes(const fastgltf::DataSource& Source);

[[nodiscard]] core::Result<std::span<const std::byte>> FindViewBytes(const fastgltf::Asset& Gltf, usize ViewIndex);

// fastgltf reads accessors without a look at where their data ends, so a file is only read after this.
[[nodiscard]] core::Result<void> CheckAccessorsFitTheirData(const fastgltf::Asset& Gltf);

}  // namespace plana::cooker
