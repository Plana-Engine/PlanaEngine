#include "plana/agent/JsonRpcFraming.h"

#include <charconv>
#include <string>
#include <system_error>

#include "plana/core/AsciiText.h"

namespace plana::agent {

namespace {

[[nodiscard]] bool StartsWithIgnoringCase(std::string_view Text, std::string_view LowerPrefix) noexcept {
    if (Text.size() < LowerPrefix.size()) {
        return false;
    }
    for (usize Index = 0; Index < LowerPrefix.size(); ++Index) {
        if (core::ToLowerAscii(Text[Index]) != LowerPrefix[Index]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::string_view TrimSpacesAndTabs(std::string_view Text) noexcept {
    while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t')) {
        Text.remove_prefix(1);
    }
    while (!Text.empty() && (Text.back() == ' ' || Text.back() == '\t')) {
        Text.remove_suffix(1);
    }
    return Text;
}

constexpr std::string_view ContentLengthName = "content-length:";
constexpr std::string_view ContentTypeName = "content-type:";

}  // namespace

bool IsJsonRpcFramingHeader(std::string_view Line) noexcept {
    return StartsWithIgnoringCase(Line, ContentLengthName) || StartsWithIgnoringCase(Line, ContentTypeName);
}

ContentLengthHeader ParseContentLengthHeader(std::string_view Line, usize& OutLength) noexcept {
    if (!StartsWithIgnoringCase(Line, ContentLengthName)) {
        return ContentLengthHeader::NotContentLength;
    }
    const std::string_view Number = TrimSpacesAndTabs(Line.substr(ContentLengthName.size()));
    usize Length = 0;
    const std::from_chars_result Parsed = std::from_chars(Number.data(), Number.data() + Number.size(), Length);
    const bool ReadWholeNumber = Parsed.ec == std::errc{} && Parsed.ptr == Number.data() + Number.size();
    if (Number.empty() || !ReadWholeNumber || Length > MaxJsonRpcFrameBytes) {
        return ContentLengthHeader::Invalid;
    }
    OutLength = Length;
    return ContentLengthHeader::Valid;
}

bool ExtractJsonRpcMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders) {
    // Strip leading CR/LF keep-alive whitespace before message start.
    while (!Buffer.empty() && (Buffer.front() == '\r' || Buffer.front() == '\n')) {
        Buffer.erase(Buffer.begin());
    }
    if (Buffer.empty()) {
        return false;
    }

    if (IsJsonRpcFramingHeader(Buffer)) {
        const usize HeaderEnd = Buffer.find("\r\n\r\n");
        if (HeaderEnd == std::string::npos) {
            return false;
        }
        // Every header line is checked: a frame without exactly one well-formed Content-Length is dropped.
        std::string_view HeaderBlock(Buffer.data(), HeaderEnd);
        usize ContentLength = 0;
        usize ContentLengthCount = 0;
        bool HeadersValid = true;
        while (HeadersValid && !HeaderBlock.empty()) {
            const usize LineEnd = HeaderBlock.find("\r\n");
            const std::string_view Line = HeaderBlock.substr(0, LineEnd);
            HeaderBlock = (LineEnd == std::string_view::npos) ? std::string_view{} : HeaderBlock.substr(LineEnd + 2);
            const ContentLengthHeader Header = ParseContentLengthHeader(Line, ContentLength);
            ContentLengthCount += (Header == ContentLengthHeader::Valid) ? 1u : 0u;
            HeadersValid = Header != ContentLengthHeader::Invalid;
        }
        if (!HeadersValid || ContentLengthCount != 1) {
            Buffer.erase(0, HeaderEnd + 4);
            return false;
        }

        const usize TotalFrameLength = HeaderEnd + 4 + ContentLength;
        if (Buffer.size() < TotalFrameLength) {
            return false;
        }

        OutPayload = Buffer.substr(HeaderEnd + 4, ContentLength);
        OutUsedHeaders = true;
        Buffer.erase(0, TotalFrameLength);
        return true;
    }

    const usize NewlinePosition = Buffer.find('\n');
    if (NewlinePosition == std::string::npos) {
        return false;
    }

    OutPayload = Buffer.substr(0, NewlinePosition);
    if (!OutPayload.empty() && OutPayload.back() == '\r') {
        OutPayload.pop_back();
    }
    OutUsedHeaders = false;
    Buffer.erase(0, NewlinePosition + 1);
    return !OutPayload.empty();
}

}  // namespace plana::agent
