#pragma once

#include <concepts>
#include <string_view>
#include <type_traits>

#include "plana/core/Result.h"

namespace plana::world {

// An object that systems use and that is not World data. A system reads it; what a tick changes belongs in the World,
// where every snapshot takes it along. Only the two kinds below may be listed in Writes<>.
template <typename ServiceType>
concept EngineService = std::is_class_v<ServiceType> && requires {
    { ServiceType::ServiceName } -> std::convertible_to<std::string_view>;
};

// Holds state of a third-party library that can't live in the World. World::CaptureSnapshot and RestoreSnapshot
// include it.
template <typename ServiceType>
concept SnapshotService = EngineService<ServiceType> && requires(ServiceType& Target, const ServiceType& Source) {
    { Target.RestoreSnapshot(*Source.CaptureSnapshot()) } -> std::same_as<core::Result<void>>;
};

// Holds nothing that changes the result of a later tick: files, threads, sound output, the picture. Its type says so:
//     static constexpr bool OutsideSimulation = true;
template <typename ServiceType>
concept ServiceOutsideSimulation = EngineService<ServiceType> && ServiceType::OutsideSimulation;

template <typename ServiceType>
concept WritableService = SnapshotService<ServiceType> || ServiceOutsideSimulation<ServiceType>;

}  // namespace plana::world
