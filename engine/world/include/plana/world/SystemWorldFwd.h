#pragma once

// The access lists of a system view and its declaration, for headers that name a view type without using it
// (plana/world/SystemWorld.h defines it).

namespace plana::world {

template <typename... AccessTypes>
struct Reads {};
template <typename... AccessTypes>
struct Writes {};
template <typename... RequestTypes>
struct Sends {};
template <typename... RequestTypes>
struct Takes {};

template <typename ReadList, typename WriteList, typename SendList = Sends<>, typename TakeList = Takes<>>
class SystemWorld;

}  // namespace plana::world
