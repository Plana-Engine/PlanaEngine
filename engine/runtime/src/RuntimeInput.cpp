// Input latching between rendered frames and fixed simulation ticks (Runtime::Impl::InputLatch).

#include "RuntimeImpl.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

void Runtime::Impl::InputLatch::Reset() noexcept {
    PressedMask = 0;
    ReleasedMask = 0;
    KeysPressedMask = {};
    KeysReleasedMask = {};
    ScrollDelta = 0.0f;
    RigLookDelta = core::Vec2{0.0f, 0.0f};
}

void Runtime::Impl::InputLatch::Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept {
    PressedMask |= Input.PressedMask;
    ReleasedMask |= Input.ReleasedMask;
    for (usize Word = 0; Word < platform::KeyBitWordCount; ++Word) {
        KeysPressedMask[Word] |= Input.KeysPressedMask[Word];
        KeysReleasedMask[Word] |= Input.KeysReleasedMask[Word];
    }
    ScrollDelta += Input.ScrollDelta;
    if (LatchRigLook) {
        RigLookDelta += Input.LookDelta;
    }
}

core::Vec2 Runtime::Impl::InputLatch::ConsumeInto(platform::InputFrame& TickInput) noexcept {
    TickInput.PressedMask = PressedMask;
    TickInput.ReleasedMask = ReleasedMask;
    TickInput.KeysPressedMask = KeysPressedMask;
    TickInput.KeysReleasedMask = KeysReleasedMask;
    TickInput.ScrollDelta = ScrollDelta;
    const core::Vec2 ConsumedRigLook = RigLookDelta;
    Reset();
    return ConsumedRigLook;
}

}  // namespace plana::runtime
