// Input latching between rendered frames and fixed simulation ticks (Runtime::Impl::InputLatch).

#include "RuntimeImpl.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

void Runtime::Impl::InputLatch::Reset() noexcept {
    KeyTransitions.ClearKeyTransitions();
    ScrollDelta = 0.0f;
    RigLookDelta = core::Vec2{0.0f, 0.0f};
}

void Runtime::Impl::InputLatch::Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept {
    KeyTransitions.AddKeyTransitions(Input);
    ScrollDelta += Input.ScrollDelta;
    if (LatchRigLook) {
        RigLookDelta += Input.LookDelta;
    }
}

core::Vec2 Runtime::Impl::InputLatch::ConsumeInto(platform::InputFrame& TickInput) noexcept {
    TickInput.ClearKeyTransitions();
    TickInput.AddKeyTransitions(KeyTransitions);
    TickInput.ScrollDelta = ScrollDelta;
    const core::Vec2 ConsumedRigLook = RigLookDelta;
    Reset();
    return ConsumedRigLook;
}

}  // namespace plana::runtime
