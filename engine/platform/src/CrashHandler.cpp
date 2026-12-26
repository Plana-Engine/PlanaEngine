#include "plana/platform/CrashHandler.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "plana/core/Result.h"
#include "plana/core/Thread.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
// clang-format off
#include <Windows.h>
// clang-format on

#include <DbgHelp.h>
#include <WtsApi32.h>
#include <crtdbg.h>

#include <csignal>
#include <vector>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <unistd.h>

#include <csignal>
#include <vector>

#include "ProcessSpawn.h"
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PLANA_CRASH_HANDLER_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PLANA_CRASH_HANDLER_SANITIZED 1
#endif
#endif

#if defined(PLANA_COVERAGE)
// NOLINTNEXTLINE(readability-identifier-naming,bugprone-reserved-identifier): name fixed by the gcov runtime.
extern "C" void __gcov_dump();
#endif

namespace plana::platform {

namespace {

// A crashed thread may hold the heap lock or have broken the heap, so what the report needs is ready before the crash,
// and reading it takes no lock.
template <typename ValueType>
class CrashValue {
public:
    void Set(ValueType Value) {
        const std::scoped_lock Lock(Mutex);
        const usize Next = 1u - Current.load(std::memory_order_relaxed);
        Values[Next] = std::move(Value);
        Current.store(Next, std::memory_order_release);
    }

    [[nodiscard]] const ValueType& Get() const noexcept {
        return Values[Current.load(std::memory_order_acquire)];
    }

private:
    std::mutex Mutex;
    std::array<ValueType, 2> Values;
    std::atomic<usize> Current{0};
};

// Text put together without the heap; what does not fit is cut off.
class CrashText {
public:
    template <typename... Args>
    void Append(std::format_string<Args...> Format, Args&&... FormatArgs) {
        const auto Left = static_cast<std::ptrdiff_t>(Characters.size() - 1u - Length);
        char* const End = Characters.data() + Length;
        Length += static_cast<usize>(std::format_to_n(End, Left, Format, std::forward<Args>(FormatArgs)...).out - End);
    }

    [[nodiscard]] std::string_view View() const noexcept {
        return {Characters.data(), Length};
    }

