#include "plana/core/UnknownName.h"

#include <algorithm>
#include <format>
#include <numeric>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/Types.h"

namespace plana::core {

namespace {

[[nodiscard]] usize EditDistance(std::string_view Left, std::string_view Right) {
    std::vector<usize> Row(Right.size() + 1);
    std::iota(Row.begin(), Row.end(), usize{0});
    for (usize LeftIndex = 0; LeftIndex < Left.size(); ++LeftIndex) {
        usize Diagonal = Row[0];
        Row[0] = LeftIndex + 1;
        for (usize RightIndex = 0; RightIndex < Right.size(); ++RightIndex) {
            const usize Replaced = Diagonal + (Left[LeftIndex] == Right[RightIndex] ? 0u : 1u);
            Diagonal = Row[RightIndex + 1];
            Row[RightIndex + 1] = std::min({Replaced, Diagonal + 1, Row[RightIndex] + 1});
        }
    }
    return Row.back();
}

}  // namespace

std::string DescribeUnknownName(std::string_view What, std::string_view Name, std::span<const std::string_view> Known) {
    constexpr usize EasyToScan = 12;
    std::string List;
    for (const std::string_view KnownName : Known) {
        List += List.empty() ? "" : ", ";
        List += KnownName;
    }
    std::string Hint;
    if (Known.size() > EasyToScan) {
        const std::string Wanted = ToLowerAscii(Name);
        const auto Distance = [&Wanted](std::string_view KnownName) {
            const std::string Candidate = ToLowerAscii(KnownName);
            // "Shift" means "LeftShift" more than it means "KeyF".
            return Candidate.contains(Wanted) || Wanted.contains(Candidate) ? usize{1}
                                                                            : EditDistance(Wanted, Candidate);
        };
        const std::string_view Closest = std::ranges::min(Known, {}, Distance);
        if (Distance(Closest) * 2 <= Name.size()) {
            Hint = std::format("; did you mean '{}'?", Closest);
        }
    }
    return std::format("unknown {} '{}' (known: {}){}", What, Name, List.empty() ? "none" : List, Hint);
}

}  // namespace plana::core
