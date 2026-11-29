import PbrCommon;

struct SelectionOutlinePushConstants {
    float4x4 Mvp;
    float4 OutlineColor;
    float2 InvResolution;
    float2 UvScale;
    uint MaskTextureBindless;
    uint MaterialBufferBindless;
    uint MaterialIndex;
    float ThicknessPixels;
    uint SkinVertexBufferBindless;
    uint BonePaletteBufferBindless;
    uint SkinVertexBase;
    uint BoneOffsetAndCount; // low 20 bits = BonePaletteOffset, high 12 bits = BoneCount
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSkinVertex> SkinVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> BonePaletteBuffers[];

[[vk::push_constant]] ConstantBuffer<SelectionOutlinePushConstants> Push;

struct MaskVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float2 Uv0 : TEXCOORD0;
};

struct MaskVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv0 : TEXCOORD0;
};

[shader("vertex")]
MaskVertexOutput MaskVertexMain(MaskVertexInput Input, uint VertexId : SV_VertexID) {
    float3 LocalPos = Input.Position;
    uint BoneCount = (Push.BoneOffsetAndCount >> 20u) & 0xFFFu;
    if (BoneCount > 0u && Push.SkinVertexBufferBindless != 0xFFFFFFFFu &&
        Push.BonePaletteBufferBindless != 0xFFFFFFFFu) {
        GpuSkinVertex SkinVtx =
            SkinVertexBuffers[NonUniformResourceIndex(Push.SkinVertexBufferBindless)]
                             [Push.SkinVertexBase + VertexId];
        uint4 JIdx;
        float4 JWeight;
        UnpackSkinVertex(SkinVtx, JIdx, JWeight);

        uint MaxJoint = BoneCount - 1u;
        uint4 ClampedJ = min(JIdx, uint4(MaxJoint, MaxJoint, MaxJoint, MaxJoint));
        uint BaseOff = Push.BoneOffsetAndCount & 0xFFFFFu;

        float4x4 B0 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.x];
        float4x4 B1 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.y];
        float4x4 B2 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.z];
        float4x4 B3 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.w];

        LocalPos = mul(B0, float4(Input.Position, 1.0)).xyz * JWeight.x +
                   mul(B1, float4(Input.Position, 1.0)).xyz * JWeight.y +
                   mul(B2, float4(Input.Position, 1.0)).xyz * JWeight.z +
                   mul(B3, float4(Input.Position, 1.0)).xyz * JWeight.w;
    }

    MaskVertexOutput Out;
    Out.Position = mul(Push.Mvp, float4(LocalPos, 1.0));
    Out.Uv0 = Input.Uv0 * Push.UvScale;
    return Out;
}

[shader("fragment")]
float4 MaskFragmentMain(MaskVertexOutput Input) : SV_Target0 {
    if (Push.MaterialBufferBindless != 0xFFFFFFFFu) {
        GpuMaterialData Mat =
            MaterialBuffers[NonUniformResourceIndex(Push.MaterialBufferBindless)]
                           [Push.MaterialIndex];
        if ((Mat.MaterialFlags & 1u) != 0u) {
            float Alpha = BindlessTextures[NonUniformResourceIndex(Mat.AlbedoBindlessIndex)]
                              .Sample(Input.Uv0)
                              .a *
                          Mat.BaseColorFactor.a * Push.OutlineColor.a;
            if (Alpha < Mat.PbrFactors.w) {
                discard;
            }
        }
    }
    return float4(1.0, 0.0, 0.0, 1.0);
}

struct OutlineVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
OutlineVertexOutput OutlineVertexMain(uint VertexId : SV_VertexID) {
    OutlineVertexOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

[shader("fragment")]
float4 OutlineFragmentMain(OutlineVertexOutput Input) : SV_Target0 {
    if (Push.MaskTextureBindless == 0xFFFFFFFFu) {
        discard;
    }

    float Center =
        BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)].SampleLevel(Input.Uv, 0.0).r;
    if (Center > 0.5) {
        discard;
    }

    const float2 Directions[8] = {
        float2(1.0, 0.0),          float2(-1.0, 0.0),
        float2(0.0, 1.0),          float2(0.0, -1.0),
        float2(0.70710678, 0.70710678),  float2(-0.70710678, 0.70710678),
        float2(0.70710678, -0.70710678), float2(-0.70710678, -0.70710678),
    };

    float MaxInner = 0.0;
    float SumOuter = 0.0;
    [unroll]
    for (int Idx = 0; Idx < 8; ++Idx) {
        float2 UvInner = Input.Uv + Directions[Idx] * Push.InvResolution * 1.15;
        float2 UvOuter = Input.Uv + Directions[Idx] * Push.InvResolution * Push.ThicknessPixels;
        float InnerVal = BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)]
                             .SampleLevel(UvInner, 0.0)
                             .r;
        float OuterVal = BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)]
                             .SampleLevel(UvOuter, 0.0)
                             .r;
        MaxInner = max(MaxInner, InnerVal);
        SumOuter += OuterVal;
    }

    float Coverage = saturate(max(MaxInner, SumOuter * 0.25));
    if (Coverage <= 0.01) {
        discard;
    }

    return float4(Push.OutlineColor.rgb, Push.OutlineColor.a * Coverage);
}
