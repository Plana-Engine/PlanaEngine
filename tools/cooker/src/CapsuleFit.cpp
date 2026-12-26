#include "CapsuleFit.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace plana::cooker {

namespace {

constexpr usize MaxNumbers = std::tuple_size_v<CapsuleNumbers>;
constexpr i32 MaxSteps = 60;
constexpr f32 DifferenceStepM = 1e-3f;
// A point this far from the capsule counts half.
constexpr f64 OutlierDistanceM = 0.01;

using Row = std::array<f64, MaxNumbers + 1>;

[[nodiscard]] f64 DistanceM(const FittedCapsule& Capsule, const core::Vec3& PointM) {
    const core::Vec3 AlongM = Capsule.EndM - Capsule.StartM;
    const f32 LengthSquared = glm::dot(AlongM, AlongM);
    const f32 Share = LengthSquared > 1e-10f
        ? std::clamp(glm::dot(PointM - Capsule.StartM, AlongM) / LengthSquared, 0.0f, 1.0f)
        : 0.0f;
    return glm::length(PointM - Capsule.StartM - AlongM * Share) -
        glm::mix(Capsule.StartRadiusM, Capsule.EndRadiusM, Share);
}

[[nodiscard]] f64 Cost(std::span<const SurfacePoint> Surface, const FittedCapsule& Capsule) {
    f64 Sum = 0.0;
    for (const SurfacePoint& Point : Surface) {
        const f64 Ratio = DistanceM(Capsule, Point.PositionM) / OutlierDistanceM;
        Sum += Point.AreaM2 * std::log1p(Ratio * Ratio);
    }
    return Sum;
}

// Solves for a symmetric positive matrix with its right side in the last column.
[[nodiscard]] CapsuleNumbers Solve(std::array<Row, MaxNumbers> Rows, usize Count) {
    for (usize Pivot = 0; Pivot < Count; ++Pivot) {
        for (usize Other = 0; Other < Count; ++Other) {
            if (Other == Pivot) {
                continue;
            }
            const f64 Factor = Rows[Other][Pivot] / Rows[Pivot][Pivot];
            for (usize Column = Pivot; Column <= MaxNumbers; ++Column) {
                Rows[Other][Column] -= Factor * Rows[Pivot][Column];
            }
        }
    }
    CapsuleNumbers Solution{};
    for (usize Index = 0; Index < Count; ++Index) {
        Solution[Index] = static_cast<f32>(Rows[Index][MaxNumbers] / Rows[Index][Index]);
    }
    return Solution;
}

}  // namespace

FittedCapsule FitCapsule(
    std::span<const SurfacePoint> Surface,
    CapsuleNumbers Start,
    usize NumberCount,
    const std::function<FittedCapsule(const CapsuleNumbers&)>& MakeCapsule
) {
    CapsuleNumbers Best = Start;
    FittedCapsule Capsule = MakeCapsule(Best);
    f64 BestCost = Cost(Surface, Capsule);
    f64 Damping = 1e-3;
    for (i32 Step = 0; Step < MaxSteps && Damping < 1e6; ++Step) {
        std::array<FittedCapsule, MaxNumbers> Moved;
        for (usize Index = 0; Index < NumberCount; ++Index) {
            CapsuleNumbers Numbers = Best;
            Numbers[Index] += DifferenceStepM;
            Moved[Index] = MakeCapsule(Numbers);
        }
        std::array<Row, MaxNumbers> Rows{};
        f64 AreaM2 = 0.0;
        for (const SurfacePoint& Point : Surface) {
            const f64 HereM = DistanceM(Capsule, Point.PositionM);
            const f64 Ratio = HereM / OutlierDistanceM;
            const f64 Weight = Point.AreaM2 / (1.0 + Ratio * Ratio);
            AreaM2 += Weight;
            std::array<f64, MaxNumbers> Slope{};
            for (usize Index = 0; Index < NumberCount; ++Index) {
                Slope[Index] = (DistanceM(Moved[Index], Point.PositionM) - HereM) / DifferenceStepM;
            }
            for (usize First = 0; First < NumberCount; ++First) {
                for (usize Second = 0; Second < NumberCount; ++Second) {
                    Rows[First][Second] += Weight * Slope[First] * Slope[Second];
                }
                Rows[First][MaxNumbers] -= Weight * Slope[First] * HereM;
            }
        }
        for (usize Index = 0; Index < NumberCount; ++Index) {
            Rows[Index][Index] += Damping * AreaM2;
        }
        const CapsuleNumbers Change = Solve(Rows, NumberCount);
        CapsuleNumbers Next = Best;
        for (usize Index = 0; Index < NumberCount; ++Index) {
            Next[Index] += Change[Index];
        }
        const FittedCapsule NextCapsule = MakeCapsule(Next);
        const f64 NextCost = Cost(Surface, NextCapsule);
        if (!(NextCost < BestCost)) {
            Damping *= 10.0;
            continue;
        }
        const bool IsDone = BestCost - NextCost < BestCost * 1e-6;
        Best = Next;
        Capsule = NextCapsule;
        BestCost = NextCost;
        Damping *= 0.1;
        if (IsDone) {
            break;
        }
    }
    return Capsule;
}

}  // namespace plana::cooker
