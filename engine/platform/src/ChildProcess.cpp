#include "plana/platform/ChildProcess.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <format>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "ProcessSpawn.h"
#include "plana/core/AsciiText.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>

// POSIX-mandated global (unistd.h); its name is not ours to choose.
// NOLINTNEXTLINE(readability-identifier-naming)
extern char** environ;
#endif

namespace plana::platform {

namespace {

// Bytes read from one output pipe, cut into lines on demand. Written by a reader thread, read by the owner.
class LineBuffer {
public:
    void Append(const char* Data, std::size_t Size) {
        const std::scoped_lock Lock(Mutex);
        Pending.append(Data, Size);
    }

    void MarkClosed() noexcept {
        Closed.store(true);
    }

    [[nodiscard]] bool IsClosed() const noexcept {
        return Closed.load();
    }

    [[nodiscard]] std::vector<std::string> TakeLines() {
        const std::scoped_lock Lock(Mutex);
        std::vector<std::string> Lines;
        std::size_t Start = 0;
        for (std::size_t NewLine = Pending.find('\n'); NewLine != std::string::npos;
             NewLine = Pending.find('\n', Start)) {
            std::size_t End = NewLine;
            if (End > Start && Pending[End - 1u] == '\r') {
                --End;
            }
            Lines.emplace_back(Pending.substr(Start, End - Start));
            Start = NewLine + 1u;
        }
        Pending.erase(0, Start);
        if (Closed.load() && !Pending.empty()) {
            Lines.emplace_back(std::move(Pending));
            Pending.clear();
        }
        return Lines;
    }

    void Reset() {
        const std::scoped_lock Lock(Mutex);
        Pending.clear();
        Closed.store(false);
    }

private:
    std::mutex Mutex;
    std::string Pending;
    std::atomic<bool> Closed{false};
};

}  // namespace

std::string FindExecutableOnPath(std::string_view Name) {
    if (Name.empty()) {
        return {};
    }
    std::error_code Error;
    const std::filesystem::path Direct(Name);
    if (Direct.has_parent_path()) {
        return std::filesystem::is_regular_file(Direct, Error) ? Direct.string() : std::string{};
    }
#if defined(_WIN32)
    constexpr char PathSeparator = ';';
    const std::vector<std::string> Extensions =
        Direct.has_extension() ? std::vector<std::string>{""} : std::vector<std::string>{".exe", ".cmd", ".bat"};
#else
    constexpr char PathSeparator = ':';
    const std::vector<std::string> Extensions{""};
#endif
    const std::string PathValue = ReadEnvironmentVariable("PATH");
    const std::string_view PathList(PathValue);
    std::size_t Start = 0;
    while (Start <= PathList.size()) {
        std::size_t End = PathList.find(PathSeparator, Start);
        if (End == std::string_view::npos) {
            End = PathList.size();
        }
        const std::string_view Directory = PathList.substr(Start, End - Start);
        if (!Directory.empty()) {
            for (const std::string& Extension : Extensions) {
                const std::filesystem::path Candidate =
                    std::filesystem::path(Directory) / (std::string(Name) + Extension);
                if (std::filesystem::is_regular_file(Candidate, Error)) {
                    return Candidate.string();
                }
            }
        }
        Start = End + 1u;
    }
    return {};
}

#if defined(_WIN32)

namespace {

void CloseHandleIfValid(HANDLE& Handle) noexcept {
    if (Handle != nullptr && Handle != INVALID_HANDLE_VALUE) {
        CloseHandle(Handle);
    }
    Handle = nullptr;
}

[[nodiscard]] bool CreateInheritablePipe(HANDLE& OutRead, HANDLE& OutWrite, bool ParentReads) {
    SECURITY_ATTRIBUTES Attributes{};
    Attributes.nLength = sizeof(Attributes);
    Attributes.bInheritHandle = TRUE;
    if (CreatePipe(&OutRead, &OutWrite, &Attributes, 0) == FALSE) {
        return false;
    }
    // Only the child's end stays inheritable.
    return SetHandleInformation(ParentReads ? OutRead : OutWrite, HANDLE_FLAG_INHERIT, 0) != FALSE;
}

}  // namespace

struct ChildProcess::ImplState {
    HANDLE Process = nullptr;
    HANDLE Job = nullptr;
    HANDLE InputWrite = nullptr;
    HANDLE OutputRead = nullptr;
    HANDLE ErrorRead = nullptr;
    std::mutex InputMutex;
    LineBuffer Output;
    LineBuffer Error;
    std::thread OutputThread;
    std::thread ErrorThread;
    bool Started = false;

