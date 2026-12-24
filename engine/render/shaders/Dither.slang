// M. Jarzynski, M. Olano, "Hash Functions for GPU Rendering" (JCGT 2020), pcg3d.
float3 RandomPerPixel(uint2 Pixel, uint Index) {
    uint3 Value = uint3(Pixel, Index) * 1664525u + 1013904223u;
    Value.x += Value.y * Value.z;
    Value.y += Value.z * Value.x;
    Value.z += Value.x * Value.y;
    Value ^= Value >> 16u;
    Value.x += Value.y * Value.z;
    Value.y += Value.z * Value.x;
    Value.z += Value.x * Value.y;
    return float3(Value) * (1.0 / 4294967296.0);
}

// Triangular noise of one step of the output, so that its rounding leaves no bands in dark gradients. The pattern
// stands still, and black and white stay clean.
float3 Dither(float3 Color, uint2 Pixel, float Step) {
    const float3 Noise = RandomPerPixel(Pixel, 0u) - RandomPerPixel(Pixel, 1u);
    return Color + Noise * min(float3(Step, Step, Step), min(Color, 1.0 - Color));
}
