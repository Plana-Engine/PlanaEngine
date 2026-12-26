#include "plana/core/ClosestName.h"

#include <algorithm>
#include <numeric>
#include <string>
#include <tuple>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/Types.h"

namespace plana::core {

namespace {

[[nodiscard]] usize EditDistance(std::string_view Left, std::string_view Right) {
    std::vector<usize> Row(Right.size() + 1);
    std::ranges::iota(Row, usize{0});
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

std::string_view FindClosestName(std::string_view Name, std::span<const std::string_view> Known) {
    if (Name.empty() || Known.empty()) {
        return {};
    }
    const std::string Wanted = ToLowerAscii(Name);
    const auto Contained = [&Wanted](const std::string& Candidate) {
        return Candidate.contains(Wanted) || Wanted.contains(Candidate);
    };
    const auto Farness = [&](std::string_view KnownName) {
        const std::string Candidate = ToLowerAscii(KnownName);
        // "Shift" means "LeftShift" more than it means "KeyF", and "E" means "KeyE" more than "KeyA".
        const usize Edits = EditDistance(Wanted, Candidate);
        return std::tuple{
            Contained(Candidate) ? std::min(Edits, usize{1}) : Edits,
            !Candidate.ends_with(Wanted),
            Edits
        };
    };
    const std::string_view Closest = std::ranges::min(Known, {}, Farness);
    const bool IsClose = Contained(ToLowerAscii(Closest)) || std::get<0>(Farness(Closest)) * 2 <= Name.size();
    return IsClose ? Closest : std::string_view{};
}

}  // namespace plana::core
