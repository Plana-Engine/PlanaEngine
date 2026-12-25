#pragma once

#include <concepts>
#include <cstddef>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace plana::core {

// Stack space of the calling thread that stays free when it overflows its stack, so that the crash can be reported.
class ThreadCrashStack {
public:
    ThreadCrashStack();
    ~ThreadCrashStack();

    ThreadCrashStack(const ThreadCrashStack&) = delete;
    ThreadCrashStack& operator=(const ThreadCrashStack&) = delete;

private:
    std::vector<std::byte> Memory;
};

template <typename Function>
    requires std::invocable<Function&> || std::invocable<Function&, const std::stop_token&>
[[nodiscard]] std::jthread StartThread(Function Body) {
    return std::jthread([Body = std::move(Body)]([[maybe_unused]] const std::stop_token& Stop) mutable {
        const ThreadCrashStack CrashStack;
        if constexpr (std::invocable<Function&, const std::stop_token&>) {
            Body(Stop);
        } else {
            Body();
        }
    });
}

}  // namespace plana::core
