// Toon characters shade their own form with the ramp, so their own casters must not shadow them. Each shadow map has a
// caster map: the id of the toon character nearest to the light at every texel, zero for every other caster.
static const uint NoCharacter = 0u;

// One bilinear depth comparison. A texel whose nearest caster is ReceiverCharacter counts as lit.
float SampleShadowTap(uint ShadowArrayBindless, uint CasterMapBindless, float2 Uv, float Texel, float Layer,
                      float RefDepth, uint ReceiverCharacter) {
    Sampler2DArrayShadow Depth = BindlessShadowArrays[NonUniformResourceIndex(ShadowArrayBindless)];
    if (ReceiverCharacter == NoCharacter || CasterMapBindless == 0xFFFFFFFFu) {
        return Depth.SampleCmpLevelZero(float3(Uv, Layer), RefDepth);
    }

    const float2 Position = Uv / Texel - 0.5;
    const float2 Base = floor(Position);
    // Where the four texels meet, so that both maps gather the same four.
    const float2 Corner = (Base + 1.0) * Texel;
    const float4 Characters = BindlessTextures[NonUniformResourceIndex(CasterMapBindless)].GatherRed(Corner) * 255.0;
    const bool4 Own = abs(Characters - float(ReceiverCharacter)) < 0.5;
    const float4 Lit = select(Own, float4(1.0), Depth.GatherCmp(float3(Corner, Layer), RefDepth));
    const float2 High = Position - Base;
    const float2 Low = 1.0 - High;
    return dot(Lit, float4(Low.x * High.y, High.x * High.y, High.x * Low.y, Low.x * Low.y));
}

// Nine bilinear taps that weigh 5x5 texels like a smooth hill (Castano, "Shadow Mapping Summary"), so that the texel
// steps of an edge blend into each other.
float SampleShadowSmooth(uint ShadowArrayBindless, uint CasterMapBindless, float2 Uv, float Texel, float FilterScale,
                         float2 MinUv, float2 MaxUv, float Layer, float RefDepth, uint ReceiverCharacter) {
    const float2 Position = Uv / Texel;
    const float2 Base = floor(Position + 0.5);
    const float2 T = Position + 0.5 - Base;
    const float2 TapWeight[3] = {4.0 - 3.0 * T, float2(7.0, 7.0), 1.0 + 3.0 * T};
    const float2 TapOffset[3] = {(3.0 - 2.0 * T) / TapWeight[0] - 2.0, (3.0 + T) / 7.0, T / TapWeight[2] + 2.0};
    float Sum = 0.0;
    // Their sum is 144 but for rounding. Dividing by it as it came out gives a surface in full light exactly 1.
    float WeightSum = 0.0;
    [unroll]
    for (int Y = 0; Y < 3; ++Y) {
        [unroll]
        for (int X = 0; X < 3; ++X) {
            const float2 Tap = Base + float2(TapOffset[X].x, TapOffset[Y].y) - 0.5;
            const float2 SampleUv = clamp(lerp(Position, Tap, FilterScale) * Texel, MinUv, MaxUv);
            const float Weight = TapWeight[X].x * TapWeight[Y].y;
            WeightSum += Weight;
            Sum += Weight * SampleShadowTap(ShadowArrayBindless, CasterMapBindless, SampleUv, Texel, Layer,
                                            RefDepth, ReceiverCharacter);
        }
    }
    return Sum / WeightSum;
}
