#include "plana/platform/Process.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <vector>

#include "ProcessSpawn.h"
#include "plana/core/Types.h"

#if defined(_WIN32)
#include <Windows.h>
#include <psapi.h>
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>

// NOLINTNEXTLINE(readability-identifier-naming)
extern char** environ;
#endif

namespace plana::platform {

std::optional<std::uint64_t> TryGetProcessMemoryBytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS Counters{};
    if (::K32GetProcessMemoryInfo(::GetCurrentProcess(), &Counters, sizeof(Counters)) == FALSE) {
        return std::nullopt;
    }
    return Counters.WorkingSetSize;
#else
    std::ifstream Pages("/proc/self/statm");
    u64 Total = 0;
    u64 Resident = 0;
    if (!(Pages >> Total >> Resident)) {
        return std::nullopt;
    }
    return Resident * static_cast<u64>(::sysconf(_SC_PAGESIZE));
#endif
}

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

std::string BuildWindowsCommandLine(const ProcessLaunchOptions& Options) {
    std::string Line = QuoteWindowsCommandLineArgument(Options.ExecutablePath);
    for (const std::string& Argument : Options.Arguments) {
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
    MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), Out.data(), Needed);
    return Out;
}

core::Result<PROCESS_INFORMATION> CreateProcessWithStandardHandles(
    std::string_view DisplayPath,
    const std::wstring& Application,
    std::wstring& CommandLine,
    DWORD CreationFlags,
    const std::wstring& Directory,
    const StandardHandles& Handles
) {
    HANDLE Self = GetCurrentProcess();
    std::array<HANDLE, 3> Duplicates{nullptr, nullptr, nullptr};
    std::vector<HANDLE> InheritedHandles;
    InheritedHandles.reserve(Duplicates.size());
    const std::array<HANDLE, 3> Sources{Handles.Input, Handles.Output, Handles.Error};
    for (std::size_t Index = 0; Index < Sources.size(); ++Index) {
        if (Sources[Index] == nullptr || Sources[Index] == INVALID_HANDLE_VALUE ||
            DuplicateHandle(Self, Sources[Index], Self, &Duplicates[Index], 0, TRUE, DUPLICATE_SAME_ACCESS) == FALSE) {
            Duplicates[Index] = nullptr;
            continue;
        }
        InheritedHandles.push_back(Duplicates[Index]);
    }
    const auto CloseDuplicates = [&Duplicates] {
        for (HANDLE& Duplicate : Duplicates) {
            if (Duplicate != nullptr) {
                CloseHandle(Duplicate);
                Duplicate = nullptr;
            }
        }
    };

    SIZE_T AttributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &AttributeBytes);
    std::vector<std::byte> AttributeStorage(AttributeBytes);
    auto* AttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttributeStorage.data());
    if (InitializeProcThreadAttributeList(AttributeList, 1, 0, &AttributeBytes) == FALSE) {
        std::string Message = std::format("process attribute list failed (error {})", GetLastError());
        CloseDuplicates();
        return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
    }
    if (!InheritedHandles.empty() &&
        UpdateProcThreadAttribute(
            AttributeList,
            0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            static_cast<void*>(InheritedHandles.data()),
            sizeof(HANDLE) * InheritedHandles.size(),
            nullptr,
            nullptr
        ) == FALSE) {
        std::string Message = std::format("process attribute list failed (error {})", GetLastError());
        DeleteProcThreadAttributeList(AttributeList);
        CloseDuplicates();
        return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
    }

    STARTUPINFOEXW Startup{};
    Startup.StartupInfo.cb = sizeof(Startup);
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Startup.StartupInfo.hStdInput = Duplicates[0];
    Startup.StartupInfo.hStdOutput = Duplicates[1];
    Startup.StartupInfo.hStdError = Duplicates[2];
    Startup.lpAttributeList = AttributeList;

    PROCESS_INFORMATION Info{};
    const BOOL Created = CreateProcessW(
        Application.c_str(),
        CommandLine.data(),
        nullptr,
        nullptr,
        !InheritedHandles.empty() ? TRUE : FALSE,
        CreationFlags | EXTENDED_STARTUPINFO_PRESENT,
        nullptr,
        Directory.empty() ? nullptr : Directory.c_str(),
        &Startup.StartupInfo,
        &Info
    );
    const DWORD CreateError = GetLastError();
    DeleteProcThreadAttributeList(AttributeList);
    CloseDuplicates();
    if (Created == FALSE) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("CreateProcessW failed for '{}' (error {})", DisplayPath, CreateError)
        );
    }
    return Info;
}

std::string WideToUtf8(std::wstring_view Text) {
    if (Text.empty()) {
        return {};
    }
    const i32 Needed =
        WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), nullptr, 0, nullptr, nullptr);
    std::string Out(static_cast<std::size_t>(Needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()), Out.data(), Needed, nullptr, nullptr);
    return Out;
}

std::string SystemTextToUtf8(std::string_view Text) {
    if (Text.empty() ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), static_cast<i32>(Text.size()), nullptr, 0) >
            0) {
        return std::string(Text);
    }
    // The engine's own code page (CP_ACP) is UTF-8, by its manifest.
    DWORD SystemCodePage = CP_ACP;
    GetLocaleInfoEx(
        LOCALE_NAME_SYSTEM_DEFAULT,
        LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
        reinterpret_cast<LPWSTR>(&SystemCodePage),
        sizeof(SystemCodePage) / sizeof(wchar_t)
    );
    std::wstring Wide(Text.size(), L'\0');
    Wide.resize(
        static_cast<std::size_t>(MultiByteToWideChar(
            SystemCodePage,
            0,
            Text.data(),
            static_cast<i32>(Text.size()),
            Wide.data(),
            static_cast<i32>(Wide.size())
        ))
    );
    return WideToUtf8(Wide);
}

