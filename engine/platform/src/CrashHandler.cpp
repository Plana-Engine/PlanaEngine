#include "plana/platform/CrashHandler.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <system_error>

#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
// After Windows.h, which they need.
#include <DbgHelp.h>
#include <crtdbg.h>

#include <array>
#include <csignal>
#include <vector>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <csignal>
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PLANA_CRASH_HANDLER_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PLANA_CRASH_HANDLER_SANITIZED 1
#endif
#endif

#if defined(PLANA_COVERAGE)
// gcov runtime: writes the coverage counters now. A crashing process never reaches the exit hook that normally does.
// NOLINTNEXTLINE(readability-identifier-naming,bugprone-reserved-identifier): name fixed by the gcov runtime.
extern "C" void __gcov_dump();
#endif

namespace plana::platform {

namespace {

// Process-wide crash state (AGENTS.md rule `no-singletons`: process-global infrastructure). Paths are prepared at
// install time so the handler builds as little as possible after the crash.
struct CrashHandlerGlobals {
    std::mutex Mutex;
    std::filesystem::path ReportDirectory;
    std::string ExecutableStem;
    bool Installed = false;
    std::atomic<bool> Handling{false};
};

CrashHandlerGlobals& GetGlobals() {
    static CrashHandlerGlobals Globals;
    return Globals;
}

// '<repo>/scratch/crashes' when the executable sits inside a source checkout, else '<exe dir>/crashes'.
std::filesystem::path DefaultReportDirectory(const std::filesystem::path& ExecutableDirectory) {
    std::error_code Error;
    for (std::filesystem::path Probe = ExecutableDirectory; !Probe.empty(); Probe = Probe.parent_path()) {
        if (std::filesystem::exists(Probe / "CMakeLists.txt", Error) &&
            std::filesystem::exists(Probe / "content", Error) && std::filesystem::exists(Probe / "engine", Error)) {
            return Probe / "scratch" / "crashes";
        }
        if (Probe.parent_path() == Probe) {
            break;
        }
    }
    return ExecutableDirectory / "crashes";
}

// '<ReportDirectory>/<executable>_<yyyymmdd_hhmmss>_<pid>' without extension; creates the folder.
std::filesystem::path MakeReportBasePath() {
    CrashHandlerGlobals& Globals = GetGlobals();
    std::filesystem::path Directory;
    std::string Stem;
    {
        std::scoped_lock Lock(Globals.Mutex);
        Directory = Globals.ReportDirectory;
        Stem = Globals.ExecutableStem;
    }
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    const auto Now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return Directory / std::format("{}_{:%Y%m%d_%H%M%S}_{}", Stem, Now, GetCurrentProcessIdentifier());
}

std::string DescribeCurrentException() {
    const std::exception_ptr Current = std::current_exception();
    if (!Current) {
        return "std::terminate called without an active exception";
    }
    try {
        std::rethrow_exception(Current);
    } catch (const std::exception& Exception) {
        return std::format("uncaught C++ exception: {}", Exception.what());
    } catch (...) {
        return "uncaught C++ exception of unknown type";
    }
}

std::string& PendingTerminateReason() {
    static std::string Reason;
    return Reason;
}

[[noreturn]] void OnTerminate() {
    PendingTerminateReason() = DescribeCurrentException();
    std::abort();
}

#if defined(_WIN32)

void WriteTextFile(const std::filesystem::path& Path, const std::string& Text) {
    std::FILE* File = nullptr;
    if (_wfopen_s(&File, Path.c_str(), L"wb") == 0 && File != nullptr) {
        std::fwrite(Text.data(), 1, Text.size(), File);
        std::fclose(File);
    }
}

void PrintToStandardError(const std::string& Text) {
    std::fwrite(Text.data(), 1, Text.size(), stderr);
    std::fflush(stderr);
}

std::mutex& GetSymbolMutex() {
    static std::mutex Mutex;
    return Mutex;
}

// DbgHelp is single-threaded; callers hold GetSymbolMutex.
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

// Frames of the thread that raised the exception, walked from its saved registers.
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

bool WriteMinidumpFile(const std::filesystem::path& Path, EXCEPTION_POINTERS* Exception, std::string& OutError) {
    HANDLE File = CreateFileW(Path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        OutError = std::format("cannot create '{}' (error {})", PathToUtf8(Path), GetLastError());
        return false;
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
        OutError = std::format("MiniDumpWriteDump failed (error 0x{:x})", WriteError);
        return false;
    }
    return true;
}

// SEH code of every `throw` in MSVC-built code ("msc" in ASCII); one nobody catches reaches OnUnhandledException.
constexpr DWORD MsvcCppExceptionCode = 0xE06D7363;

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
        case MsvcCppExceptionCode:
            return "uncaught C++ exception (thrown at the top frame below)";
        default:
            return std::format("exception 0x{:08x}", static_cast<u32>(Record.ExceptionCode));
    }
}

