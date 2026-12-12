#pragma once

#include <concepts>
#include <functional>
#include <optional>
#include <string_view>
#include <typeindex>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::world {

class World;

// Values the whole game shares, one set per World (render settings, animation LOD distances): the struct itself is
// the World resource. Its module registers it once (World::RegisterTuning next to its components; a game:
// GameComponentRegistrar::RegisterTuning); systems read it with Reads<T> and never write it (Writes<T> does not
// compile). It changes only through the tuning domain of the same name (TuningDomainRegistry: tuning_patch, DevTools,
// its config file engine://config/<TuningName>.json, a game's game://config/<TuningName>.json), which raises
// World::GetResourceRevision<T>(). Values that may differ per entity or kind are component fields instead.
//   struct AnimationTuningParams {
//       static constexpr std::string_view TuningName = "animation";
//       f32 LodHalfRateDistanceM = 28.0f;
//       static const core::TypeDescriptor& DescribeType();
//   };
template <typename TuningType>
concept TuningResource =
    std::is_class_v<TuningType> && std::default_initializable<TuningType> && std::copyable<TuningType> && requires {
        { TuningType::TuningName } -> std::convertible_to<std::string_view>;
        { TuningType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// One registered tuning resource: its name, reflection and how to read or write its value in a World.
struct TuningSlot {
    std::type_index Type;
    std::string_view Name;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    // Writes the fields Values names over the current values (Patch) or over the defaults (replace), all or nothing.
    std::function<core::Result<void>(World&, const core::Json& Values, bool OverDefaults)> Write;
    // Hands a copy of the values to Edit and, when Edit returns true, gives back the edited copy's fields: the patch a
    // DevTools field edit sends through the tuning domain. Never writes the World.
    std::function<std::optional<core::Json>(const World&, const std::function<bool(void*)>& Edit)> EditCopy;
    // Registered by the game module (World::RegisterGameTuning): its config file is under game:// instead of engine://.
    bool GameOwned = false;
    u64 Revision = 1;
};

}  // namespace plana::world
