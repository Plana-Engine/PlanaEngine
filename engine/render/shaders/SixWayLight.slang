// Light arriving at a puff from six sides along its sprite's axes, as the radiance a white surface facing it would have.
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
