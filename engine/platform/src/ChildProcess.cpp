#include "plana/platform/ChildProcess.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <iterator>
#include <mutex>
#include <ranges>
#include <system_error>
#include <thread>
#include <utility>

#include "ProcessSpawn.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Thread.h"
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

// NOLINTNEXTLINE(readability-identifier-naming)
extern char** environ;
#endif

namespace plana::platform {

namespace {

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
    const std::string PathList = ReadEnvironmentVariable("PATH");
    for (const auto DirectoryRange : std::views::split(PathList, PathSeparator)) {
        const std::filesystem::path Directory{std::string_view(DirectoryRange)};
        if (Directory.empty()) {
            continue;
        }
        for (const std::string& Extension : Extensions) {
            const std::filesystem::path Candidate = Directory / (std::string(Name) + Extension);
            if (std::filesystem::is_regular_file(Candidate, Error)) {
                return Candidate.string();
            }
        }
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

// Images go through it, and the default size would pass them on in pieces of 4 KiB.
constexpr DWORD PipeBytes = 1u << 20u;

[[nodiscard]] bool CreatePrivatePipe(HANDLE& OutRead, HANDLE& OutWrite) {
    return CreatePipe(&OutRead, &OutWrite, nullptr, PipeBytes) != FALSE;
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
    std::jthread OutputThread;
    std::jthread ErrorThread;
    bool Started = false;

    static void ReadLoop(HANDLE Pipe, LineBuffer& Target) {
        std::array<char, 4096> Buffer{};
        DWORD Read = 0;
        while (ReadFile(Pipe, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Read, nullptr) != FALSE && Read > 0) {
            Target.Append(Buffer.data(), Read);
        }
        Target.MarkClosed();
    }

    void CloseOwnEnds() noexcept {
        CloseHandleIfValid(InputWrite);
        CloseHandleIfValid(OutputRead);
        CloseHandleIfValid(ErrorRead);
    }

    [[nodiscard]] core::Result<void> Launch(const ProcessLaunchOptions& Options, std::string_view WorkingDirectory) {
        HANDLE ChildInputRead = nullptr;
        HANDLE ChildOutputWrite = nullptr;
        HANDLE ChildErrorWrite = nullptr;
        const auto CloseChildEnds = [&] {
            CloseHandleIfValid(ChildInputRead);
            CloseHandleIfValid(ChildOutputWrite);
            CloseHandleIfValid(ChildErrorWrite);
        };
        if (!CreatePrivatePipe(ChildInputRead, InputWrite) || !CreatePrivatePipe(OutputRead, ChildOutputWrite) ||
            !CreatePrivatePipe(ErrorRead, ChildErrorWrite)) {
            std::string Message = std::format("CreatePipe failed (error {})", GetLastError());
            CloseChildEnds();
            CloseOwnEnds();
            return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
        }

        const std::string Extension =
            core::ToLowerAscii(std::filesystem::path(Options.ExecutablePath).extension().string());
        const bool IsBatchScript = Extension == ".cmd" || Extension == ".bat";
        std::wstring Application;
        std::wstring CommandLine;
        if (IsBatchScript) {
            std::array<wchar_t, MAX_PATH> SystemDirectory{};
            const UINT Length = GetSystemDirectoryW(SystemDirectory.data(), static_cast<UINT>(SystemDirectory.size()));
            Application = std::wstring(SystemDirectory.data(), Length) + L"\\cmd.exe";
            CommandLine = L"cmd.exe /d /s /c \"" + Utf8ToWide(BuildWindowsCommandLine(Options)) + L"\"";
        } else {
            Application = Utf8ToWide(Options.ExecutablePath);
            CommandLine = Utf8ToWide(BuildWindowsCommandLine(Options));
        }

        const core::Result<PROCESS_INFORMATION> Created = CreateProcessWithStandardHandles(
            Options.ExecutablePath,
            Application,
            CommandLine,
            CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
            Utf8ToWide(WorkingDirectory),
            StandardHandles{.Input = ChildInputRead, .Output = ChildOutputWrite, .Error = ChildErrorWrite}
        );
        CloseChildEnds();
        if (!Created) {
            CloseOwnEnds();
            return core::Fail(Created.error());
        }
        const PROCESS_INFORMATION& Info = *Created;

        Job = CreateJobObjectW(nullptr, nullptr);
        if (Job != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
            Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits));
            AssignProcessToJobObject(Job, Info.hProcess);
        }
        ResumeThread(Info.hThread);
        CloseHandle(Info.hThread);
        Process = Info.hProcess;

        OutputThread = core::StartThread([this] {
            ReadLoop(OutputRead, Output);
        });
        ErrorThread = core::StartThread([this] {
            ReadLoop(ErrorRead, Error);
        });
        Started = true;
        return {};
    }

