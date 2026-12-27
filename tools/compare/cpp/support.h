// What the C++ programs that examples/ compare with share: src/lib.rs has the same random numbers and reads the lines.
#pragma once

#include <cstdio>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace compare {

using namespace plana;

struct Random {
    u64 State = 0;

    u64 Next() {
        State += 0x9E3779B97F4A7C15ull;
        u64 Z = State;
        Z = (Z ^ (Z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        Z = (Z ^ (Z >> 27u)) * 0x94D049BB133111EBull;
        return Z ^ (Z >> 31u);
    }
    f32 In(f32 Low, f32 High) {
        return Low + (High - Low) * (static_cast<f32>(Next() >> 40u) / 16777216.0f);
    }
    bool OneIn(u64 Count) {
        return Next() % Count == 0u;
    }
    core::Vec3 Vector(f32 Reach) {
        return core::Vec3{In(-Reach, Reach), In(-Reach, Reach), In(-Reach, Reach)};
    }
    core::Quat Turn(f32 Reach) {
        const core::Vec3 Axis = Vector(Reach);
        return glm::normalize(core::Quat{1.0f, Axis.x, Axis.y, Axis.z});
    }
};

inline void WriteNumbers(const char* Label, const std::vector<f32>& Values) {
    std::printf("%s", Label);
    for (const f32 Value : Values) {
        std::printf(" %.9g", static_cast<f64>(Value));
    }
    std::printf("\n");
}

inline void WriteMatrices(const char* Label, const std::vector<core::Mat4>& Matrices) {
    std::vector<f32> Values;
    for (const core::Mat4& Matrix : Matrices) {
        for (glm::length_t Column = 0; Column < 4; ++Column) {
            Values.insert(Values.end(), {Matrix[Column].x, Matrix[Column].y, Matrix[Column].z});
        }
    }
    WriteNumbers(Label, Values);
}

}  // namespace compare