    [[nodiscard]] const char* GetZeroTerminated() const noexcept {
        return Characters.data();
    }

private:
    std::array<char, 4096> Characters{};
    usize Length = 0;
};

#if defined(_WIN32)
using PreparedRelaunch = std::optional<ProcessLaunchOptions>;
#else
struct PreparedRelaunch {
    std::vector<std::string> Arguments;
    std::vector<char*> Argv;
};
#endif

struct CrashHandlerGlobals {
    std::mutex Mutex;
    std::filesystem::path ReportDirectory;
    bool Installed = false;
    CrashValue<std::string> ReportPathStart;
    CrashValue<std::string> Note;
    CrashValue<PreparedRelaunch> Relaunch;
    CrashValue<std::string> Notice;
    std::atomic<const char*> TerminateReason{nullptr};
    std::atomic<bool> Handling{false};
};

CrashHandlerGlobals& GetGlobals() {
    static CrashHandlerGlobals Globals;
    return Globals;
}

CrashText MakeReportBasePath() {
    const auto Now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto Day = std::chrono::floor<std::chrono::days>(Now);
    const std::chrono::year_month_day Date(Day);
    const std::chrono::hh_mm_ss Time(Now - Day);
    CrashText Path;
    Path.Append(
        "{}_{:04}{:02}{:02}_{:02}{:02}{:02}_{}",
        GetGlobals().ReportPathStart.Get(),
        static_cast<i32>(Date.year()),
        static_cast<u32>(Date.month()),
        static_cast<u32>(Date.day()),
        Time.hours().count(),
        Time.minutes().count(),
        Time.seconds().count(),
        GetCurrentProcessIdentifier()
    );
    return Path;
}

CrashText DescribeCrash(std::string_view Reason) {
    CrashText Text;
    Text.Append("[FATAL][Crash] {}\n", Reason);
    if (const std::string& Note = GetGlobals().Note.Get(); !Note.empty()) {
        Text.Append("[FATAL][Crash] {}\n", Note);
    }
    Text.Append("[FATAL][Crash] callstack:\n");
    return Text;
}

[[noreturn]] void OnTerminate() {
    GetGlobals().TerminateReason.store(
        std::current_exception() ? "uncaught C++ exception" : "std::terminate called without an active exception"
    );
    std::abort();
}

#if defined(_WIN32)

void PrintToStandardError(const std::string& Text) {
    std::fwrite(Text.data(), 1, Text.size(), stderr);
    std::fflush(stderr);
}

void WriteTextFile(const std::filesystem::path& Path, const std::string& Text) {
    std::FILE* File = nullptr;
    if (_wfopen_s(&File, Path.c_str(), L"wb") == 0 && File != nullptr) {
        std::fwrite(Text.data(), 1, Text.size(), File);
        std::fclose(File);
    }
}

std::mutex& GetSymbolMutex() {
    static std::mutex Mutex;
    return Mutex;
}

bool EnsureSymbolsLoadedLocked() {
    static const bool Loaded = [] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
        return SymInitialize(GetCurrentProcess(), nullptr, TRUE) != FALSE;
    }();
    return Loaded;
}

std::string DescribeFrameLocked(DWORD64 Address) {
    HANDLE Process = GetCurrentProcess();
    std::string ModuleName = "?";
    IMAGEHLP_MODULE64 Module{};
    Module.SizeOfStruct = sizeof(Module);
    if (SymGetModuleInfo64(Process, Address, &Module) != FALSE) {
        ModuleName = Module.ModuleName;
    }

    std::array<char, sizeof(SYMBOL_INFO) + MAX_SYM_NAME> SymbolStorage{};
    auto* Symbol = reinterpret_cast<SYMBOL_INFO*>(SymbolStorage.data());
    Symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    Symbol->MaxNameLen = MAX_SYM_NAME;
    DWORD64 SymbolDisplacement = 0;
    if (SymFromAddr(Process, Address, &SymbolDisplacement, Symbol) == FALSE) {
        return std::format("{}+0x{:x}", ModuleName, Address - Module.BaseOfImage);
    }
    std::string Text = std::format("{}!{}", ModuleName, Symbol->Name);
    IMAGEHLP_LINE64 Line{};
    Line.SizeOfStruct = sizeof(Line);
    DWORD LineDisplacement = 0;
    if (SymGetLineFromAddr64(Process, Address, &LineDisplacement, &Line) != FALSE) {
        Text += std::format(" ({}:{})", Line.FileName, Line.LineNumber);
    }
    return Text;
}

std::string FormatFrames(const std::vector<DWORD64>& Frames) {
    std::scoped_lock Lock(GetSymbolMutex());
    if (!EnsureSymbolsLoadedLocked()) {
        return "  <DbgHelp SymInitialize failed>\n";
    }
    std::string Text;
    for (std::size_t Index = 0; Index < Frames.size(); ++Index) {
        Text += std::format("  #{:<2} {}\n", Index, DescribeFrameLocked(Frames[Index]));
    }
    return Text;
}

std::vector<DWORD64> WalkStack(const CONTEXT& FaultContext) {
    CONTEXT Context = FaultContext;
    STACKFRAME64 Frame{};
#if defined(_M_ARM64)
    constexpr DWORD MachineType = IMAGE_FILE_MACHINE_ARM64;
    Frame.AddrPC.Offset = Context.Pc;
    Frame.AddrFrame.Offset = Context.Fp;
    Frame.AddrStack.Offset = Context.Sp;
#else
    constexpr DWORD MachineType = IMAGE_FILE_MACHINE_AMD64;
    Frame.AddrPC.Offset = Context.Rip;
    Frame.AddrFrame.Offset = Context.Rbp;
    Frame.AddrStack.Offset = Context.Rsp;
#endif
    Frame.AddrPC.Mode = AddrModeFlat;
    Frame.AddrFrame.Mode = AddrModeFlat;
    Frame.AddrStack.Mode = AddrModeFlat;

    std::vector<DWORD64> Frames;
    std::scoped_lock Lock(GetSymbolMutex());
    if (!EnsureSymbolsLoadedLocked()) {
        return Frames;
    }
    constexpr std::size_t MaxFrames = 64;
    while (Frames.size() < MaxFrames &&
           StackWalk64(
               MachineType,
               GetCurrentProcess(),
               GetCurrentThread(),
               &Frame,
               &Context,
               nullptr,
               SymFunctionTableAccess64,
               SymGetModuleBase64,
               nullptr
           ) != FALSE &&
           Frame.AddrPC.Offset != 0) {
        Frames.push_back(Frame.AddrPC.Offset);
    }
    return Frames;
}

std::vector<DWORD64> CaptureFrames(std::uint32_t SkipFrames) {
    std::array<void*, 62> Addresses{};
    const USHORT Count =
        RtlCaptureStackBackTrace(SkipFrames, static_cast<DWORD>(Addresses.size()), Addresses.data(), nullptr);
    std::vector<DWORD64> Frames;
    Frames.reserve(Count);
    for (USHORT Index = 0; Index < Count; ++Index) {
        Frames.push_back(reinterpret_cast<DWORD64>(Addresses[Index]));
    }
    return Frames;
}

core::Result<void> WriteMinidumpFile(const wchar_t* Path, EXCEPTION_POINTERS* Exception) {
    HANDLE File = CreateFileW(Path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("the file cannot be created (error {})", GetLastError())
        );
    }
    MINIDUMP_EXCEPTION_INFORMATION ExceptionInformation{};
    ExceptionInformation.ThreadId = GetCurrentThreadId();
    ExceptionInformation.ExceptionPointers = Exception;
    ExceptionInformation.ClientPointers = FALSE;
    const auto DumpType = static_cast<MINIDUMP_TYPE>(
        MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules
    );
    BOOL Written = FALSE;
    {
        std::scoped_lock Lock(GetSymbolMutex());
        Written = MiniDumpWriteDump(
            GetCurrentProcess(),
            GetCurrentProcessId(),
            File,
            DumpType,
            Exception != nullptr ? &ExceptionInformation : nullptr,
            nullptr,
            nullptr
        );
    }
    const DWORD WriteError = GetLastError();
    CloseHandle(File);
    if (Written == FALSE) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("MiniDumpWriteDump failed (error 0x{:x})", WriteError)
        );
    }
    return {};
}

