#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

[[nodiscard]] bool IsFbxFile(const std::filesystem::path& File);

// An FBX file as a binary glTF file in memory, so that both formats cook through GltfCookJob. ufbx turns the file's
// axes and units into glTF's; joints rest in the bind pose of their skin and have unit scale; textures are embedded.
[[nodiscard]] core::Result<std::vector<u8>> ConvertFbxToGlb(const std::filesystem::path& FbxFile);

struct FbxTextureFiles {
    std::vector<std::filesystem::path> Found;
    std::vector<std::string> Missing;
};

// The image files the FBX names and does not embed. Copied into textures/ beside the FBX, they are found again there.
[[nodiscard]] core::Result<FbxTextureFiles> ListFbxTextureFiles(const std::filesystem::path& FbxFile);

}  // namespace plana::cooker