    static void ReadLoop(HANDLE Pipe, LineBuffer& Target) {
        std::array<char, 4096> Buffer{};
        DWORD Read = 0;
        while (ReadFile(Pipe, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Read, nullptr) != FALSE && Read > 0) {
            Target.Append(Buffer.data(), Read);
        }
        Target.MarkClosed();
    }

    [[nodiscard]] core::Result<void> Launch(const ProcessLaunchRequest& Request, std::string_view WorkingDirectory) {
        HANDLE ChildInputRead = nullptr;
        HANDLE ChildOutputWrite = nullptr;
        HANDLE ChildErrorWrite = nullptr;
        const auto CloseChildEnds = [&] {
            CloseHandleIfValid(ChildInputRead);
            CloseHandleIfValid(ChildOutputWrite);
            CloseHandleIfValid(ChildErrorWrite);
        };
        if (!CreateInheritablePipe(ChildInputRead, InputWrite, false) ||
            !CreateInheritablePipe(OutputRead, ChildOutputWrite, true) ||
            !CreateInheritablePipe(ErrorRead, ChildErrorWrite, true)) {
            std::string Message = std::format("CreatePipe failed (error {})", GetLastError());
            CloseChildEnds();
            return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
        }

        // Inherit only the three pipe ends, not every inheritable handle this process happens to hold.
        std::array<HANDLE, 3> InheritedHandles{ChildInputRead, ChildOutputWrite, ChildErrorWrite};
        SIZE_T AttributeBytes = 0;
        (void)InitializeProcThreadAttributeList(nullptr, 1, 0, &AttributeBytes);
        std::vector<std::byte> AttributeStorage(AttributeBytes);
        auto* AttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttributeStorage.data());
        if (InitializeProcThreadAttributeList(AttributeList, 1, 0, &AttributeBytes) == FALSE ||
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
            CloseChildEnds();
            return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
        }

        STARTUPINFOEXW Startup{};
        Startup.StartupInfo.cb = sizeof(Startup);
        Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        Startup.StartupInfo.hStdInput = ChildInputRead;
        Startup.StartupInfo.hStdOutput = ChildOutputWrite;
        Startup.StartupInfo.hStdError = ChildErrorWrite;
        Startup.lpAttributeList = AttributeList;

        // Batch scripts (npm installs `claude.cmd`) cannot be started directly; cmd.exe runs them.
        const std::string Extension =
            core::ToLowerAscii(std::filesystem::path(Request.ExecutablePath).extension().string());
        const bool IsBatchScript = Extension == ".cmd" || Extension == ".bat";
        std::wstring Application;
        std::wstring CommandLine;
        if (IsBatchScript) {
            std::array<wchar_t, MAX_PATH> SystemDirectory{};
            const UINT Length = GetSystemDirectoryW(SystemDirectory.data(), static_cast<UINT>(SystemDirectory.size()));
            Application = std::wstring(SystemDirectory.data(), Length) + L"\\cmd.exe";
            CommandLine = L"cmd.exe /d /s /c \"" + Utf8ToWide(BuildWindowsCommandLine(Request)) + L"\"";
        } else {
            Application = Utf8ToWide(Request.ExecutablePath);
            CommandLine = Utf8ToWide(BuildWindowsCommandLine(Request));
        }
        const std::wstring Directory = Utf8ToWide(WorkingDirectory);