constexpr DWORD MsvcCppExceptionCode = 0xE06D7363;
// STATUS_HEAP_CORRUPTION of ntstatus.h, which cannot be included next to Windows.h.
constexpr DWORD HeapCorruptionCode = 0xC0000374;

std::string DescribeException(const EXCEPTION_RECORD& Record) {
    switch (Record.ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR: {
            const char* Operation = "read";
            if (Record.NumberParameters >= 2) {
                if (Record.ExceptionInformation[0] == 1U) {
                    Operation = "write";
                } else if (Record.ExceptionInformation[0] == 8U) {
                    Operation = "execute";
                }
                return std::format(
                    "access violation ({} of address 0x{:x})",
                    Operation,
                    Record.ExceptionInformation[1]
                );
            }
            return "access violation";
        }
        case EXCEPTION_BREAKPOINT:
            return "breakpoint (failed PLANA_ASSERT/PLANA_VERIFY or __debugbreak)";
        case EXCEPTION_STACK_OVERFLOW:
            return "stack overflow";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            return "integer divide by zero";
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            return "illegal instruction";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            return "array bounds exceeded";
        case EXCEPTION_PRIV_INSTRUCTION:
            return "privileged instruction";
        case HeapCorruptionCode:
            return "heap corruption";
        case MsvcCppExceptionCode:
            return "uncaught C++ exception (thrown at the top frame below)";
        default:
            return std::format("exception 0x{:08x}", static_cast<u32>(Record.ExceptionCode));
    }
}

[[nodiscard]] bool RelaunchAfterCrash() {
    const PreparedRelaunch& Relaunch = GetGlobals().Relaunch.Get();
    if (!Relaunch.has_value()) {
        return false;
    }
    const core::Result<void> Started = LaunchProcess(*Relaunch);
    if (!Started) {
        PrintToStandardError(std::format("[FATAL][Crash] not started again: {}\n", Started.error().Message));
    }
    return Started.has_value();
}

// Windows shows the box for the process, which ends without waiting for an answer.
void ShowCrashNotice(std::string_view ReportPath) {
    const std::string& Notice = GetGlobals().Notice.Get();
    if (Notice.empty()) {
        return;
    }
    std::wstring Title = L"Plana Engine";
    std::wstring Text = Utf8ToPath(std::format("{}\n\n{}", Notice, ReportPath)).wstring();
    DWORD Answer = 0;
    WTSSendMessageW(
        WTS_CURRENT_SERVER_HANDLE,
        WTS_CURRENT_SESSION,
        Title.data(),
        static_cast<DWORD>(Title.size() * sizeof(wchar_t)),
        Text.data(),
        static_cast<DWORD>(Text.size() * sizeof(wchar_t)),
        MB_OK | MB_ICONERROR,
        0,
        &Answer,
        FALSE
    );
}

