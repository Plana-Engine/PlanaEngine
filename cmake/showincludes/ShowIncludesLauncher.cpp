// MSVC compiler launcher that makes Ninja's header dependency tracking independent of the console code page.
//
// Ninja (`deps = msvc`) records header dependencies by byte-matching each `cl /showIncludes` line against
// `msvc_deps_prefix`. On a localized Visual Studio (for example Korean) the prefix is not ASCII:
// CMake writes it in the console code page of the configure run, while cl prints it in the console code page
// of the build run. When those differ (for example configure in a UTF-8 console, build in a CP949 console),
// nothing matches and Ninja silently records zero dependencies, so later header edits never rebuild the
// object. This launcher sits between Ninja and cl: it rewrites the localized prefix (in whichever code page
// cl used) to the ASCII "Note: including file: ", transcodes the included path to UTF-8 (the encoding of
// build.ninja), and passes every other line through unchanged. cmake/ShowIncludesLauncher.cmake then sets
// the ASCII prefix for Ninja, so the dependency log is correct regardless of the console code page.
//
// Usage: ShowIncludesLauncher.exe <compiler> <compiler arguments...>
// The localized prefix (UTF-8) is read from ShowIncludesPrefix.txt next to this executable.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
constexpr char AsciiPrefix[] = "Note: including file: ";
constexpr DWORD ReadChunkBytes = 64 * 1024;

