#pragma once

#include <source_location>
#include <stdexcept>
#include <string>

namespace plana::test {

// Throws when there is no value, so the check around it fails instead of passing on a fallback.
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

// Why a step failed, for a test's message; empty when it did not.
template <typename ResultType>
[[nodiscard]] std::string WhyFailed(const ResultType& Outcome) {
    return Outcome ? std::string() : Outcome.error().Message;
}

}  // namespace plana::test
