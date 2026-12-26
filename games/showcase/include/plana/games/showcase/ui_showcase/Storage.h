#pragma once

// Storage: a chest of drawers. A thing is dragged from one drawer to another; two things change places.

#include <string>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct StoredItemComponent {
    u32 Drawer = 0;
    core::StringId Kind;
    u32 Count = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct StorageComponent {
    u32 Drawers = 1;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DrawerItem {
    std::string Payload;
    std::string Picture;
    u32 Count = 0;
    bool Filled = false;
    bool Several = false;
    bool Selected = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct StorageResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<DrawerItem> Drawers;
    std::string NameKey;
    std::string NoteKey;
    std::string Picture;
    u32 Used = 0;
    u32 Moves = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterStorageComponents(gameplay::GameComponentRegistrar& Components);
void RegisterStorageSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