// Prints and stores the report; Exception is null for abort and invalid-parameter crashes.
void ReportCrash(const std::string& Reason, const std::vector<DWORD64>& Frames, EXCEPTION_POINTERS* Exception) {
    const std::filesystem::path BasePath = MakeReportBasePath();
    std::filesystem::path DumpPath = BasePath;
    DumpPath += ".dmp";
    std::string DumpError;
    const bool DumpWritten = WriteMinidumpFile(DumpPath, Exception, DumpError);

    std::string Report = std::format("[FATAL][Crash] {}\n[FATAL][Crash] callstack:\n{}", Reason, FormatFrames(Frames));
    if (DumpWritten) {
        Report += std::format("[FATAL][Crash] minidump: {}\n", PathToUtf8(DumpPath));
    } else {
        Report += std::format("[FATAL][Crash] minidump not written: {}\n", DumpError);
    }
    std::filesystem::path TextPath = BasePath;
    TextPath += ".txt";
    Report += std::format("[FATAL][Crash] report: {}\n", PathToUtf8(TextPath));
    PrintToStandardError(Report);
    WriteTextFile(TextPath, Report);
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* Exception) {
    if (GetGlobals().Handling.exchange(true)) {
        TerminateProcess(GetCurrentProcess(), 3);
    }
    ReportCrash(DescribeException(*Exception->ExceptionRecord), WalkStack(*Exception->ContextRecord), Exception);
    return EXCEPTION_EXECUTE_HANDLER;
}

void OnAbortSignal(i32 /*Signal*/) {
    if (GetGlobals().Handling.exchange(true)) {
        TerminateProcess(GetCurrentProcess(), 3);
    }
    const std::string& Pending = PendingTerminateReason();
    const std::string Reason = Pending.empty() ? std::string("abort() called") : Pending;
    // Skip this handler and the CRT's raise/abort frames.
    ReportCrash(Reason, CaptureFrames(1), nullptr);
    // The CRT ends the process with exit code 3 when this returns.
}

void OnInvalidParameter(
    const wchar_t* /*Expression*/,
    const wchar_t* /*Function*/,
    const wchar_t* /*File*/,
    u32 /*Line*/,
    uintptr_t /*Reserved*/
) {
    if (GetGlobals().Handling.exchange(true)) {
        TerminateProcess(GetCurrentProcess(), 3);
    }
    ReportCrash("invalid parameter passed to a C runtime function", CaptureFrames(1), nullptr);
    TerminateProcess(GetCurrentProcess(), 3);
}

void InstallOsHandlers() {
    // The stack overflow handler needs stack left to run on.
    ULONG StackGuaranteeBytes = 64 * 1024;
    SetThreadStackGuarantee(&StackGuaranteeBytes);
    SetUnhandledExceptionFilter(OnUnhandledException);
    std::signal(SIGABRT, OnAbortSignal);
    _set_invalid_parameter_handler(OnInvalidParameter);
    // No "abort() has been called" or Windows Error Reporting dialog: nobody may be at the machine to close it.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#if defined(_DEBUG)
    if (IsDebuggerPresent() == FALSE) {
        // Debug CRT/STL assertion dialogs ("Debug Assertion Failed") go to stderr instead and then crash here.
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    }
#endif
}

