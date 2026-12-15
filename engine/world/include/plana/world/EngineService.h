#pragma once

#include <concepts>
#include <string_view>
#include <type_traits>

namespace plana::world {

template <typename ServiceType>
concept EngineService = std::is_class_v<ServiceType> && requires {
    { ServiceType::ServiceName } -> std::convertible_to<std::string_view>;
};

}  // namespace plana::world