    [[nodiscard]] bool Write(std::string_view Data) {
        const std::scoped_lock Lock(InputMutex);
        if (InputWrite == nullptr) {
            return false;
        }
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
            TerminateJobObject(Job, 1);
        } else if (IsRunning()) {
            TerminateProcess(Process, 1);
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
        WaitForSingleObject(Process, INFINITE);
        CloseHandleIfValid(Process);
        CloseHandleIfValid(Job);
        Started = false;
    }
};

#else

namespace {

void CloseFileIfOpen(i32& Descriptor) noexcept {
    if (Descriptor >= 0) {
        close(Descriptor);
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
    std::jthread OutputThread;
    std::jthread ErrorThread;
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

    [[nodiscard]] core::Result<void> Launch(const ProcessLaunchOptions& Options, std::string_view WorkingDirectory) {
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
        posix_spawn_file_actions_init(&Actions);
        posix_spawn_file_actions_adddup2(&Actions, InputPipe[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&Actions, OutputPipe[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&Actions, ErrorPipe[1], STDERR_FILENO);
        const std::string Directory(WorkingDirectory);
        if (!Directory.empty()) {
            posix_spawn_file_actions_addchdir_np(&Actions, Directory.c_str());
        }
        posix_spawnattr_t Attributes{};
        posix_spawnattr_init(&Attributes);
        posix_spawnattr_setflags(&Attributes, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&Attributes, 0);

        std::vector<std::string> Storage;
        const std::vector<char*> Argv = BuildSpawnArgv(Options, Storage);

        const bool SearchPath = Options.ExecutablePath.find('/') == std::string::npos;
        const i32 SpawnError = SearchPath
            ? posix_spawnp(&ProcessId, Options.ExecutablePath.c_str(), &Actions, &Attributes, Argv.data(), environ)
            : posix_spawn(&ProcessId, Options.ExecutablePath.c_str(), &Actions, &Attributes, Argv.data(), environ);
        posix_spawn_file_actions_destroy(&Actions);
        posix_spawnattr_destroy(&Attributes);
        if (SpawnError != 0) {
            ProcessId = -1;
            CloseAll();
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("posix_spawn failed for '{}': {}", Options.ExecutablePath, std::strerror(SpawnError))
            );
        }

        InputWrite = std::exchange(InputPipe[1], -1);
        OutputRead = std::exchange(OutputPipe[0], -1);
        ErrorRead = std::exchange(ErrorPipe[0], -1);
        CloseAll();
        OutputThread = core::StartThread([this] {
            ReadLoop(OutputRead, Output);
        });
        ErrorThread = core::StartThread([this] {
            ReadLoop(ErrorRead, Error);
        });
        Started = true;
        return {};
    }

    [[nodiscard]] bool Write(std::string_view Data) {
        const std::scoped_lock Lock(InputMutex);
        if (InputWrite < 0) {
            return false;
        }
        sigset_t PipeSignal{};
        sigemptyset(&PipeSignal);
        sigaddset(&PipeSignal, SIGPIPE);
        sigset_t PreviousMask{};
        pthread_sigmask(SIG_BLOCK, &PipeSignal, &PreviousMask);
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
                    sigtimedwait(&PipeSignal, nullptr, &NoWait);
                }
                break;
            }
            Offset += static_cast<std::size_t>(Written);
        }
        pthread_sigmask(SIG_SETMASK, &PreviousMask, nullptr);
        return Ok;
    }

    void CloseInput() {
        const std::scoped_lock Lock(InputMutex);
        CloseFileIfOpen(InputWrite);
    }

