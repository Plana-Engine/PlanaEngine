#include "plana/agent/JsonRpcFraming.h"

#include <charconv>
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

}  // namespace plana::agent
