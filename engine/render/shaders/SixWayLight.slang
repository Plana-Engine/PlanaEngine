// Light arriving at a puff from six sides along its sprite's axes, as the radiance a white surface facing it would
// have.
struct SixWayLight {
    float3 FromPositive[3];
    float3 FromNegative[3];
};

uint PackSharedExponent(float3 Color) {
    float3 Clamped = clamp(Color, 0.0, 65408.0);
    float Largest = max(Clamped.r, max(Clamped.g, Clamped.b));
    if (Largest <= 1e-6) {
        return 0u;
    }
    int Exponent = clamp(int(floor(log2(Largest))) + 16, 0, 31);
    float Scale = exp2(float(24 - Exponent));
    if (uint(Largest * Scale + 0.5) > 511u) {
        Exponent = min(Exponent + 1, 31);
        Scale = exp2(float(24 - Exponent));
    }
    uint3 Mantissa = min(uint3(Clamped * Scale + 0.5), uint3(511u, 511u, 511u));
    return Mantissa.r | (Mantissa.g << 9u) | (Mantissa.b << 18u) | (uint(Exponent) << 27u);
}

float3 UnpackSharedExponent(uint Packed) {
    float3 Mantissa = float3(uint3(Packed, Packed >> 9u, Packed >> 18u) & 511u);
    return Mantissa * exp2(float(Packed >> 27u) - 24.0);
}

float Luminance(float3 Color) {
    return dot(Color, float3(0.2126, 0.7152, 0.0722));
}

// Where a puff's four corners are lit, as a share of the way from the middle of its sprite to the edge.
static const float PuffCornerReach = 0.42;

// How bright each corner is against the mean of the four, 0 to 4.
uint PackCornerShares(float4 Corners) {
    uint4 Shares = uint4(saturate(Corners / max(dot(Corners, float4(1.0, 1.0, 1.0, 1.0)), 1e-6)) * 255.0 + 0.5);
    return Shares.x | (Shares.y << 8u) | (Shares.z << 16u) | (Shares.w << 24u);
}

// SpriteCorner runs from -1 to 1 over the sprite.
float CornerShareAt(uint Packed, float2 SpriteCorner) {
    float4 Shares = float4(uint4(Packed, Packed >> 8u, Packed >> 16u, Packed >> 24u) & 255u) * (4.0 / 255.0);
    float2 Way = saturate(SpriteCorner * (0.5 / PuffCornerReach) + 0.5);
    float2 Row = lerp(Shares.xz, Shares.yw, Way.x);
    return lerp(Row.x, Row.y, Way.y);
}