        PROCESS_INFORMATION Info{};
        const BOOL Created = CreateProcessW(
            Application.c_str(),
            CommandLine.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
            nullptr,
            Directory.empty() ? nullptr : Directory.c_str(),
            &Startup.StartupInfo,
            &Info
        );
        const DWORD CreateError = GetLastError();
        DeleteProcThreadAttributeList(AttributeList);
        CloseChildEnds();
        if (Created == FALSE) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("CreateProcessW failed for '{}' (error {})", Request.ExecutablePath, CreateError)
            );
        }

        // Kill-on-close job: the child and everything it starts die with this process.
        Job = CreateJobObjectW(nullptr, nullptr);
        if (Job != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
            Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            (void)SetInformationJobObject(Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits));
            (void)AssignProcessToJobObject(Job, Info.hProcess);
        }
        (void)ResumeThread(Info.hThread);
        CloseHandle(Info.hThread);
        Process = Info.hProcess;

        OutputThread = std::thread([this] {
            ReadLoop(OutputRead, Output);
        });
        ErrorThread = std::thread([this] {
            ReadLoop(ErrorRead, Error);
        });
        Started = true;
        return {};
    }

    [[nodiscard]] bool Write(std::string_view Line) {
        const std::scoped_lock Lock(InputMutex);
        if (InputWrite == nullptr) {
            return false;
        }
        std::string Data(Line);
        Data.push_back('\n');
        std::size_t Offset = 0;
        while (Offset < Data.size()) {
            DWORD Written = 0;
            if (WriteFile(
                    InputWrite,
                    Data.data() + Offset,
                    static_cast<DWORD>(Data.size() - Offset),
                    &Written,
                    nullptr
                ) == FALSE ||
                Written == 0) {
                return false;
            }
            Offset += Written;
        }
        return true;
    }

    void CloseInput() {
        const std::scoped_lock Lock(InputMutex);
        CloseHandleIfValid(InputWrite);
    }

    [[nodiscard]] bool IsRunning() const {
        return Process != nullptr && WaitForSingleObject(Process, 0) == WAIT_TIMEOUT;
    }

    [[nodiscard]] std::optional<i32> ExitCode() const {
        if (Process == nullptr || IsRunning() || !Output.IsClosed() || !Error.IsClosed()) {
            return std::nullopt;
        }
        DWORD Code = 0;
        if (GetExitCodeProcess(Process, &Code) == FALSE) {
            return std::nullopt;
        }
        return static_cast<i32>(Code);
    }

    void Kill() {
        if (Job != nullptr) {
            (void)TerminateJobObject(Job, 1);
        } else if (IsRunning()) {
            (void)TerminateProcess(Process, 1);
        }
    }

    void Release() {
        CloseInput();
        if (OutputThread.joinable()) {
            OutputThread.join();
        }
        if (ErrorThread.joinable()) {
            ErrorThread.join();
        }
        CloseHandleIfValid(OutputRead);
        CloseHandleIfValid(ErrorRead);
        CloseHandleIfValid(Process);
        CloseHandleIfValid(Job);
        Started = false;
    }
};

#else

namespace {

void CloseFileIfOpen(i32& Descriptor) noexcept {
    if (Descriptor >= 0) {
        (void)close(Descriptor);
    }
    Descriptor = -1;
}

}  // namespace

struct ChildProcess::ImplState {
    pid_t ProcessId = -1;
    i32 InputWrite = -1;
    i32 OutputRead = -1;
    i32 ErrorRead = -1;
    std::optional<i32> ExitStatus;
    std::mutex InputMutex;
    LineBuffer Output;
    LineBuffer Error;
    std::thread OutputThread;
    std::thread ErrorThread;
    bool Started = false;

