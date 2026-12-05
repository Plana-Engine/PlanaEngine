#pragma once

#include <utility>

namespace plana::core {

// Runs `OnExit` when the scope ends, on every path out (return, break, exception). It can be neither copied nor
// moved, so the callable runs exactly once. `OnExit` must not throw.
template <typename Callable>
class [[nodiscard]] ScopeExit {
public:
    explicit ScopeExit(Callable InOnExit)
        : OnExit(std::move(InOnExit)) {}

    ~ScopeExit() noexcept {
        OnExit();
    }

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ScopeExit(ScopeExit&&) = delete;
    ScopeExit& operator=(ScopeExit&&) = delete;

private:
    Callable OnExit;
};

}  // namespace plana::core
