#include "GitHubReleaseSource.h"

#include <Windows.h>
#include <winhttp.h>

#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "WideText.h"
#include "plana/launcher/ReleaseSignature.h"

namespace plana::launcher {

namespace {

constexpr const wchar_t* Host = L"github.com";
constexpr i32 TimeoutMs = 15'000;
constexpr std::string_view ReleasesPath = "/Plana-Engine/PlanaEngine/releases";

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
    DWORD Status = 0;
};

// GitHub answers with a redirect to its file host, which WinHTTP follows with the same Range header.
core::Result<Response> SendGet(const std::string& Path, u64 FirstByte) {
    Response Out;
    Out.Session.reset(WinHttpOpen(
        L"PlanaLauncher",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    ));
    if (Out.Session == nullptr) {
        return FailWithLastError("WinHttpOpen");
    }
    // By default a broken network holds the launcher for minutes.
    WinHttpSetTimeouts(Out.Session.get(), TimeoutMs, TimeoutMs, TimeoutMs, TimeoutMs);
    Out.Connection.reset(WinHttpConnect(Out.Session.get(), Host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (Out.Connection == nullptr) {
        return FailWithLastError("WinHttpConnect");
    }
    Out.Request.reset(WinHttpOpenRequest(
        Out.Connection.get(),
        L"GET",
        ToWide(Path).c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE
    ));
    if (Out.Request == nullptr) {
        return FailWithLastError("WinHttpOpenRequest");
    }
    const std::wstring Headers = FirstByte > 0 ? std::format(L"Range: bytes={}-", FirstByte) : std::wstring{};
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
        return FailWithLastError("the connection to GitHub");
    }
    DWORD StatusSize = sizeof(Out.Status);
    if (WinHttpQueryHeaders(
            Out.Request.get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &Out.Status,
            &StatusSize,
            WINHTTP_NO_HEADER_INDEX
        ) == FALSE) {
        return FailWithLastError("the answer of GitHub");
    }
    return Out;
}

core::Unexpected FailWithStatus(std::string_view Path, DWORD Status) {
    return core::Fail(core::ErrorCode::NotFound, std::format("https://github.com{} answered {}", Path, Status));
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

core::Result<std::string> FetchText(const std::string& Path) {
    const core::Result<Response> Answer = SendGet(Path, 0);
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    if (Answer->Status != HTTP_STATUS_OK) {
        return FailWithStatus(Path, Answer->Status);
    }
    std::string Text;
    const core::Result<void> Read = ReadBody(*Answer, [&Text](std::string_view Chunk) {
        Text += Chunk;
        return true;
    });
    if (!Read) {
        return core::Fail(Read.error());
    }
    return Text;
}

}  // namespace

core::Result<std::string> GitHubReleaseSource::FetchLatestManifest() {
    const std::string Path = std::format("{}/latest/download/manifest.json", ReleasesPath);
    core::Result<std::string> Manifest = FetchText(Path);
    if (!Manifest) {
        return Manifest;
    }
    const core::Result<std::string> Signature = FetchText(Path + ".sig");
    if (!Signature) {
        return core::Fail(Signature.error());
    }
    if (!IsSignatureValid(*Manifest, *Signature, PLANA_RELEASE_PUBLIC_KEY)) {
        return core::Fail(core::ErrorCode::Unsupported, "the newest release is not signed with our key");
    }
    return Manifest;
}

core::Result<void> GitHubReleaseSource::Download(
    const ReleaseAsset& Asset,
    const std::filesystem::path& Destination,
    const std::function<void(u64)>& OnBytes,
    const std::stop_token& Stop
) {
    std::error_code Error;
    const std::uintmax_t PresentSize = std::filesystem::file_size(Destination, Error);
    const u64 Present = Error ? 0U : PresentSize;
    if (Present >= Asset.Size) {
        // Complete, or not this asset: the caller compares the hash.
        return {};
    }
    const std::string Path = std::format("{}/download/{}/{}", ReleasesPath, Asset.ReleaseTag, Asset.FileName);
    const core::Result<Response> Answer = SendGet(Path, Present);
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    const DWORD Expected = Present > 0 ? HTTP_STATUS_PARTIAL_CONTENT : HTTP_STATUS_OK;
    if (Answer->Status != Expected) {
        return FailWithStatus(Path, Answer->Status);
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

}  // namespace plana::launcher
