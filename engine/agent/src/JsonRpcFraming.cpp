#include "plana/agent/JsonRpcFraming.h"

#include <charconv>
#include <format>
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
constexpr std::string_view HeaderBlockEnd = "\r\n\r\n";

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

std::optional<usize> ReadContentLength(std::string_view HeaderBlock) noexcept {
    std::optional<usize> ContentLength;
    while (!HeaderBlock.empty()) {
        const usize LineEnd = HeaderBlock.find("\r\n");
        const std::string_view Line = HeaderBlock.substr(0, LineEnd);
        HeaderBlock = (LineEnd == std::string_view::npos) ? std::string_view{} : HeaderBlock.substr(LineEnd + 2);

        usize Length = 0;
        const ContentLengthHeader Header = ParseContentLengthHeader(Line, Length);
        if (Header == ContentLengthHeader::NotContentLength) {
            continue;
        }
        if (Header == ContentLengthHeader::Invalid || ContentLength.has_value()) {
            return std::nullopt;
        }
        ContentLength = Length;
    }
    return ContentLength;
}

bool ExtractJsonRpcMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders) {
    const usize MessageStart = Buffer.find_first_not_of("\r\n");
    Buffer.erase(0, MessageStart);
    if (Buffer.empty()) {
        return false;
    }

    if (IsJsonRpcFramingHeader(Buffer)) {
        const usize HeaderEnd = Buffer.find(HeaderBlockEnd);
        if (HeaderEnd == std::string::npos) {
            return false;
        }
        const usize PayloadStart = HeaderEnd + HeaderBlockEnd.size();
        const std::optional<usize> ContentLength = ReadContentLength(std::string_view(Buffer).substr(0, HeaderEnd));
        if (!ContentLength) {
            Buffer.erase(0, PayloadStart);
            return false;
        }
        if (Buffer.size() - PayloadStart < *ContentLength) {
            return false;
        }
        OutPayload = Buffer.substr(PayloadStart, *ContentLength);
        OutUsedHeaders = true;
        Buffer.erase(0, PayloadStart + *ContentLength);
        return true;
    }

    const usize LineEnd = Buffer.find('\n');
    if (LineEnd == std::string::npos) {
        return false;
    }
    OutPayload = Buffer.substr(0, LineEnd);
    if (OutPayload.ends_with('\r')) {
        OutPayload.pop_back();
    }
    OutUsedHeaders = false;
    Buffer.erase(0, LineEnd + 1);
    return true;
}

std::string FrameJsonRpcMessage(std::string_view Body, bool UseHeaders) {
    return UseHeaders ? std::format("Content-Length: {}{}{}", Body.size(), HeaderBlockEnd, Body)
                      : std::format("{}\n", Body);
}

}  // namespace plana::agent