#else  // POSIX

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

void WriteAll(i32 FileDescriptor, const std::string& Text) {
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

// Best effort: the process is already broken, so this formats with the heap and hopes it still works.
void OnFatalSignal(i32 Signal) {
    if (!GetGlobals().Handling.exchange(true)) {
        const std::string& Pending = PendingTerminateReason();
        const std::string Reason =
            (Signal == SIGABRT && !Pending.empty()) ? Pending + " (SIGABRT)" : std::string(DescribeSignal(Signal));
        const std::filesystem::path BasePath = MakeReportBasePath();
        std::filesystem::path TextPath = BasePath;
        TextPath += ".txt";
        const std::string Header = std::format("[FATAL][Crash] {}\n[FATAL][Crash] callstack:\n", Reason);
        const std::string Footer = std::format(
            "[FATAL][Crash] report: {}\n[FATAL][Crash] frames are module(+offset); "
            "`addr2line -f -C -e <module> <offset>` gives function and line\n",
            TextPath.string()
        );
        for (const i32 FileDescriptor : {STDERR_FILENO, open(TextPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644)}) {
            if (FileDescriptor < 0) {
                continue;
            }
            WriteAll(FileDescriptor, Header);
            // Skip this handler and the kernel's signal trampoline.
            WriteCallstack(FileDescriptor, 2);
            WriteAll(FileDescriptor, Footer);
            if (FileDescriptor != STDERR_FILENO) {
                close(FileDescriptor);
            }
        }
#if defined(PLANA_COVERAGE)
        __gcov_dump();
#endif
    }
    // SA_RESETHAND restored the default action: raising again ends the process the usual way (core dump if enabled).
    std::signal(Signal, SIG_DFL);
    std::raise(Signal);
}

void InstallOsHandlers() {
    // An alternate stack lets the handler run after a stack overflow.
    static std::array<char, 65536> AlternateStack{};
    stack_t Stack{};
    Stack.ss_sp = AlternateStack.data();
    Stack.ss_size = AlternateStack.size();
    sigaltstack(&Stack, nullptr);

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

bool IsCrashHandlerAvailable() noexcept {
#if defined(PLANA_CRASH_HANDLER_SANITIZED)
    return false;
#else
    return true;
#endif
}

void InstallCrashHandler(const CrashHandlerConfig& Config) {
    const std::filesystem::path ExecutablePath = Utf8ToPath(GetCurrentExecutablePath());
    CrashHandlerGlobals& Globals = GetGlobals();
    {
        std::scoped_lock Lock(Globals.Mutex);
        Globals.ReportDirectory = Config.ReportDirectory.empty() ? DefaultReportDirectory(ExecutablePath.parent_path())
                                                                 : Utf8ToPath(Config.ReportDirectory);
        Globals.ExecutableStem = PathToUtf8(ExecutablePath.stem());
        if (Globals.ExecutableStem.empty()) {
            Globals.ExecutableStem = "plana";
        }
        if (Globals.Installed || !IsCrashHandlerAvailable()) {
            return;
        }
        Globals.Installed = true;
    }
    std::set_terminate(OnTerminate);
    InstallOsHandlers();
}

std::string GetCrashReportDirectory() {
    CrashHandlerGlobals& Globals = GetGlobals();
    std::scoped_lock Lock(Globals.Mutex);
    return Globals.Installed ? PathToUtf8(Globals.ReportDirectory) : std::string();
}

std::string CaptureCallstack(std::uint32_t SkipFrames) {
#if defined(_WIN32)
    // Skip this function too.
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

core::Result<void> WriteMinidump(std::string_view Path) {
#if defined(_WIN32)
    std::string Error;
    if (!WriteMinidumpFile(Utf8ToPath(Path), nullptr, Error)) {
        return core::Fail(core::ErrorCode::IoFailed, std::move(Error));
    }
    return {};
#else
    (void)Path;
    return core::Fail(
        core::ErrorCode::Unsupported,
        "minidumps are Windows-only; Linux writes a core dump when `ulimit -c` allows it"
    );
#endif
}

}  // namespace plana::platform
