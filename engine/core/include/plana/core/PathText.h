#pragma once

#include <string_view>

#include "plana/core/AssetPath.h"

namespace plana::core {

// Text that is known only at run time, for an AssetPath: AssetPath(PathText{Read}). Game code may not include this
// header (cmake/VerifyModuleDag.cmake); see AssetPath.
struct PathText {
    std::string_view Text;
};

template <AssetPathKind Kind>
AssetPath<Kind>::AssetPath(const PathText& InPath)
    : Path(InPath.Text) {}

}  // namespace plana::core
