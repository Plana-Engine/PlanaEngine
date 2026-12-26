#pragma once

// Bag: what the player carries. The things lie on the desk of the scene as entities with a BagItemComponent.
// Three screens in three looks (minimal, document, poster) bind the same BagResource: a look is content, not code.

#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct BagItemComponent {
    u32 Order = 0;
    core::StringId Kind;
    core::StringId Sort;
    u32 Count = 1;
    f32 WeightKg = 0.0f;
    core::Vec3 LabelOffsetM{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BagComponent {
    f32 LimitKg = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BagItem {
    std::string Number;
    std::string NameKey;
    std::string SortKey;
    u32 Count = 0;
    std::string Weight;
    bool Selected = false;
    bool Resting = false;
    core::WorldPosition64 LabelPosition{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BagResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    u32 Selected = 0;
    u32 Selections = 0;
    std::vector<BagItem> Items;
    std::string NameKey;
    std::string NoteKey;
    std::string SortKey;
    std::string ItemWeight;
    std::string Picture;
    std::string Photo;
    core::WorldPosition64 Position{};
    std::string Weight;
    std::string Limit;
    std::string Fill;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterBagComponents(gameplay::GameComponentRegistrar& Components);
void RegisterBagSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