    static void ReadLoop(i32 Descriptor, LineBuffer& Target) {
        std::array<char, 4096> Buffer{};
        for (;;) {
            const ssize_t Read = read(Descriptor, Buffer.data(), Buffer.size());
            if (Read > 0) {
                Target.Append(Buffer.data(), static_cast<std::size_t>(Read));
            } else if (Read < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        Target.MarkClosed();
    }

    [[nodiscard]] core::Result<void> Launch(const ProcessLaunchRequest& Request, std::string_view WorkingDirectory) {
        std::array<i32, 2> InputPipe{-1, -1};
        std::array<i32, 2> OutputPipe{-1, -1};
        std::array<i32, 2> ErrorPipe{-1, -1};
        const auto CloseAll = [&] {
            for (std::array<i32, 2>* Pipe : {&InputPipe, &OutputPipe, &ErrorPipe}) {
                CloseFileIfOpen((*Pipe)[0]);
                CloseFileIfOpen((*Pipe)[1]);
            }
        };
        if (pipe2(InputPipe.data(), O_CLOEXEC) != 0 || pipe2(OutputPipe.data(), O_CLOEXEC) != 0 ||
            pipe2(ErrorPipe.data(), O_CLOEXEC) != 0) {
            std::string Message = std::format("pipe2 failed: {}", std::strerror(errno));
            CloseAll();
            return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
        }

        posix_spawn_file_actions_t Actions{};
        (void)posix_spawn_file_actions_init(&Actions);
        (void)posix_spawn_file_actions_adddup2(&Actions, InputPipe[0], STDIN_FILENO);
        (void)posix_spawn_file_actions_adddup2(&Actions, OutputPipe[1], STDOUT_FILENO);
        (void)posix_spawn_file_actions_adddup2(&Actions, ErrorPipe[1], STDERR_FILENO);
        const std::string Directory(WorkingDirectory);
        if (!Directory.empty()) {
            (void)posix_spawn_file_actions_addchdir_np(&Actions, Directory.c_str());
        }
        // Own process group, so Terminate also kills whatever the child started.
        posix_spawnattr_t Attributes{};
        (void)posix_spawnattr_init(&Attributes);
        (void)posix_spawnattr_setflags(&Attributes, POSIX_SPAWN_SETPGROUP);
        (void)posix_spawnattr_setpgroup(&Attributes, 0);

        std::vector<std::string> Storage;
        const std::vector<char*> Argv = BuildSpawnArgv(Request, Storage);

        const bool SearchPath = Request.ExecutablePath.find('/') == std::string::npos;
        const i32 SpawnError = SearchPath
            ? posix_spawnp(&ProcessId, Request.ExecutablePath.c_str(), &Actions, &Attributes, Argv.data(), environ)
            : posix_spawn(&ProcessId, Request.ExecutablePath.c_str(), &Actions, &Attributes, Argv.data(), environ);
        (void)posix_spawn_file_actions_destroy(&Actions);
        (void)posix_spawnattr_destroy(&Attributes);
        if (SpawnError != 0) {
            ProcessId = -1;
            CloseAll();
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("posix_spawn failed for '{}': {}", Request.ExecutablePath, std::strerror(SpawnError))
            );
        }

        InputWrite = std::exchange(InputPipe[1], -1);
        OutputRead = std::exchange(OutputPipe[0], -1);
        ErrorRead = std::exchange(ErrorPipe[0], -1);
        CloseAll();
        OutputThread = std::thread([this] {
            ReadLoop(OutputRead, Output);
        });
        ErrorThread = std::thread([this] {
            ReadLoop(ErrorRead, Error);
        });
        Started = true;
        return {};
    }

    [[nodiscard]] bool Write(std::string_view Line) {
        const std::scoped_lock Lock(InputMutex);
        if (InputWrite < 0) {
            return false;
        }
        std::string Data(Line);
        Data.push_back('\n');
        // A write to a pipe whose reader exited raises SIGPIPE; block it on this thread and drop the pending signal so
        // a dead child shows up as a failed write instead of killing the engine.
        sigset_t PipeSignal{};
        sigemptyset(&PipeSignal);
        sigaddset(&PipeSignal, SIGPIPE);
        sigset_t PreviousMask{};
        (void)pthread_sigmask(SIG_BLOCK, &PipeSignal, &PreviousMask);
        bool Ok = true;
        std::size_t Offset = 0;
        while (Offset < Data.size()) {
            const ssize_t Written = write(InputWrite, Data.data() + Offset, Data.size() - Offset);
            if (Written < 0 && errno == EINTR) {
                continue;
            }
            if (Written <= 0) {
                Ok = false;
                if (errno == EPIPE) {
                    const timespec NoWait{};
                    (void)sigtimedwait(&PipeSignal, nullptr, &NoWait);
                }
                break;
            }
            Offset += static_cast<std::size_t>(Written);
        }
        (void)pthread_sigmask(SIG_SETMASK, &PreviousMask, nullptr);
        return Ok;
    }

    void CloseInput() {
        const std::scoped_lock Lock(InputMutex);
        CloseFileIfOpen(InputWrite);
    }

    void Reap(bool Block) {
        if (ProcessId <= 0 || ExitStatus.has_value()) {
            return;
        }
        i32 Status = 0;
        pid_t Result = 0;
        do {
            Result = waitpid(ProcessId, &Status, Block ? 0 : WNOHANG);
        } while (Result < 0 && errno == EINTR);
        if (Result == ProcessId) {
            ExitStatus = WIFEXITED(Status) ? WEXITSTATUS(Status) : 128 + WTERMSIG(Status);
        } else if (Result < 0) {
            ExitStatus = -1;
        }
    }

    [[nodiscard]] bool IsRunning() {
        Reap(false);
        return ProcessId > 0 && !ExitStatus.has_value();
    }

    [[nodiscard]] std::optional<i32> ExitCode() {
        Reap(false);
        if (!ExitStatus.has_value() || !Output.IsClosed() || !Error.IsClosed()) {
            return std::nullopt;
        }
        return ExitStatus;
    }

    void Kill() {
        if (ProcessId > 0 && !ExitStatus.has_value()) {
            (void)kill(-ProcessId, SIGKILL);
            Reap(true);
        }
    }

    void Release() {
        CloseInput();
        if (OutputThread.joinable()) {
            OutputThread.join();
        }
        if (ErrorThread.joinable()) {
            ErrorThread.join();
        }
        CloseFileIfOpen(OutputRead);
        CloseFileIfOpen(ErrorRead);
        Reap(true);
        ProcessId = -1;
        Started = false;
    }
};

#endif

ChildProcess::ChildProcess()
    : Impl(std::make_unique<ImplState>()) {}

ChildProcess::~ChildProcess() {
    Terminate();
}

core::Result<void> ChildProcess::Start(const ProcessLaunchRequest& Request, std::string_view WorkingDirectory) {
    if (Impl->Started) {
        return core::Fail(core::ErrorCode::Refused, "child process is already running");
    }
    if (Request.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
    }
    Impl = std::make_unique<ImplState>();
    return Impl->Launch(Request, WorkingDirectory);
}

bool ChildProcess::WriteLine(std::string_view Line) {
    return Impl->Started && Impl->Write(Line);
}

void ChildProcess::CloseInput() {
    Impl->CloseInput();
}

std::vector<std::string> ChildProcess::TakeOutputLines() {
    return Impl->Output.TakeLines();
}

std::vector<std::string> ChildProcess::TakeErrorLines() {
    return Impl->Error.TakeLines();
}

bool ChildProcess::IsRunning() {
    return Impl->Started && Impl->IsRunning();
}

std::optional<i32> ChildProcess::GetExitCode() {
    return Impl->Started ? Impl->ExitCode() : std::nullopt;
}

void ChildProcess::Terminate() {
    if (!Impl || !Impl->Started) {
        return;
    }
    Impl->Kill();
    Impl->Release();
}

}  // namespace plana::platform