std::wstring Widen(const std::string& Text, UINT CodePage) {
    if (Text.empty()) {
        return {};
    }
    const int Length = MultiByteToWideChar(CodePage, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
    if (Length <= 0) {
        return {};
    }
    std::wstring Result(static_cast<size_t>(Length), L'\0');
    MultiByteToWideChar(CodePage, 0, Text.data(), static_cast<int>(Text.size()), Result.data(), Length);
    return Result;
}

std::string Narrow(const std::wstring& Text, UINT CodePage) {
    if (Text.empty()) {
        return {};
    }
    const int Length =
        WideCharToMultiByte(CodePage, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0, nullptr, nullptr);
    if (Length <= 0) {
        return {};
    }
    std::string Result(static_cast<size_t>(Length), '\0');
    WideCharToMultiByte(
        CodePage,
        0,
        Text.data(),
        static_cast<int>(Text.size()),
        Result.data(),
        Length,
        nullptr,
        nullptr
    );
    return Result;
}

std::wstring ReadLocalizedPrefix() {
    std::wstring Path(MAX_PATH, L'\0');
    DWORD Length = 0;
    while (true) {
        Length = GetModuleFileNameW(nullptr, Path.data(), static_cast<DWORD>(Path.size()));
        if (Length == 0) {
            return {};
        }
        if (Length < Path.size()) {
            break;
        }
        Path.resize(Path.size() * 2);
    }
    Path.resize(Length);
    const size_t Slash = Path.find_last_of(L"\\/");
    Path = (Slash == std::wstring::npos ? std::wstring() : Path.substr(0, Slash + 1)) + L"ShowIncludesPrefix.txt";

    HANDLE File = CreateFileW(
        Path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (File == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string Utf8;
    char Buffer[512];
    DWORD Read = 0;
    while (ReadFile(File, Buffer, sizeof(Buffer), &Read, nullptr) && Read > 0) {
        Utf8.append(Buffer, Read);
    }
    CloseHandle(File);
    if (Utf8.size() >= 3 && Utf8.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        Utf8.erase(0, 3);
    }
    return Widen(Utf8, CP_UTF8);
}

struct PrefixEncoding {
    std::string Bytes;
    UINT CodePage = 0;
};

// cl encodes its messages in the console output code page; also accept the other code pages it can fall back
// to (no console, redirected output) so the rewrite works in every launch environment.
std::vector<PrefixEncoding> EncodePrefix(const std::wstring& Prefix) {
    std::vector<PrefixEncoding> Encodings;
    if (Prefix.empty()) {
        return Encodings;
    }
    const UINT CodePages[] = {GetConsoleOutputCP(), CP_UTF8, GetOEMCP(), GetACP()};
    for (const UINT CodePage : CodePages) {
        if (CodePage == 0) {
            continue;
        }
        std::string Bytes = Narrow(Prefix, CodePage);
        if (Bytes.empty()) {
            continue;
        }
        bool Duplicate = false;
        for (const PrefixEncoding& Existing : Encodings) {
            Duplicate = Duplicate || Existing.Bytes == Bytes;
        }
        if (!Duplicate) {
            Encodings.push_back({std::move(Bytes), CodePage});
        }
    }
    return Encodings;
}

std::string RewriteLine(const std::string& Line, const std::vector<PrefixEncoding>& Encodings) {
    for (const PrefixEncoding& Encoding : Encodings) {
        if (Line.compare(0, Encoding.Bytes.size(), Encoding.Bytes) != 0) {
            continue;
        }
        std::string Rest = Line.substr(Encoding.Bytes.size());
        if (Encoding.CodePage != CP_UTF8) {
            Rest = Narrow(Widen(Rest, Encoding.CodePage), CP_UTF8);
        }
        return AsciiPrefix + Rest;
    }
    return Line;
}

void WriteAll(HANDLE Output, const std::string& Bytes) {
    size_t Offset = 0;
    while (Offset < Bytes.size()) {
        DWORD Written = 0;
        const DWORD Chunk = static_cast<DWORD>(std::min<size_t>(Bytes.size() - Offset, ReadChunkBytes));
        if (!WriteFile(Output, Bytes.data() + Offset, Chunk, &Written, nullptr) || Written == 0) {
            return;
        }
        Offset += Written;
    }
}

// Returns the part of the command line after this launcher's own executable path, untouched, so the compiler
// receives exactly the arguments (and quoting) that Ninja or CMake produced.
const wchar_t* SkipOwnExecutable(const wchar_t* CommandLine) {
    const wchar_t* Cursor = CommandLine;
    if (*Cursor == L'"') {
        ++Cursor;
        while (*Cursor != L'\0' && *Cursor != L'"') {
            ++Cursor;
        }
        if (*Cursor == L'"') {
            ++Cursor;
        }
    } else {
        while (*Cursor != L'\0' && *Cursor != L' ' && *Cursor != L'\t') {
            ++Cursor;
        }
    }
    while (*Cursor == L' ' || *Cursor == L'\t') {
        ++Cursor;
    }
    return Cursor;
}
}  // namespace

int main() {
    std::wstring ChildCommandLine = SkipOwnExecutable(GetCommandLineW());
    if (ChildCommandLine.empty()) {
        std::fputs("ShowIncludesLauncher: usage: ShowIncludesLauncher.exe <compiler> <arguments...>\n", stderr);
        return 2;
    }
    const std::vector<PrefixEncoding> Encodings = EncodePrefix(ReadLocalizedPrefix());

    SECURITY_ATTRIBUTES Inheritable{};
    Inheritable.nLength = sizeof(Inheritable);
    Inheritable.bInheritHandle = TRUE;
    HANDLE ReadPipe = nullptr;
    HANDLE WritePipe = nullptr;
    if (!CreatePipe(&ReadPipe, &WritePipe, &Inheritable, 0)) {
        std::fputs("ShowIncludesLauncher: CreatePipe failed\n", stderr);
        return 1;
    }
    SetHandleInformation(ReadPipe, HANDLE_FLAG_INHERIT, 0);
    HANDLE NullInput =
        CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Inheritable, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW Startup{};
    Startup.cb = sizeof(Startup);
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = NullInput == INVALID_HANDLE_VALUE ? nullptr : NullInput;
    Startup.hStdOutput = WritePipe;
    Startup.hStdError = WritePipe;
    PROCESS_INFORMATION Process{};
    const BOOL Started = CreateProcessW(
        nullptr,
        ChildCommandLine.data(),
        nullptr,
        nullptr,
        TRUE,
        0,
        nullptr,
        nullptr,
        &Startup,
        &Process
    );
    CloseHandle(WritePipe);
    if (NullInput != INVALID_HANDLE_VALUE) {
        CloseHandle(NullInput);
    }
    if (!Started) {
        std::fprintf(stderr, "ShowIncludesLauncher: failed to start compiler (error %lu)\n", GetLastError());
        CloseHandle(ReadPipe);
        return 1;
    }
    CloseHandle(Process.hThread);

    HANDLE Output = GetStdHandle(STD_OUTPUT_HANDLE);
    std::string Pending;
    std::vector<char> Buffer(ReadChunkBytes);
    DWORD Read = 0;
    while (ReadFile(ReadPipe, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Read, nullptr) && Read > 0) {
        Pending.append(Buffer.data(), Read);
        std::string Processed;
        size_t LineStart = 0;
        size_t LineEnd = Pending.find('\n');
        while (LineEnd != std::string::npos) {
            Processed += RewriteLine(Pending.substr(LineStart, LineEnd + 1 - LineStart), Encodings);
            LineStart = LineEnd + 1;
            LineEnd = Pending.find('\n', LineStart);
        }
        Pending.erase(0, LineStart);
        WriteAll(Output, Processed);
    }
    if (!Pending.empty()) {
        WriteAll(Output, RewriteLine(Pending, Encodings));
    }
    CloseHandle(ReadPipe);

    WaitForSingleObject(Process.hProcess, INFINITE);
    DWORD ExitCode = 1;
    GetExitCodeProcess(Process.hProcess, &ExitCode);
    CloseHandle(Process.hProcess);
    return static_cast<int>(ExitCode);
}
