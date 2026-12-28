struct ToonRim {
    float3 Light;
    float Darkening;
};

// The bright edge where the depth behind falls away, and the dark one on the side in shade.
ToonRim EvaluateToonRim(GpuSceneGlobals Globals, GpuMaterialData Material, ToonSurface S, ToonControlSample Control,
                        float3 N, float3 ViewN, float2 ScreenUv, float ViewDepth, float DistanceScale, float RampLit) {
    ToonRim Rim = {float3(0.0, 0.0, 0.0), 0.0};
    float ViewNLength = length(ViewN.xy);
    if (ViewNLength > 1e-3) {
        float2 Direction = float2(ViewN.x, -ViewN.y) / ViewNLength;
        const float BackLit = saturate(dot(S.L, -S.V));
        const float BackLitSquared = BackLit * BackLit;
        float3 ViewL = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
        float2 ScreenL = float2(ViewL.x, -ViewL.y);
        float ScreenLLength = length(ScreenL);
        const float TowardLight = dot(Direction, ScreenL / max(ScreenLLength, 1e-4));
        // The edge swells where it faces the light and thins out around the form, like a brush stroke.
        float RimWidthScale = Control.SpecularAndRimMask * (1.0 + BackLitSquared) *
                              lerp(1.0, smoothstep(-0.9, 0.9, TowardLight) * 1.3, BackLitSquared);
        float2 Offset = Direction * (Globals.Toon.RimWidthPixels * RimWidthScale) * DistanceScale *
                        Globals.ViewportSizeAndInverse.zw;
        float SceneDepth = SampleToonSceneViewDepth(Globals, ScreenUv + Offset);
        float Threshold = Globals.Toon.RimDepthThresholdM * max(1.0, ViewDepth * 0.5);
        float FresnelRim = pow(1.0 - saturate(dot(N, S.V)), max(Globals.Toon.RimFresnelExponent, 0.25));
        float FresnelGate = lerp(0.35, 1.0, FresnelRim);
        float RimMask =
            smoothstep(Threshold * 0.5, Threshold * 1.5, SceneDepth - ViewDepth) *
            saturate(ViewNLength * 1.5) * FresnelGate;
        float SideScale = lerp(Globals.Toon.RimShadowSideScale, 1.0, RampLit);
        float Facing = smoothstep(-0.1 - 0.7 * BackLit, 0.5, TowardLight);
        float FacingMask = lerp(1.0, Facing, saturate(ScreenLLength * 2.0) * Globals.Toon.RimLightFacingBlend);
        // At a grazing angle a surface mirrors the light instead of taking its own color, so with the light behind,
        // black cloth gets as bright an edge as pale skin.
        const float SurfacePeak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
        const float3 SurfaceTint = lerp(S.BaseColor, ToonHighlightTint(S.BaseColor), 0.5) *
            lerp(Globals.Toon.RimBlackSurfaceScale, 1.0, smoothstep(0.02, 0.25, SurfacePeak));
        Rim.Light = Globals.Toon.RimColor * lerp(SurfaceTint, float3(1.0, 1.0, 1.0), BackLitSquared) *
                    ((1.0 + BackLitSquared) * Globals.Toon.RimStrength * RimMask * SideScale * FacingMask *
                     Material.GetRimScale());

        Rim.Darkening = saturate(RimMask * (1.0 - RampLit) * (1.0 - Facing * 0.7) * Globals.Toon.RimDarkStrength *
                                 Material.GetRimScale());
    }
    return Rim;
}