// The minidump comes first: the steps after it use the heap, which may be broken.
void ReportCrash(std::string_view AbortReason, EXCEPTION_POINTERS* Exception) {
    const CrashText BasePath = MakeReportBasePath();
    CrashText DumpPath = BasePath;
    DumpPath.Append(".dmp");
    std::array<wchar_t, 4096> WideDumpPath{};
    MultiByteToWideChar(
        CP_UTF8,
        0,
        DumpPath.GetZeroTerminated(),
        -1,
        WideDumpPath.data(),
        static_cast<i32>(WideDumpPath.size())
    );
    const core::Result<void> DumpWritten = WriteMinidumpFile(WideDumpPath.data(), Exception);

    const std::string Reason =
        Exception != nullptr ? DescribeException(*Exception->ExceptionRecord) : std::string(AbortReason);
    const std::vector<DWORD64> Frames = Exception != nullptr ? WalkStack(*Exception->ContextRecord) : CaptureFrames(2);
    std::string Report = std::string(DescribeCrash(Reason).View()) + FormatFrames(Frames);
    if (DumpWritten) {
        Report += std::format("[FATAL][Crash] minidump: {}\n", DumpPath.View());
    } else {
        Report += std::format("[FATAL][Crash] minidump not written: {}\n", DumpWritten.error().Message);
    }
    CrashText TextPath = BasePath;
    TextPath.Append(".txt");
    Report += std::format("[FATAL][Crash] report: {}\n", TextPath.View());
    PrintToStandardError(Report);
    WriteTextFile(Utf8ToPath(TextPath.View()), Report);
    if (IsDebuggerPresent() == FALSE && !RelaunchAfterCrash()) {
        ShowCrashNotice(TextPath.View());
    }
}

void ReportFirstCrash(std::string_view AbortReason, EXCEPTION_POINTERS* Exception) {
    if (GetGlobals().Handling.exchange(true)) {
        TerminateProcess(GetCurrentProcess(), 3);
    }
    ReportCrash(AbortReason, Exception);
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* Exception) {
    ReportFirstCrash({}, Exception);
    return EXCEPTION_EXECUTE_HANDLER;
}

// Windows ends a process with a broken heap without asking the unhandled exception filter.
LONG CALLBACK OnHeapCorruption(EXCEPTION_POINTERS* Exception) {
    if (Exception->ExceptionRecord->ExceptionCode != HeapCorruptionCode) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    ReportFirstCrash({}, Exception);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

void OnAbortSignal(i32) {
    const char* const TerminateReason = GetGlobals().TerminateReason.load();
    ReportFirstCrash(TerminateReason != nullptr ? TerminateReason : "abort() called", nullptr);
}

void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, u32, uintptr_t) {
    ReportFirstCrash("invalid parameter passed to a C runtime function", nullptr);
    TerminateProcess(GetCurrentProcess(), 3);
}

void InstallOsHandlers() {
    SetUnhandledExceptionFilter(OnUnhandledException);
    AddVectoredExceptionHandler(1, OnHeapCorruption);
    std::signal(SIGABRT, OnAbortSignal);
    _set_invalid_parameter_handler(OnInvalidParameter);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#if defined(_DEBUG)
    if (IsDebuggerPresent() == FALSE) {
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    }
#endif
}

#else

constexpr std::array<i32, 5> HandledSignals = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

const char* DescribeSignal(i32 Signal) {
    switch (Signal) {
        case SIGSEGV:
            return "segmentation fault (SIGSEGV)";
        case SIGBUS:
            return "bus error (SIGBUS)";
        case SIGFPE:
            return "arithmetic error (SIGFPE)";
        case SIGILL:
            return "illegal instruction (SIGILL, also a failed PLANA_ASSERT/PLANA_VERIFY)";
        case SIGABRT:
            return "abort (SIGABRT)";
        default:
            return "fatal signal";
    }
}

