#pragma once

// Report: the results screen. Its lines come in one after another and count up, then the grade slams in. The amounts
// come from the ReportComponent in the scene; a game fills it when its round ends.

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

struct ReportLine {
    core::StringId Name;
    u32 Amount = 0;
    bool Record = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReportComponent {
    std::vector<ReportLine> Lines;
    u32 Score = 0;
    core::StringId Grade;
    f32 FirstLineSec = 0.0f;
    f32 LineSec = 0.3f;
    f32 CountSec = 0.6f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReportLineItem {
    std::string NameKey;
    std::string Amount;
    bool Record = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReportResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    f32 PlayedSec = 0.0f;
    std::vector<ReportLineItem> Lines;
    std::string Score;
    std::string GradeKey;
    bool ScoreShown = false;
    bool GradeShown = false;
    u32 GradePlays = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterReportComponents(gameplay::GameComponentRegistrar& Components);
void RegisterReportSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
