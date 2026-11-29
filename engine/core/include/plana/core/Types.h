#pragma once

#include <cstddef>
#include <cstdint>

namespace plana {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using f32 = float;
using f64 = double;

using usize = std::size_t;

namespace core {

using plana::f32;
using plana::f64;
using plana::i16;
using plana::i32;
using plana::i64;
using plana::i8;
using plana::u16;
using plana::u32;
using plana::u64;
using plana::u8;
using plana::usize;

}  // namespace core
}  // namespace plana
