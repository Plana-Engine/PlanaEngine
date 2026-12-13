#pragma once

// Drawers: drawers the player pulls out and pushes back by looking at them and pressing "interact". A drawer is a
// kinematic mover (gameplay::KinematicMoverComponent) whose origin sits in the middle of its top face; opening slides
// it OpenDistanceM toward its front (local -Z). A drawer with Contents shows them the first time it opens: the prefab
// appears where the drawer's origin ends up, and is then an item like any other (a key is picked up as Keys.h says).

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct DrawerComponent {
    // How far it slides out toward its front.
    f32 OpenDistanceM = 0.4f;
    // What lies in it, shown the first time it opens; empty = nothing.
    core::PrefabPath Contents;
    // Played at the drawer each time it slides.
    core::SoundCuePath SlideSound;

    // Live state: open now, and its contents already shown.
    bool Open = false;
    bool Emptied = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What using the drawer does: flips Open; true when this opening is the first, so its contents come out now (and
// marks them shown).
[[nodiscard]] bool OperateDrawer(DrawerComponent& Drawer);

// Registers DrawerComponent and the horror_sample.use_drawers system (PostPhysics, after gameplay.interaction, while
// Playing).
void RegisterDrawerComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterDrawerSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
