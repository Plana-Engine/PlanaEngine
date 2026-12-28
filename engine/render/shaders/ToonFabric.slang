// A stocking seen at a slant puts more thread in the way, so the skin shows in the middle of a leg and goes at its
// sides.
float3 SeeSkinThroughFabric(GpuMaterialData Material, float3 FabricColor, float NdotV) {
    const float Showing = pow(saturate(Material.SkinUnderFabric.a), 1.0 / max(NdotV, 0.1));
    return lerp(FabricColor, Material.SkinUnderFabric.rgb, Showing);
}

// The sheen, fibers and darker edges of cloth, by how rough it is.
void ShadeFabric(GpuSceneGlobals Globals, ToonSurface S, ToonControlSample Control, float3 N, float NdotL,
                 float RampLit, float FabricSmoothness, inout float3 Diffuse, inout float3 SurfaceColor) {
    float NdotV = saturate(dot(N, S.V));
    float SheenMask = Control.SpecularAndRimMask * Control.SubResponseMask;
    float CenterSheen = pow(NdotV, 3.0) * Globals.Toon.FabricSheenStrength * SheenMask;
    const float LookBlend = Globals.Toon.FabricRoughnessLookBlend;
    const float RoughOnly = lerp(1.0, 1.0 - FabricSmoothness, LookBlend);
    float EdgeDarken = 1.0 - saturate(pow(1.0 - NdotV, 2.2) * Globals.Toon.FabricRimDarkeningStrength *
                                      Control.SubResponseMask);
    const float FiberAngle = lerp(pow(NdotV, 3.0), 0.35 + 1.4 * pow(1.0 - NdotV, 2.0), LookBlend);
    const float Fiber = FiberAngle * Globals.Toon.FabricFiberRatio * SheenMask * RoughOnly;
    Diffuse = (Diffuse + SurfaceColor * (CenterSheen * lerp(0.40, 1.0, RampLit)) +
               Fiber * smoothstep(-0.4, 1.0, NdotL)) * EdgeDarken;
    SurfaceColor += Fiber;
    // Light on black pile is weak but wide, so a matte black part shows its form where a glossy one stays deep.
    const float Darkness = 1.0 - smoothstep(0.012, 0.075, max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b)));
    const float Pile = Darkness * RoughOnly * Globals.Toon.FabricSheenStrength;
    Diffuse *= 1.0 + Pile * 2.4 * smoothstep(-0.2, 0.9, NdotL);
    SurfaceColor *= 1.0 + Pile * 0.8;
    Diffuse *= 1.0 + Darkness * FabricSmoothness * LookBlend * 0.5 * RampLit;
}

// How much more a fold turns the cloth toward the light; below 0 where it lies in shade.
float ShadeFold(ToonSurface S, uint Fabric, float FabricSmoothness) {
    if (Fabric == FabricStocking) {
        return 0.0;
    }
    const float Turn = dot(S.FoldSlope, S.L);
    // Rough cloth takes no bright patches from its folds, only shade.
    const float RoughBrightening = (Fabric == FabricKnit) ? 0.2 : 0.6;
    return Turn * ((Turn > 0.0) ? lerp(RoughBrightening, 1.0, FabricSmoothness) : 1.0) - 0.35 * S.FoldDepth;
}

// The creases of a stocking are so fine that the hard step of the ramp tears them into blots. The thread lies denser in
// them, so they are softly darker.
float ShadeStockingFold(ToonSurface S) {
    return clamp(1.0 + 0.9 * dot(S.FoldSlope, S.L) - 0.7 * S.FoldDepth, 0.3, 1.3);
}

// Glossy cloth shines softly along its folds, in its own color.
float3 EvaluateFabricShine(GpuSceneGlobals Globals, ToonSurface S, float FabricSmoothness, float RampLit) {
    const float3 FoldN = normalize(lerp(S.GeomN, S.N, 0.6));
    const float TowardLight = dot(FoldN, normalize(S.V + S.L * 0.6));
    const float Shine =
        0.55 * smoothstep(0.88, 0.96, TowardLight) + 0.45 * smoothstep(0.962, 0.974, TowardLight);
    const float Peak = max(max(S.BaseColor.r, S.BaseColor.g), max(S.BaseColor.b, 0.02));
    const float3 Tint = lerp(ToonHighlightTint(S.BaseColor), S.BaseColor / Peak, 0.6);
    // On black cloth nothing but the sky in its folds shows them.
    const float3 TowardSky = normalize(float3(0.0, 1.0, 0.0) + 0.6 * S.V);
    const float SkyShine = 0.05 * smoothstep(0.02, 0.35, dot(S.FoldSlope, TowardSky));
    return Tint * (FabricSmoothness *
                   (Shine * Globals.Toon.FabricSheenStrength * lerp(0.08, 0.30, RampLit) + SkyShine));
}
