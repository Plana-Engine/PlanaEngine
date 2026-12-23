#include "plana/platform/Archive.h"

#include <format>
#include <string>
#include <system_error>
#include <utility>

#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::platform {

namespace {

// tar ships with Windows 10 1803 and later. By its full path: a tar of Git or MSYS on PATH takes "C:" for a host name.
std::string FindTar() {
#if defined(_WIN32)
    return ReadEnvironmentVariable("SystemRoot") + "\\System32\\tar.exe";
#else
    return FindExecutableOnPath("tar");
#endif
}

}  // namespace

core::Result<void> UnpackArchive(
    const std::filesystem::path& Archive,
    const std::filesystem::path& Folder,
    const std::stop_token& Stop
) {
    std::error_code Error;
    std::filesystem::remove_all(Folder, Error);
    std::filesystem::create_directories(Folder, Error);
    if (Error) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot create {}: {}", PathToUtf8(Folder), Error.message())
        );
    }
    const ProcessLaunchRequest Tar{
        .ExecutablePath = FindTar(),
        .Arguments = {"-xf", PathToUtf8(Archive), "-C", PathToUtf8(Folder)},
    };
    core::Result<void> Unpacked = RunToEnd(Tar, PathToUtf8(Folder), Stop);
    if (!Unpacked) {
        return core::Fail(
            std::move(Unpacked).error().WithContext(std::format("cannot unpack {}", PathToUtf8(Archive.filename())))
        );
    }
    return {};
}

}  // namespace plana::platform
