// Toon characters shade their own form with the ramp, so their own casters must not shadow them. Each shadow map has a
// caster map: the id of the toon character nearest to the light at every texel, zero for every other caster.
static const uint NoCharacter = 0u;

uint LoadCasterCharacter(uint CasterMapBindless, int2 Texel, int2 Size) {
    const float Id = BindlessTextures[NonUniformResourceIndex(CasterMapBindless)]
                         .Load(int3(clamp(Texel, int2(0, 0), Size - 1), 0))
                         .r;
    return uint(Id * 255.0 + 0.5);
}

// One bilinear depth comparison. A texel whose nearest caster is ReceiverCharacter counts as lit.
float SampleShadowTap(uint ShadowArrayBindless, uint CasterMapBindless, float2 Uv, float Layer, float RefDepth,
                      uint ReceiverCharacter) {
    Sampler2DArrayShadow Depth = BindlessShadowArrays[NonUniformResourceIndex(ShadowArrayBindless)];
    if (ReceiverCharacter == NoCharacter || CasterMapBindless == 0xFFFFFFFFu) {
        return Depth.SampleCmpLevelZero(float3(Uv, Layer), RefDepth);
    }

    uint Width;
    uint Height;
    BindlessTextures[NonUniformResourceIndex(CasterMapBindless)].GetDimensions(Width, Height);
    const int2 Size = int2(int(Width), int(Height));
    const float2 Position = Uv * float2(Size) - 0.5;
    const int2 Base = int2(floor(Position));
    bool AnyOwn = false;
    bool Own[4];
    [unroll]
    for (int Index = 0; Index < 4; ++Index) {
        Own[Index] = LoadCasterCharacter(CasterMapBindless, Base + int2(Index & 1, Index >> 1), Size) ==
                     ReceiverCharacter;
        AnyOwn = AnyOwn || Own[Index];
    }
    if (!AnyOwn) {
        return Depth.SampleCmpLevelZero(float3(Uv, Layer), RefDepth);
    }

    const float2 Fraction = Position - float2(Base);
    float Lit = 0.0;
    [unroll]
    for (int Corner = 0; Corner < 4; ++Corner) {
        const int2 Offset = int2(Corner & 1, Corner >> 1);
        const float2 Weight = lerp(1.0 - Fraction, Fraction, float2(Offset));
        const float2 TexelCenter = (float2(Base + Offset) + 0.5) / float2(Size);
        Lit += Weight.x * Weight.y *
               (Own[Corner] ? 1.0 : Depth.SampleCmpLevelZero(float3(TexelCenter, Layer), RefDepth));
    }
    return Lit;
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
            Sum += Weight * SampleShadowTap(ShadowArrayBindless, CasterMapBindless, SampleUv, Layer, RefDepth,
                                            ReceiverCharacter);
        }
    }
    return Sum / WeightSum;
}
