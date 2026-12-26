#include "plana/core/UnknownName.h"

#include <format>

#include "plana/core/ClosestName.h"
#include "plana/core/Types.h"

namespace plana::core {

std::string DescribeUnknownName(std::string_view What, std::string_view Name, std::span<const std::string_view> Known) {
    constexpr usize EasyToScan = 12;
    std::string List;
    for (const std::string_view KnownName : Known) {
        List += List.empty() ? "" : ", ";
        List += KnownName;
    }
    const std::string_view Closest = Known.size() > EasyToScan ? FindClosestName(Name, Known) : std::string_view{};
    const std::string Hint = Closest.empty() ? std::string{} : std::format("; did you mean '{}'?", Closest);
    return std::format("unknown {} '{}' (known: {}){}", What, Name, List.empty() ? "none" : List, Hint);
}

}  // namespace plana::core
