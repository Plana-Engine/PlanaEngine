#pragma once

// Scan: a heads-up display over the running game. Labels stay on the things they name (UiWorldAnchor), a frame locks
// onto the thing nearest the middle of the view, the compass turns with the camera, and a hit shakes the whole screen.

#include <string>
#include <vector>

#include "plana/core/Angle.h"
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

struct ScanTargetComponent {
    core::StringId Kind;
    f32 HeightM = 0.0f;
    f32 SizeM = 0.1f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScanViewComponent {
    core::Degrees MiddleYaw{};
    core::Degrees Reach{30.0f};
    f32 TurnDegPerSec = 30.0f;
    core::Degrees Yaw{};
    core::Degrees Pitch{};
    f32 LockDeg = 6.0f;
    f32 LockSec = 1.0f;
    f32 HitDamage = 0.1f;
    f32 RepairPerSec = 0.05f;
    f32 LowShield = 0.3f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScanTargetItem {
    std::string NameKey;
    std::string Distance;
    core::WorldPosition64 Position{};
    std::string FrameSize;
    std::string FrameOffset;
    bool Locked = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScanResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<ScanTargetItem> Targets;
    f32 LockSec = 0.0f;
    std::string LockKey;
    std::string NoteKey;
    std::string LockFill;
    std::string LockPercent;
    bool Locking = false;
    bool Known = false;
    std::string Heading;
    core::Vec2 TapeOffset{0.0f, 0.0f};
    f32 Shield = 1.0f;
    std::string ShieldFill;
    std::string ShieldPercent;
    bool ShieldLow = false;
    u32 Hits = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterScanComponents(gameplay::GameComponentRegistrar& Components);
void RegisterScanSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
