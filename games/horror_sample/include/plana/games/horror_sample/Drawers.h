#pragma once

// Drawers: drawers the player pulls out and pushes back through explicit "open" and "close" interaction affordances.
// A drawer is a kinematic mover (gameplay::KinematicMoverComponent) whose origin sits in the middle of its top face;
// opening slides it OpenDistanceM toward its front (local -Z). A drawer with Contents shows them the first time it
// opens: the prefab appears where the drawer's origin ends up, and is then an item like any other (Keys.h).

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

inline constexpr core::StringId OpenDrawerAction = "open"_id;
inline constexpr core::StringId CloseDrawerAction = "close"_id;

enum class DrawerActionResult : u8 {
    OpenedFirstTime,
    Opened,
    Closed,
    Ignored,
};

struct DrawerComponent {
    f32 OpenDistanceM = 0.4f;
    core::PrefabPath Contents;
    core::SoundCuePath SlideSound;

    bool Open = false;
    bool OpenedBefore = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] DrawerActionResult ApplyDrawerAction(DrawerComponent& Drawer, core::StringId Action);

void SyncDrawerAffordances(gameplay::InteractableComponent& Interactable, const DrawerComponent& Drawer);

// How far an open drawer resting at RestRotation sits from its rest position.
[[nodiscard]] core::Vec3 DrawerOpenOffsetM(const DrawerComponent& Drawer, const core::Quat& RestRotation);
// The move that takes Drawer to its pose: pulled out while Open, at rest otherwise.
[[nodiscard]] gameplay::MoverMoveRequest DrawerMove(
    world::EntityRef Drawer,
    const DrawerComponent& State,
    const core::Quat& RestRotation
);

void RegisterDrawerComponents(gameplay::GameComponentRegistrar& Components);
void RegisterDrawerSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
