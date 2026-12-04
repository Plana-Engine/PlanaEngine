#pragma once

// Names of the render look stores without their definitions, for headers that only pass the stores by reference
// (plana/runtime/Runtime.h). Include plana/runtime/RenderLookTuning.h to read or edit look parameters.
// RenderLookTuning.h defines ToonLookParams, PostProcessLookParams, EnvironmentLookParams and ProfiledLookTraits;
// the store aliases below are declared only here.

namespace plana::world {
template <typename Traits>
class ProfileTuningStore;
}  // namespace plana::world

namespace plana::runtime {

struct ToonLookParams;
struct PostProcessLookParams;
struct EnvironmentLookParams;

template <typename ParamsType>
struct ProfiledLookTraits;

template <typename ParamsType>
using ProfiledLookStore = world::ProfileTuningStore<ProfiledLookTraits<ParamsType>>;

using ToonLookStore = ProfiledLookStore<ToonLookParams>;
using PostProcessLookStore = ProfiledLookStore<PostProcessLookParams>;
using EnvironmentLookStore = ProfiledLookStore<EnvironmentLookParams>;

}  // namespace plana::runtime
