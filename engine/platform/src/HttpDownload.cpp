#include "plana/platform/HttpDownload.h"

#include <charconv>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#include <Windows.h>
#include <winhttp.h>

#include <memory>
#include <vector>

#include "ProcessSpawn.h"
#else
#include <chrono>
#include <optional>
#include <thread>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#endif

namespace plana::platform {

namespace {

// By default a broken network holds the caller for minutes.
constexpr i32 TimeoutSec = 15;

u64 GetPresentSize(const std::filesystem::path& File) {
    std::error_code Error;
    const u64 Size = std::filesystem::file_size(File, Error);
    return Error ? 0U : Size;
}

core::Result<void> CheckIsHttps(std::string_view Url) {
    if (!Url.starts_with("https://")) {
        return core::Fail(core::ErrorCode::Refused, std::format("{} is not an https address", Url));
    }
    return {};
}

// Not every server answers HEAD with the size (the npm registry does not), but all tell it with a range.
// ContentRange: "bytes 0-0/<size>".
core::Result<u64> ReadSizeOfRange(std::string_view Url, std::string_view ContentRange) {
    const usize Slash = ContentRange.find('/');
    u64 Size = 0;
    if (Slash != std::string_view::npos) {
        const std::string_view Digits = ContentRange.substr(Slash + 1);
        if (std::from_chars(Digits.data(), Digits.data() + Digits.size(), Size).ec == std::errc{}) {
            return Size;
        }
    }
    return core::Fail(core::ErrorCode::InvalidData, std::format("{} does not say its size", Url));
}

}  // namespace

#if defined(_WIN32)

namespace {

struct InternetHandleCloser {
    void operator()(HINTERNET Handle) const noexcept {
        WinHttpCloseHandle(Handle);
    }
};
using InternetHandle = std::unique_ptr<void, InternetHandleCloser>;

core::Unexpected FailWithLastError(std::string_view Step) {
    return core::Fail(core::ErrorCode::NotFound, std::format("{} failed (error {})", Step, GetLastError()));
}

struct Response {
    // Closed last to first: the request before its connection before the session.
    InternetHandle Session;
    InternetHandle Connection;
    InternetHandle Request;
};

// WinHTTP follows a redirect with the same Range header, and never one from https to http.
// Range: "0-0" or "5-"; empty for the whole file.
core::Result<Response> SendRequest(std::string_view Url, std::string_view Range) {
    if (const core::Result<void> Https = CheckIsHttps(Url); !Https) {
        return core::Fail(Https.error());
    }
    const std::wstring WideUrl = Utf8ToWide(Url);
    URL_COMPONENTS Parts{};
    Parts.dwStructSize = sizeof(Parts);
    Parts.dwHostNameLength = static_cast<DWORD>(-1);
    Parts.dwUrlPathLength = static_cast<DWORD>(-1);
    if (WinHttpCrackUrl(WideUrl.c_str(), static_cast<DWORD>(WideUrl.size()), 0, &Parts) == FALSE) {
        return FailWithLastError(std::format("reading the address {}", Url));
    }
    const std::wstring Host(Parts.lpszHostName, Parts.dwHostNameLength);
    // Goes to the end of the address: the path with its query.
    const std::wstring Path(Parts.lpszUrlPath);

    Response Out;
    Out.Session.reset(WinHttpOpen(
        L"PlanaEngine",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    ));
    if (Out.Session == nullptr) {
        return FailWithLastError("WinHttpOpen");
    }
    constexpr i32 TimeoutMs = TimeoutSec * 1000;
    WinHttpSetTimeouts(Out.Session.get(), TimeoutMs, TimeoutMs, TimeoutMs, TimeoutMs);
    Out.Connection.reset(WinHttpConnect(Out.Session.get(), Host.c_str(), Parts.nPort, 0));
    if (Out.Connection == nullptr) {
        return FailWithLastError("WinHttpConnect");
    }
    Out.Request.reset(WinHttpOpenRequest(
        Out.Connection.get(),
        L"GET",
        Path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE
    ));
    if (Out.Request == nullptr) {
        return FailWithLastError("WinHttpOpenRequest");
    }
    const std::wstring Headers = Range.empty() ? std::wstring{} : L"Range: bytes=" + Utf8ToWide(Range);
    if (WinHttpSendRequest(
            Out.Request.get(),
            Headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : Headers.c_str(),
            static_cast<DWORD>(Headers.size()),
            WINHTTP_NO_REQUEST_DATA,
            0,
            0,
            0
        ) == FALSE ||
        WinHttpReceiveResponse(Out.Request.get(), nullptr) == FALSE) {
        return FailWithLastError(std::format("the connection to {}", Url));
    }
    DWORD Status = 0;
    DWORD StatusSize = sizeof(Status);
    if (WinHttpQueryHeaders(
            Out.Request.get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &Status,
            &StatusSize,
            WINHTTP_NO_HEADER_INDEX
        ) == FALSE) {
        return FailWithLastError(std::format("the answer of {}", Url));
    }
    const DWORD Expected = Range.empty() ? HTTP_STATUS_OK : HTTP_STATUS_PARTIAL_CONTENT;
    if (Status != Expected) {
        return core::Fail(core::ErrorCode::NotFound, std::format("{} answered {}", Url, Status));
    }
    return Out;
}

// OnChunk returns false to stop.
template <typename ChunkFunction>
core::Result<void> ReadBody(const Response& From, ChunkFunction&& OnChunk) {
    std::vector<char> Chunk(usize{256} * 1024);
    while (true) {
        DWORD Read = 0;
        if (WinHttpReadData(From.Request.get(), Chunk.data(), static_cast<DWORD>(Chunk.size()), &Read) == FALSE) {
            return FailWithLastError("the download");
        }
        if (Read == 0) {
            return {};
        }
        if (!OnChunk(std::string_view(Chunk.data(), Read))) {
            return core::Fail(core::ErrorCode::Cancelled, "the download was stopped");
        }
    }
}

}  // namespace

core::Result<std::string> FetchUrlText(std::string_view Url, const std::stop_token& Stop) {
    const core::Result<Response> Answer = SendRequest(Url, {});
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    std::string Text;
    const core::Result<void> Read = ReadBody(*Answer, [&Text, &Stop](std::string_view Chunk) {
        Text += Chunk;
        return !Stop.stop_requested();
    });
    if (!Read) {
        return core::Fail(Read.error());
    }
    return Text;
}

core::Result<u64> FetchUrlSize(std::string_view Url) {
    const core::Result<Response> Answer = SendRequest(Url, "0-0");
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    std::wstring Range(128, L'\0');
    auto RangeBytes = static_cast<DWORD>(Range.size() * sizeof(wchar_t));
    if (WinHttpQueryHeaders(
            Answer->Request.get(),
            WINHTTP_QUERY_CONTENT_RANGE,
            WINHTTP_HEADER_NAME_BY_INDEX,
            Range.data(),
            &RangeBytes,
            WINHTTP_NO_HEADER_INDEX
        ) == FALSE) {
        return FailWithLastError(std::format("the size of {}", Url));
    }
    Range.resize(RangeBytes / sizeof(wchar_t));
    return ReadSizeOfRange(Url, WideToUtf8(Range));
}

core::Result<void> DownloadUrl(
    std::string_view Url,
    const std::filesystem::path& Destination,
    const std::function<void(u64)>& OnBytes,
    const std::stop_token& Stop
) {
    const u64 Present = GetPresentSize(Destination);
    const core::Result<Response> Answer = SendRequest(Url, Present > 0 ? std::format("{}-", Present) : std::string{});
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    std::ofstream Out(Destination, std::ios::binary | std::ios::app);
    core::Result<void> Read = ReadBody(*Answer, [&Out, &OnBytes, &Stop](std::string_view Chunk) {
        Out.write(Chunk.data(), static_cast<std::streamsize>(Chunk.size()));
        OnBytes(Chunk.size());
        return Out.good() && !Stop.stop_requested();
    });
    Out.close();
    if (!Out.good()) {
        return core::Fail(core::ErrorCode::IoFailed, "cannot write the download: is the disk full?");
    }
    return Read;
}

#else

namespace {

ProcessLaunchOptions MakeCurlRequest(std::string_view Url, std::vector<std::string> Options) {
    // Redirects stay on https, as WinHTTP keeps them.
    Options.insert(Options.begin(), {"--fail", "--silent", "--show-error", "--location", "--proto-redir", "=https"});
    const std::string Timeout = std::format("{}", TimeoutSec);
    Options.insert(Options.end(), {"--connect-timeout", Timeout, "--speed-time", Timeout, "--speed-limit", "1"});
    Options.emplace_back(Url);
    return ProcessLaunchOptions{.ExecutablePath = FindExecutableOnPath("curl"), .Arguments = std::move(Options)};
}

core::Unexpected FailDownload(std::string_view Url, core::Error Failure) {
    if (Failure.Code == core::ErrorCode::InvalidData) {
        Failure.Code = core::ErrorCode::NotFound;
    }
    return core::Fail(std::move(Failure).WithContext(Url));
}

// Runs curl to its end and gives what it printed.
core::Result<std::string> ReadCurlOutput(
    std::string_view Url,
    std::vector<std::string> Options,
    const std::stop_token& Stop
) {
    if (const core::Result<void> Https = CheckIsHttps(Url); !Https) {
        return core::Fail(Https.error());
    }
    std::error_code Error;
    const std::filesystem::path Output = std::filesystem::temp_directory_path(Error) /
        std::format("plana_fetch_{}_{}",
                    GetCurrentProcessIdentifier(),
                    std::chrono::steady_clock::now().time_since_epoch().count());
    Options.insert(Options.end(), {"--output", PathToUtf8(Output)});
    core::Result<void> Fetched = RunToEnd(MakeCurlRequest(Url, std::move(Options)), ".", Stop);
    const core::Result<std::vector<u8>> Bytes = ReadFileBytes(Output);
    std::filesystem::remove(Output, Error);
    if (!Fetched) {
        return FailDownload(Url, std::move(Fetched).error());
    }
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return std::string(Bytes->begin(), Bytes->end());
}

}  // namespace

core::Result<std::string> FetchUrlText(std::string_view Url, const std::stop_token& Stop) {
    return ReadCurlOutput(Url, {}, Stop);
}

core::Result<u64> FetchUrlSize(std::string_view Url) {
    const core::Result<std::string> Answer = ReadCurlOutput(Url, {"--include", "--range", "0-0"}, {});
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    constexpr std::string_view Name = "\ncontent-range:";
    const std::string Lower = core::ToLowerAscii(*Answer);
    const usize Found = Lower.rfind(Name);
    return ReadSizeOfRange(
        Url,
        Found == std::string::npos ? std::string_view{} : std::string_view(Lower).substr(Found + Name.size())
    );
}

core::Result<void> DownloadUrl(
    std::string_view Url,
    const std::filesystem::path& Destination,
    const std::function<void(u64)>& OnBytes,
    const std::stop_token& Stop
) {
    if (core::Result<void> Https = CheckIsHttps(Url); !Https) {
        return Https;
    }
    ChildProcess Curl;
    const ProcessLaunchOptions CurlLaunch =
        MakeCurlRequest(Url, {"--continue-at", "-", "--output", PathToUtf8(Destination)});
    u64 Reported = GetPresentSize(Destination);
    if (core::Result<void> Started = Curl.Start(CurlLaunch, "."); !Started) {
        return Started;
    }
    std::string LastError;
    std::optional<i32> ExitCode;
    while (!ExitCode.has_value()) {
        if (Stop.stop_requested()) {
            Curl.Terminate();
            return core::Fail(core::ErrorCode::Cancelled, "the download was stopped");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        ExitCode = Curl.TryGetExitCode();
        if (const u64 Present = GetPresentSize(Destination); Present > Reported) {
            OnBytes(Present - std::exchange(Reported, Present));
        }
        for (std::string& Line : Curl.TakeErrorLines()) {
            LastError = std::move(Line);
        }
    }
    if (ExitCode != 0) {
        return core::Fail(core::ErrorCode::NotFound, std::format("{}: {}", Url, LastError));
    }
    return {};
}

#endif

}  // namespace plana::platform