    // Notes the exit but leaves the child unreaped until Release(): until then its process group id cannot be reused,
    // so Kill() still reaches processes the child started and left behind.
    void ObserveExit() {
        if (ProcessId <= 0 || ExitStatus.has_value()) {
            return;
        }
        siginfo_t Info{};
        i32 Result = 0;
        do {
            Result = waitid(P_PID, static_cast<id_t>(ProcessId), &Info, WEXITED | WNOHANG | WNOWAIT);
        } while (Result < 0 && errno == EINTR);
        if (Result < 0) {
            ExitStatus = -1;
        } else if (Info.si_pid == ProcessId) {
            ExitStatus = Info.si_code == CLD_EXITED ? Info.si_status : 128 + Info.si_status;
        }
    }

    [[nodiscard]] bool IsRunning() {
        ObserveExit();
        return ProcessId > 0 && !ExitStatus.has_value();
    }

    [[nodiscard]] std::optional<i32> ExitCode() {
        ObserveExit();
        if (!ExitStatus.has_value() || !Output.IsClosed() || !Error.IsClosed()) {
            return std::nullopt;
        }
        return ExitStatus;
    }

    void Kill() const {
        if (ProcessId > 0) {
            kill(-ProcessId, SIGKILL);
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
        while (waitpid(ProcessId, nullptr, 0) < 0 && errno == EINTR) {
        }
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

core::Result<void> ChildProcess::Start(const ProcessLaunchOptions& Options, std::string_view WorkingDirectory) {
    if (Impl->Started) {
        return core::Fail(core::ErrorCode::Refused, "child process is already running");
    }
    if (Options.ExecutablePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "executable path is empty");
    }
    Impl = std::make_unique<ImplState>();
    return Impl->Launch(Options, WorkingDirectory);
}

bool ChildProcess::Write(std::string_view Data) {
    return Impl->Started && Impl->Write(Data);
}

bool ChildProcess::WriteLine(std::string_view Line) {
    std::string Data(Line);
    Data.push_back('\n');
    return Write(Data);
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

std::optional<i32> ChildProcess::TryGetExitCode() {
    return Impl->Started ? Impl->ExitCode() : std::nullopt;
}

void ChildProcess::Terminate() {
    if (!Impl || !Impl->Started) {
        return;
    }
    Impl->Kill();
    Impl->Release();
}

core::Result<FinishedProcess> RunProcess(
    const ProcessLaunchOptions& Options,
    std::string_view WorkingDirectory,
    const std::stop_token& Stop,
    const std::function<void()>& WhileRunning
) {
    ChildProcess Process;
    if (core::Result<void> Started = Process.Start(Options, WorkingDirectory); !Started) {
        return core::Fail(std::move(Started).error());
    }
    Process.CloseInput();
    FinishedProcess Finished;
    const auto KeepLines = [&] {
        std::ranges::move(Process.TakeOutputLines(), std::back_inserter(Finished.OutputLines));
        std::ranges::move(Process.TakeErrorLines(), std::back_inserter(Finished.ErrorLines));
    };
    // Empty until the program has ended and all it wrote has arrived.
    while (!Process.TryGetExitCode().has_value()) {
        if (Stop.stop_requested()) {
            Process.Terminate();
            return core::Fail(core::ErrorCode::Cancelled, "stopped");
        }
        KeepLines();
        if (WhileRunning) {
            WhileRunning();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    KeepLines();
    Finished.ExitCode = Process.TryGetExitCode().value_or(-1);
    return Finished;
}

core::Result<void> RunToEnd(
    const ProcessLaunchOptions& Options,
    std::string_view WorkingDirectory,
    const std::stop_token& Stop,
    const std::function<void()>& WhileRunning
) {
    const core::Result<FinishedProcess> Finished = RunProcess(Options, WorkingDirectory, Stop, WhileRunning);
    if (!Finished) {
        return core::Fail(Finished.error());
    }
    if (Finished->ExitCode == 0) {
        return {};
    }
    const auto LastError =
        std::ranges::find_if(Finished->ErrorLines.rbegin(), Finished->ErrorLines.rend(), [](const std::string& Line) {
            return !Line.empty();
        });
    return core::Fail(
        core::ErrorCode::InvalidData,
        LastError == Finished->ErrorLines.rend() ? std::format("exit code {}", Finished->ExitCode) : *LastError
    );
}

}  // namespace plana::platform