void WriteAll(i32 FileDescriptor, std::string_view Text) {
    std::size_t Offset = 0;
    while (Offset < Text.size()) {
        const ssize_t Written = write(FileDescriptor, Text.data() + Offset, Text.size() - Offset);
        if (Written <= 0) {
            return;
        }
        Offset += static_cast<std::size_t>(Written);
    }
}

void WriteCallstack(i32 FileDescriptor, i32 SkipFrames) {
    std::array<void*, 64> Frames{};
    const i32 Count = backtrace(Frames.data(), static_cast<i32>(Frames.size()));
    const i32 Skip = SkipFrames < Count ? SkipFrames : Count;
    backtrace_symbols_fd(Frames.data() + Skip, Count - Skip, FileDescriptor);
}

void RelaunchAfterCrash() {
    const std::vector<char*>& Argv = GetGlobals().Relaunch.Get().Argv;
    if (Argv.empty()) {
        return;
    }
    pid_t Child = 0;
    if (const i32 Error = posix_spawn(&Child, Argv.front(), nullptr, nullptr, Argv.data(), environ); Error != 0) {
        CrashText Text;
        Text.Append("[FATAL][Crash] not started again: posix_spawn error {}\n", Error);
        WriteAll(STDERR_FILENO, Text.View());
    }
}

