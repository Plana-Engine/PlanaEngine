#include "plana/platform/BuildInfo.h"

#include <sstream>

#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::platform {

BuildInfo GetBuildInfo() {
    BuildInfo Info{.Config = PLANA_BUILD_CONFIG};
    const core::Result<std::string> Record = ReadFileText(Utf8ToPath(GetCurrentExecutablePath() + ".built"));
    if (!Record) {
        return Info;
    }
    std::istringstream Words(*Record);
    std::string StartSec;
    std::string Commit;
    std::string Checkout;
    if (Words >> StartSec >> Commit >> Checkout) {
        Info.Commit = Commit;
        Info.Dirty = Checkout == "changed";
    }
    return Info;
}

}  // namespace plana::platform
