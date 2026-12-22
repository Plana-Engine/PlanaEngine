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
