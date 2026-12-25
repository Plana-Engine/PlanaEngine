struct DecalBlend {
    float3 Color;
    float Coverage;
    float Roughness;
    float RoughnessWeight;
    float Wetness;
    float3 WaterNormal;
};

struct WetSurface {
    float3 N;
    float Roughness;
    float Darkening;
    float WaterCoverage;
};

// Wet surface model after S. Lagarde, "Water drop 3a and 3b: physically based wet surfaces" (2013). Water in the pores
// darkens the surface before a film smooths it. A spot is under standing water or it is not: roughness values in
// between would catch the sun as a bright rim, so nothing blends across the shore.
static const float DampWetness = 0.7;
static const float StandingWaterWetness = 0.95;
static const float PorousAlbedoShare = 0.2;
static const float FilmRoughnessWeight = 0.5;
static const float WaterRoughness = 0.045;
static const float WaterSpecular = 0.02;

// How much water a surface soaks up: smooth surfaces and metals take none, as the article does when no map tells.
float EstimatePorosity(float Roughness, float Metallic) {
    return saturate((Roughness - 0.45) / 0.38) * (1.0 - Metallic);
}

WetSurface WetTheSurface(float3 N, float3 WaterNormal, float Roughness, float Metallic, float Wetness) {
    const float PorousShare = lerp(1.0, PorousAlbedoShare, EstimatePorosity(Roughness, Metallic));
    const float Film = smoothstep(DampWetness, StandingWaterWetness, Wetness);
    WetSurface Wet;
    Wet.WaterCoverage = step(StandingWaterWetness, Wetness);
    Wet.Darkening = lerp(1.0, PorousShare, saturate(Wetness / DampWetness));
    Wet.Roughness = lerp(Roughness * lerp(1.0, PorousShare, FilmRoughnessWeight * Film), WaterRoughness,
                         Wet.WaterCoverage);
    Wet.N = normalize(lerp(N, WaterNormal, Wet.WaterCoverage));
    return Wet;
}

// Ground and things on it that the waves of the sea ran over: dark at once, shining until the water has sunk in.
WetSurface WetFromWaves(float3 N, float3 GeomN, float Roughness, float Metallic, float SinceWetSec) {
    const float Damp = exp(-SinceWetSec / 9.0);
    const float Film = exp(-SinceWetSec / 2.6);
    const float WetSandShare = 0.55;
    WetSurface Wet;
    Wet.WaterCoverage = 0.0;
    Wet.Darkening = lerp(1.0, WetSandShare, Damp * EstimatePorosity(Roughness, Metallic));
    Wet.Roughness = lerp(lerp(Roughness, min(Roughness, 0.45), Damp), min(Roughness, 0.08), Film);
    Wet.N = normalize(lerp(N, GeomN, 0.85 * Damp));
    return Wet;
}

DecalBlend NoDecals() {
    DecalBlend Blend;
    Blend.Color = float3(0.0, 0.0, 0.0);
    Blend.Coverage = 0.0;
    Blend.Roughness = 0.0;
    Blend.RoughnessWeight = 0.0;
    Blend.Wetness = 0.0;
    Blend.WaterNormal = float3(0.0, 1.0, 0.0);
    return Blend;
}

uint2 LoadDecalCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 CameraRelativePosition) {
    if (Globals.ClusterTilesX == 0u) {
        return uint2(0u, Globals.DecalCount);
    }
    float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
    uint OffsetSlot = ComputeLocalLightCluster(Globals, FragmentCoordinate, ViewDepth) * 2u;
    return uint2(ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterGridBindless)][OffsetSlot],
                 ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterGridBindless)][OffsetSlot + 1u]);
}

GpuDecal LoadDecal(GpuSceneGlobals Globals, uint Slot) {
    uint Index = Slot;
    if (Globals.ClusterTilesX != 0u) {
        Index = ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterIndexBindless)][Slot];
    }
    return DecalBuffers[NonUniformResourceIndex(Globals.DecalBufferBindless)][Index];
}

