#pragma once

#include <string>

#include "plana/core/Types.h"

namespace plana::core {

// Cuts between two characters, never inside one, and says that it did.
[[nodiscard]] inline std::string ShortenUtf8(std::string Text, usize MaxBytes) {
    if (Text.size() <= MaxBytes) {
        return Text;
    }
    usize Cut = MaxBytes;
    while (Cut > 0u && (static_cast<u8>(Text[Cut]) & 0xC0u) == 0x80u) {
        --Cut;
    }
    Text.resize(Cut);
    return Text + " ...";
}

}  // namespace plana::core
