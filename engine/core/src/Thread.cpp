#include "plana/core/Thread.h"

#if defined(_WIN32)
#include <Windows.h>
#else
#include <csignal>
#endif

#include "plana/core/Types.h"

namespace plana::core {

namespace {

constexpr usize CrashStackBytes = 65'536;

}  // namespace

#if defined(_WIN32)

ThreadCrashStack::ThreadCrashStack() {
    ULONG GuaranteedBytes = static_cast<ULONG>(CrashStackBytes);
    SetThreadStackGuarantee(&GuaranteedBytes);
}

ThreadCrashStack::~ThreadCrashStack() = default;

#else

ThreadCrashStack::ThreadCrashStack() {
    stack_t Current{};
    // A sanitizer has given the thread its own already.
    if (sigaltstack(nullptr, &Current) != 0 || (Current.ss_flags & SS_DISABLE) == 0) {
        return;
    }
    Memory.resize(CrashStackBytes);
    stack_t Stack{};
    Stack.ss_sp = Memory.data();
    Stack.ss_size = Memory.size();
    sigaltstack(&Stack, nullptr);
}

ThreadCrashStack::~ThreadCrashStack() {
    if (!Memory.empty()) {
        stack_t None{};
        None.ss_flags = SS_DISABLE;
        sigaltstack(&None, nullptr);
    }
}

#endif

}  // namespace plana::core
