#include "plana/platform/Process.h"

#include <cstddef>
#include <format>

#if defined(_WIN32)
#include <Windows.h>
#else
#include <spawn.h>
#include <sys/types.h>

#include <cerrno>
#include <cstring>

// POSIX-mandated global (unistd.h); its name is not ours to choose.
// NOLINTNEXTLINE(readability-identifier-naming)
extern char** environ;
#endif

namespace plana::platform {

std::string QuoteWindowsCommandLineArgument(std::string_view Argument) {
    if (!Argument.empty() && Argument.find_first_of(" \t\n\v\"") == std::string_view::npos) {
        return std::string(Argument);
    }
    std::string Out = "\"";
    for (std::size_t Index = 0;; ++Index) {
        std::size_t Backslashes = 0;
        while (Index < Argument.size() && Argument[Index] == '\\') {
            ++Backslashes;
            ++Index;
        }
        if (Index == Argument.size()) {
            // Backslashes before the closing quote must be doubled.
            Out.append(Backslashes * 2u, '\\');
            break;
        }
        if (Argument[Index] == '"') {
            Out.append(Backslashes * 2u + 1u, '\\');
            Out.push_back('"');
        } else {
            Out.append(Backslashes, '\\');
            Out.push_back(Argument[Index]);
        }
    }
    Out.push_back('"');
    return Out;
}

std::string BuildWindowsCommandLine(const ProcessLaunchRequest& Request) {
    std::string Line = QuoteWindowsCommandLineArgument(Request.ExecutablePath);
    for (const std::string& Argument : Request.Arguments) {
        Line.push_back(' ');
        Line += QuoteWindowsCommandLineArgument(Argument);
    }
    return Line;
}

#if defined(_WIN32)

namespace {

[[nodiscard]] std::wstring Utf8ToWide(std::string_view Text) {
    if (Text.empty()) {
        return {};
    }
    const int Needed = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
    std::wstring Out(static_cast<std::size_t>(Needed), L'\0');
    (void)MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Needed);
    return Out;
}

}  // namespace

bool LaunchDetachedProcess(const ProcessLaunchRequest& Request, std::string& OutError) {
    if (Request.ExecutablePath.empty()) {
        OutError = "executable path is empty";
        return false;
    }
    const std::wstring Application = Utf8ToWide(Request.ExecutablePath);
    std::wstring CommandLine = Utf8ToWide(BuildWindowsCommandLine(Request));

    STARTUPINFOW Startup{};
    Startup.cb = sizeof(Startup);
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    Startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    Startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION Info{};
    if (CreateProcessW(
            Application.c_str(),
            CommandLine.data(),
            nullptr,
            nullptr,
            TRUE,
            0,
            nullptr,
            nullptr,
            &Startup,
            &Info
        ) == FALSE) {
        OutError = std::format("CreateProcessW failed for '{}' (error {})", Request.ExecutablePath, GetLastError());
        return false;
    }
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
    return true;
}

#else

bool LaunchDetachedProcess(const ProcessLaunchRequest& Request, std::string& OutError) {
    if (Request.ExecutablePath.empty()) {
        OutError = "executable path is empty";
        return false;
    }
    std::vector<std::string> Storage;
    Storage.reserve(Request.Arguments.size() + 1u);
    Storage.push_back(Request.ExecutablePath);
    Storage.insert(Storage.end(), Request.Arguments.begin(), Request.Arguments.end());
    std::vector<char*> Argv;
    Argv.reserve(Storage.size() + 1u);
    for (std::string& Item : Storage) {
        Argv.push_back(Item.data());
    }
    Argv.push_back(nullptr);

    pid_t Child = 0;
    const int Rc = posix_spawn(&Child, Request.ExecutablePath.c_str(), nullptr, nullptr, Argv.data(), environ);
    if (Rc != 0) {
        OutError = std::format("posix_spawn failed for '{}': {}", Request.ExecutablePath, std::strerror(Rc));
        return false;
    }
    return true;
}

#endif

}  // namespace plana::platform
