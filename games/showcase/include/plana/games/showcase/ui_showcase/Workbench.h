#pragma once

// Workbench: improving a thing on a bench, part by part. The camera moves to the part that is chosen, holding the
// build key fills a ring, and every part built makes the light of the thing itself stronger.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct BenchStat {
    core::StringId Name;
    f32 Value = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BenchPart {
    core::StringId Name;
    u32 Cost = 0;
    core::StringId Stat;
    f32 Amount = 0.0f;
    f32 LightScale = 1.0f;
    f32 HeightM = 0.0f;
    f32 DistanceM = 1.0f;
    core::Degrees Yaw{};
    core::Degrees Pitch{};
    bool Built = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorkbenchComponent {
    u32 Scrap = 0;
    f32 BuildSec = 1.0f;
    std::vector<BenchStat> Stats;
    std::vector<BenchPart> Parts;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BenchLightComponent {
    f32 IntensityLm = 0.0f;
    f32 FollowPerSec = 2.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BenchCameraComponent {
    f32 SideRatio = 0.0f;
    f32 FollowPerSec = 3.0f;
    bool Placed = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BenchPartItem {
    std::string NameKey;
    std::string Cost;
    bool Built = false;
    bool ForSale = false;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BenchStatItem {
    std::string NameKey;
    std::string Fill;
    std::string AfterFill;
    bool Grows = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorkbenchResource {
    static constexpr std::string_view ResourceName = "Workbench";

    u32 Selected = 0;
    f32 HeldSec = 0.0f;
    bool BuildingByClick = false;
    bool WaitForRelease = false;
    std::vector<BenchPartItem> Parts;
    std::vector<BenchStatItem> Stats;
    std::string NameKey;
    std::string NoteKey;
    u32 Scrap = 0;
    std::string Cost;
    bool CanBuild = false;
    bool Built = false;
    bool Short = false;
    core::Degrees RingRight{};
    core::Degrees RingLeft{};
    u32 Selections = 0;
    u32 Builds = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterWorkbenchComponents(gameplay::GameComponentRegistrar& Components);
void RegisterWorkbenchSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
