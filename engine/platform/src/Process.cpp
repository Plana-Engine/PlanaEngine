#include "plana/platform/Process.h"

#include <cstddef>
#include <cstdlib>
#include <format>

#include "ProcessSpawn.h"
#include "plana/core/Types.h"

#if defined(_WIN32)
#include <Windows.h>
// After Windows.h, which it needs.
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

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

std::wstring Utf8ToWide(std::string_view Text) {
    if (Text.empty()) {
        return {};
    }
    const i32 Needed = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), nullptr, 0);
    std::wstring Out(static_cast<std::size_t>(Needed), L'\0');
    (void)MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), Out.data(), Needed);
    return Out;
}

namespace {

[[nodiscard]] std::string WideToUtf8(std::wstring_view Text) {
    if (Text.empty()) {
        return {};
    }
    const i32 Needed =
        WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), nullptr, 0, nullptr, nullptr);
    std::string Out(static_cast<std::size_t>(Needed), '\0');
    (void)WideCharToMultiByte(
        CP_UTF8,
        0,
        Text.data(),
        static_cast<i32>(Text.size()),
        Out.data(),
        Needed,
        nullptr,
        nullptr
    );
    return Out;
}

}  // namespace

std::uint32_t GetCurrentProcessIdentifier() noexcept {
    return static_cast<std::uint32_t>(GetCurrentProcessId());
}

std::string GetCurrentExecutablePath() {
    std::wstring Buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD Length = GetModuleFileNameW(nullptr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
        if (Length == 0) {
            return {};
        }
        if (Length < Buffer.size()) {
            Buffer.resize(Length);
            return WideToUtf8(Buffer);
        }
        Buffer.resize(Buffer.size() * 2u);
    }
}

std::vector<std::string> GetCurrentProcessArguments() {
    i32 Count = 0;
    LPWSTR* Arguments = CommandLineToArgvW(GetCommandLineW(), &Count);
    std::vector<std::string> Out;
    if (Arguments == nullptr) {
        return Out;
    }
    for (i32 Index = 1; Index < Count; ++Index) {
        Out.push_back(WideToUtf8(Arguments[Index]));
    }
    LocalFree(static_cast<HLOCAL>(Arguments));
    return Out;
}

core::Result<void> LaunchDetachedProcess(const ProcessLaunchRequest& Request) {
    if (Request.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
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
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("CreateProcessW failed for '{}' (error {})", Request.ExecutablePath, GetLastError())
        );
    }
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
    return {};
}

#else

std::uint32_t GetCurrentProcessIdentifier() noexcept {
    return static_cast<std::uint32_t>(getpid());
}

std::string GetCurrentExecutablePath() {
    std::error_code Error;
    const std::filesystem::path Path = std::filesystem::read_symlink("/proc/self/exe", Error);
    return Error ? std::string{} : Path.string();
}

std::vector<std::string> GetCurrentProcessArguments() {
    std::ifstream Stream("/proc/self/cmdline", std::ios::binary);
    const std::string Data((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    std::vector<std::string> Out;
    std::size_t Start = 0;
    bool First = true;
    while (Start < Data.size()) {
        std::size_t End = Data.find('\0', Start);
        if (End == std::string::npos) {
            End = Data.size();
        }
        if (!First) {
            Out.emplace_back(Data.substr(Start, End - Start));
        }
        First = false;
        Start = End + 1u;
    }
    return Out;
}

std::vector<char*> BuildSpawnArgv(const ProcessLaunchRequest& Request, std::vector<std::string>& OutStorage) {
    OutStorage.clear();
    OutStorage.reserve(Request.Arguments.size() + 1u);
    OutStorage.push_back(Request.ExecutablePath);
    OutStorage.insert(OutStorage.end(), Request.Arguments.begin(), Request.Arguments.end());
    std::vector<char*> Argv;
    Argv.reserve(OutStorage.size() + 1u);
    for (std::string& Item : OutStorage) {
        Argv.push_back(Item.data());
    }
    Argv.push_back(nullptr);
    return Argv;
}

core::Result<void> LaunchDetachedProcess(const ProcessLaunchRequest& Request) {
    if (Request.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
    }
    std::vector<std::string> Storage;
    const std::vector<char*> Argv = BuildSpawnArgv(Request, Storage);

    pid_t Child = 0;
    const i32 Rc = posix_spawn(&Child, Request.ExecutablePath.c_str(), nullptr, nullptr, Argv.data(), environ);
    if (Rc != 0) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("posix_spawn failed for '{}': {}", Request.ExecutablePath, std::strerror(Rc))
        );
    }
    return {};
}

#endif

std::string ReadEnvironmentVariable(std::string_view Name) {
    const std::string NameString(Name);
#if defined(_WIN32)
    char* Buffer = nullptr;
    std::size_t Length = 0;
    if (_dupenv_s(&Buffer, &Length, NameString.c_str()) != 0 || Buffer == nullptr) {
        return {};
    }
    std::string Value(Buffer);
    std::free(Buffer);
    return Value;
#else
    const char* Value = std::getenv(NameString.c_str());
    return (Value != nullptr) ? std::string(Value) : std::string{};
#endif
}

}  // namespace plana::platform