std::uint32_t GetCurrentProcessIdentifier() noexcept {
    return static_cast<std::uint32_t>(GetCurrentProcessId());
}

bool WaitForProcessExit(std::uint32_t ProcessIdentifier, std::chrono::milliseconds Timeout) {
    HANDLE Process = OpenProcess(SYNCHRONIZE, FALSE, ProcessIdentifier);
    if (Process == nullptr) {
        return true;
    }
    const DWORD Waited = WaitForSingleObject(Process, static_cast<DWORD>(Timeout.count()));
    CloseHandle(Process);
    return Waited == WAIT_OBJECT_0;
}

bool StopProcess(std::uint32_t ProcessIdentifier) {
    HANDLE Process = OpenProcess(PROCESS_TERMINATE, FALSE, ProcessIdentifier);
    if (Process != nullptr) {
        TerminateProcess(Process, 1);
        CloseHandle(Process);
    }
    return WaitForProcessExit(ProcessIdentifier, std::chrono::seconds(10));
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

core::Result<void> LaunchProcess(const ProcessLaunchOptions& Options, u32* OutProcess) {
    if (Options.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
    }
    std::wstring CommandLine = Utf8ToWide(BuildWindowsCommandLine(Options));
    const core::Result<PROCESS_INFORMATION> Started = CreateProcessWithStandardHandles(
        Options.ExecutablePath,
        Utf8ToWide(Options.ExecutablePath),
        CommandLine,
        Options.HideConsole ? DWORD{CREATE_NO_WINDOW} : DWORD{0},
        {},
        StandardHandles{
            .Input = GetStdHandle(STD_INPUT_HANDLE),
            .Output = GetStdHandle(STD_OUTPUT_HANDLE),
            .Error = GetStdHandle(STD_ERROR_HANDLE),
        }
    );
    if (!Started) {
        return core::Fail(Started.error());
    }
    if (OutProcess != nullptr) {
        *OutProcess = static_cast<u32>(Started->dwProcessId);
    }
    CloseHandle(Started->hThread);
    CloseHandle(Started->hProcess);
    return {};
}

#else

std::string SystemTextToUtf8(std::string_view Text) {
    return std::string(Text);
}

std::uint32_t GetCurrentProcessIdentifier() noexcept {
    return static_cast<std::uint32_t>(getpid());
}

namespace {

// A zombie has exited: only its parent has not asked for the exit code yet.
bool IsRunning(std::uint32_t ProcessIdentifier) {
    std::ifstream Stream(std::format("/proc/{}/stat", ProcessIdentifier));
    std::string Status;
    std::getline(Stream, Status);
    const std::size_t NameEnd = Status.rfind(')');
    return NameEnd != std::string::npos && Status.compare(NameEnd, 3u, ") Z") != 0;
}

}  // namespace

bool WaitForProcessExit(std::uint32_t ProcessIdentifier, std::chrono::milliseconds Timeout) {
    const auto Deadline = std::chrono::steady_clock::now() + Timeout;
    while (IsRunning(ProcessIdentifier)) {
        if (std::chrono::steady_clock::now() >= Deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

bool StopProcess(std::uint32_t ProcessIdentifier) {
    kill(static_cast<pid_t>(ProcessIdentifier), SIGKILL);
    return WaitForProcessExit(ProcessIdentifier, std::chrono::seconds(10));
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
    std::size_t Start = Data.find('\0');
    while (Start != std::string::npos && Start + 1u < Data.size()) {
        const std::size_t End = Data.find('\0', Start + 1u);
        Out.push_back(Data.substr(Start + 1u, End - Start - 1u));
        Start = End;
    }
    return Out;
}

std::vector<char*> BuildSpawnArgv(const ProcessLaunchOptions& Options, std::vector<std::string>& OutStorage) {
    OutStorage.clear();
    OutStorage.reserve(Options.Arguments.size() + 1u);
    OutStorage.push_back(Options.ExecutablePath);
    OutStorage.insert(OutStorage.end(), Options.Arguments.begin(), Options.Arguments.end());
    std::vector<char*> Argv;
    Argv.reserve(OutStorage.size() + 1u);
    for (std::string& Item : OutStorage) {
        Argv.push_back(Item.data());
    }
    Argv.push_back(nullptr);
    return Argv;
}

core::Result<void> LaunchProcess(const ProcessLaunchOptions& Options, u32* OutProcess) {
    if (Options.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
    }
    std::vector<std::string> Storage;
    const std::vector<char*> Argv = BuildSpawnArgv(Options, Storage);

    pid_t Child = 0;
    const i32 Rc = posix_spawn(&Child, Options.ExecutablePath.c_str(), nullptr, nullptr, Argv.data(), environ);
    if (Rc != 0) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("posix_spawn failed for '{}': {}", Options.ExecutablePath, std::strerror(Rc))
        );
    }
    if (OutProcess != nullptr) {
        *OutProcess = static_cast<u32>(Child);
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
