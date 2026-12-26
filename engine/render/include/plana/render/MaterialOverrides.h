#pragma once

#include <functional>
#include <map>
#include <string>

namespace plana::asset {
struct MaterialBinaryDescription;
}

namespace plana::render {

using MaterialOverrideMap = std::map<std::string, asset::MaterialBinaryDescription, std::less<>>;

}  // namespace plana::render