// Nothing in here may use the heap.
void OnFatalSignal(i32 Signal) {
    if (!GetGlobals().Handling.exchange(true)) {
        const char* const TerminateReason = GetGlobals().TerminateReason.load();
        const CrashText Header =
            DescribeCrash(Signal == SIGABRT && TerminateReason != nullptr ? TerminateReason : DescribeSignal(Signal));
        CrashText Path = MakeReportBasePath();
        Path.Append(".txt");
        CrashText Footer;
        Footer.Append(
            "[FATAL][Crash] report: {}\n[FATAL][Crash] frames are module(+offset); "
            "`addr2line -f -C -e <module> <offset>` gives function and line\n",
            Path.View()
        );
        const i32 ReportFile = open(Path.GetZeroTerminated(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        for (const i32 FileDescriptor : {STDERR_FILENO, ReportFile}) {
            if (FileDescriptor < 0) {
                continue;
            }
            WriteAll(FileDescriptor, Header.View());
            WriteCallstack(FileDescriptor, 2);
            WriteAll(FileDescriptor, Footer.View());
        }
        if (ReportFile >= 0) {
            close(ReportFile);
        }
        // A started process keeps the signal mask, and this handler blocks the signal it handles.
        sigset_t NoSignals;
        sigemptyset(&NoSignals);
        pthread_sigmask(SIG_SETMASK, &NoSignals, nullptr);
        RelaunchAfterCrash();
#if defined(PLANA_COVERAGE)
        // It uses the heap, which malloc keeps locked when it aborts.
        if (Signal != SIGABRT || TerminateReason != nullptr) {
            __gcov_dump();
        }
#endif
    }
    std::signal(Signal, SIG_DFL);
    std::raise(Signal);
}

void InstallOsHandlers() {
    // The first call loads a library, which uses the heap.
    std::array<void*, 1> Frame{};
    backtrace(Frame.data(), static_cast<i32>(Frame.size()));

    struct sigaction Action{};
    Action.sa_handler = OnFatalSignal;
    Action.sa_flags = static_cast<i32>(SA_ONSTACK | SA_RESETHAND);
    sigemptyset(&Action.sa_mask);
    for (const i32 Signal : HandledSignals) {
        sigaction(Signal, &Action, nullptr);
    }
}

#endif

}  // namespace

std::string DefaultCrashReportDirectory(std::string_view ExecutableDirectory, std::string_view AppFolderName) {
    const std::filesystem::path Executable = Utf8ToPath(ExecutableDirectory);
    std::error_code Error;
    for (std::filesystem::path Probe = Executable; !Probe.empty(); Probe = Probe.parent_path()) {
        if (std::filesystem::exists(Probe / "CMakeLists.txt", Error) &&
            std::filesystem::exists(Probe / "content", Error) && std::filesystem::exists(Probe / "engine", Error)) {
            return PathToUtf8(Probe / "scratch" / "crashes");
        }
        if (Probe.parent_path() == Probe) {
            break;
        }
    }
    const std::filesystem::path UserData = Utf8ToPath(VirtualFileSystem::GetUserDataDirectory(AppFolderName));
    return PathToUtf8((UserData.empty() ? Executable : UserData) / "crashes");
}

bool IsCrashHandlerAvailable() noexcept {
#if defined(PLANA_CRASH_HANDLER_SANITIZED)
    return false;
#else
    return true;
#endif
}

void InstallCrashHandler(const CrashHandlerConfig& Config) {
    const std::filesystem::path ExecutablePath = Utf8ToPath(GetCurrentExecutablePath());
    const std::filesystem::path Directory = Utf8ToPath(
        Config.ReportDirectory.empty()
            ? DefaultCrashReportDirectory(PathToUtf8(ExecutablePath.parent_path()), Config.AppFolderName)
            : Config.ReportDirectory
    );
    CrashHandlerGlobals& Globals = GetGlobals();
    {
        const std::scoped_lock Lock(Globals.Mutex);
        Globals.ReportDirectory = Directory;
        const std::filesystem::path Stem = ExecutablePath.stem();
        Globals.ReportPathStart.Set(PathToUtf8(Directory / (Stem.empty() ? std::filesystem::path("plana") : Stem)));
        if (!IsCrashHandlerAvailable()) {
            return;
        }
        std::error_code Error;
        std::filesystem::create_directories(Directory, Error);
        if (std::exchange(Globals.Installed, true)) {
            return;
        }
    }
    static const core::ThreadCrashStack InstallingThreadStack;
    std::set_terminate(OnTerminate);
    InstallOsHandlers();
}

std::string GetCrashReportDirectory() {
    CrashHandlerGlobals& Globals = GetGlobals();
    std::scoped_lock Lock(Globals.Mutex);
    return Globals.Installed ? PathToUtf8(Globals.ReportDirectory) : std::string();
}

void SetCrashReportNote(std::string Note) {
    GetGlobals().Note.Set(std::move(Note));
}

void SetCrashNotice(std::string Text) {
    GetGlobals().Notice.Set(std::move(Text));
}

void SetCrashRelaunch(std::optional<ProcessLaunchOptions> Options) {
#if defined(_WIN32)
    GetGlobals().Relaunch.Set(std::move(Options));
#else
    PreparedRelaunch Relaunch;
    if (Options.has_value()) {
        Relaunch.Argv = BuildSpawnArgv(*Options, Relaunch.Arguments);
    }
    GetGlobals().Relaunch.Set(std::move(Relaunch));
#endif
}

std::string FindCrashReport(std::uint32_t ProcessIdentifier) {
    const std::string Directory = GetCrashReportDirectory();
    if (Directory.empty()) {
        return {};
    }
    const std::string Ending = std::format("_{}.txt", ProcessIdentifier);
    std::filesystem::path Newest;
    std::error_code Error;
    for (const std::filesystem::directory_entry& Entry :
         std::filesystem::directory_iterator(Utf8ToPath(Directory), Error)) {
        // The name holds the time, so a later report of a reused process number sorts last.
        if (PathToUtf8(Entry.path().filename()).ends_with(Ending) && Entry.path() > Newest) {
            Newest = Entry.path();
        }
    }
    return PathToUtf8(Newest);
}

std::string CaptureCallstack(std::uint32_t SkipFrames) {
#if defined(_WIN32)
    return FormatFrames(CaptureFrames(SkipFrames + 1));
#else
    std::array<void*, 64> Frames{};
    const i32 Count = backtrace(Frames.data(), static_cast<i32>(Frames.size()));
    const i32 WantedSkip = static_cast<i32>(SkipFrames) + 1;
    const i32 Skip = WantedSkip < Count ? WantedSkip : Count;
    char** Symbols = backtrace_symbols(Frames.data() + Skip, Count - Skip);
    if (Symbols == nullptr) {
        return {};
    }
    std::string Text;
    for (i32 Index = 0; Index < Count - Skip; ++Index) {
        Text += std::format("  #{:<2} {}\n", Index, Symbols[Index]);
    }
    std::free(static_cast<void*>(Symbols));
    return Text;
#endif
}

core::Result<void> WriteMinidump([[maybe_unused]] std::string_view Path) {
#if defined(_WIN32)
    return WriteMinidumpFile(Utf8ToPath(Path).c_str(), nullptr);
#else
    return core::Fail(
        core::ErrorCode::Unsupported,
        "minidumps are Windows-only; Linux writes a core dump when `ulimit -c` allows it"
    );
#endif
}

}  // namespace plana::platform
