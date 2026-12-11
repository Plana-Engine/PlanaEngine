#pragma once

// Names of the render look stores without their definitions, for headers that only pass the stores by reference
// (plana/runtime/Runtime.h). Include plana/runtime/RenderLookTuning.h to read or edit look parameters.
// RenderLookTuning.h defines RenderTuningParams, RenderQualityTuningParams, ToonTuningParams, PostProcessTuningParams,
// EnvironmentTuningParams and ProfiledLookTraits; the store aliases below are declared only here.

namespace plana::world {
template <typename Traits>
class ProfileTuningStore;
template <typename Params>
class TuningStore;
}  // namespace plana::world

namespace plana::runtime {

struct RenderTuningParams;
struct RenderQualityTuningTraits;
struct ToonTuningParams;
struct PostProcessTuningParams;
struct EnvironmentTuningParams;

template <typename ParamsType>
struct ProfiledLookTraits;

template <typename ParamsType>
using ProfiledLookStore = world::ProfileTuningStore<ProfiledLookTraits<ParamsType>>;

using RenderTuningStore = world::TuningStore<RenderTuningParams>;
using RenderQualityTuningStore = world::ProfileTuningStore<RenderQualityTuningTraits>;
using ToonTuningStore = ProfiledLookStore<ToonTuningParams>;
using PostProcessTuningStore = ProfiledLookStore<PostProcessTuningParams>;
using EnvironmentTuningStore = ProfiledLookStore<EnvironmentTuningParams>;

}  // namespace plana::runtime
