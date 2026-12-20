#pragma once

#include <source_location>
#include <stdexcept>
#include <string>

namespace plana::test {

// The value held by a std::optional or core::Result, read for a check: `CHECK(test::ValueOf(Json["gain"].AsF32()) ==
// Catch::Approx(0.5f))`. When there is no value it throws, so the check around it fails (Catch2 reports the exception
// with this message) and a missing value can never pass the way `value_or(<fallback>)` lets it when the fallback
// satisfies the check. Checks never call value_or (clang-tidy custom-assertion-value-or, AGENTS.md rule
// `absence-in-type`); a check of an exact JSON value compares the field itself: `CHECK(Json["count"] == 3u)`.
template <typename OptionalType>
[[nodiscard]] typename OptionalType::value_type ValueOf(
    const OptionalType& Optional,
    std::source_location Where = std::source_location::current()
) {
    if (Optional.has_value()) {
        return *Optional;
    }
    std::string Message = std::string("no value at ") + Where.file_name() + ":" + std::to_string(Where.line());
    if constexpr (requires { Optional.error().Message; }) {
        Message += ": " + Optional.error().Message;
    }
    throw std::runtime_error(Message);
}

}  // namespace plana::test