// 1 in the water of a river, 0 above the ground it keeps wet. Local: of the decal, whose z points down.
float FindBankWetness(GpuDecal Decal, float3 Local) {
    const float2 Uv = float2(0.5 + 0.5 * Local.x, 0.5 - 0.5 * Local.y);
    const float WetHeight =
        BindlessTextures[NonUniformResourceIndex(uint(Decal.UpAndBanks.w) - 1u)].SampleLevel(Uv, 0.0).r;
    const float AboveWaterM = (-Local.z - WetHeight) / length(Decal.Forward.xyz);
    const float SplashedM = 0.03;
    const float SoakedM = 0.18;
    return 1.0 - smoothstep(SplashedM, SoakedM, AboveWaterM);
}

DecalBlend EvaluateDecals(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                          float3 PositionDx, float3 PositionDy, bool SeesThrough) {
    const float MipScale = exp2(Globals.MaterialMipBias);
    DecalBlend Blend = NoDecals();
    uint2 OffsetCount = LoadDecalCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuDecal Decal = LoadDecal(Globals, OffsetCount.x + Item);
        float3 FromCenter = P - Decal.CenterAndWetness.xyz;
        float3 Local = float3(dot(FromCenter, Decal.RightAndTexture.xyz), dot(FromCenter, Decal.UpAndBanks.xyz),
                              dot(FromCenter, Decal.Forward.xyz));
        if (any(abs(Local) > 1.0)) {
            continue;
        }
        if (Decal.UpAndBanks.w >= 0.5) {
            const float BankWetness = SeesThrough ? 0.0 : FindBankWetness(Decal, Local) * Decal.CenterAndWetness.w;
            if (BankWetness > Blend.Wetness) {
                Blend.Wetness = BankWetness;
                Blend.WaterNormal = GeomN;
            }
            continue;
        }
        float Facing = dot(GeomN, -normalize(Decal.Forward.xyz));
        float Fade = saturate((Facing - Decal.Params.w) / max(Decal.Params.z - Decal.Params.w, 1e-4));
        Fade *= saturate((1.0 - abs(Local.z)) * 4.0);
        float4 Texel = float4(1.0, 1.0, 1.0, 1.0);
        float Slot = Decal.RightAndTexture.w;
        if (Slot >= 0.5) {
            float2 Uv = float2(0.5 + 0.5 * Local.x, 0.5 - 0.5 * Local.y);
            float2 UvDx =
                float2(0.5 * dot(PositionDx, Decal.RightAndTexture.xyz), -0.5 * dot(PositionDx, Decal.UpAndBanks.xyz));
            float2 UvDy =
                float2(0.5 * dot(PositionDy, Decal.RightAndTexture.xyz), -0.5 * dot(PositionDy, Decal.UpAndBanks.xyz));
            Texel = BindlessTextures[NonUniformResourceIndex(uint(Slot) - 1u)]
                .SampleGrad(Uv, UvDx * MipScale, UvDy * MipScale);
        }
        float Shape = saturate(Texel.a * Fade);
        float Coverage = Shape * saturate(Decal.ColorAndOpacity.a);
        float NewCoverage = Coverage + Blend.Coverage * (1.0 - Coverage);
        if (NewCoverage > 0.0) {
            Blend.Color = (Blend.Color * Blend.Coverage * (1.0 - Coverage) +
                           Texel.rgb * Decal.ColorAndOpacity.rgb * Coverage) /
                          NewCoverage;
        }
        Blend.Coverage = NewCoverage;
        float RoughnessCoverage = Shape * saturate(Decal.Params.y);
        float NewRoughnessWeight = RoughnessCoverage + Blend.RoughnessWeight * (1.0 - RoughnessCoverage);
        if (NewRoughnessWeight > 0.0) {
            Blend.Roughness = (Blend.Roughness * Blend.RoughnessWeight * (1.0 - RoughnessCoverage) +
                               Decal.Params.x * RoughnessCoverage) /
                              NewRoughnessWeight;
        }
        Blend.RoughnessWeight = NewRoughnessWeight;
        const float Wetness = Shape * Decal.CenterAndWetness.w;
        if (Wetness > Blend.Wetness) {
            Blend.Wetness = Wetness;
            // Standing water is level in the decal's plane, whatever the slope of the ground under it.
            Blend.WaterNormal = -normalize(Decal.Forward.xyz);
        }
    }
    return Blend;
}
