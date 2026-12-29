struct FaceShade {
    float RampU;
    float FacesLight;
    float NoseLine;
    float CheekBlush;
};

static const float WidestSoftnessM = 0.006;

// The shade of a face comes from a painted or computed map of the angle at which each place turns dark.
FaceShade EvaluateFaceShade(GpuSceneGlobals Globals, GpuMaterialData Material, ToonSurface S, float3 FaceForward,
                            float3 FaceRight, float ModelScale, FaceShade Face, inout float3 DebugColor) {
    float3 FaceUp = normalize(cross(FaceRight, FaceForward));
    float3 Lh = S.L - FaceUp * dot(S.L, FaceUp);
    float LhLength = length(Lh);
    if (LhLength > 1e-3) {
        Lh /= LhLength;
        float FdotL = dot(FaceForward, Lh);
        float RdotL = dot(FaceRight, Lh);
        // Red for light from the left of the face, alpha for light from the right.
        const float4 SdfSides = TableTexture(Material.FaceSdfBindlessIndex).SampleLevel(S.Uv0, 0.0);
        const float Sdf = (RdotL <= 0.0) ? SdfSides.r : SdfSides.a;
        float Threshold = 1.0 - (FdotL * 0.5 + 0.5);
        // Where the edge moves fast with the light, the map changes slowly, and the same step in it is a wide blur.
        const float SdfPerM = max(abs(ddx(Sdf)) / max(length(ddx(S.CameraRelativePosition)), 1e-6),
                                  abs(ddy(Sdf)) / max(length(ddy(S.CameraRelativePosition)), 1e-6));
        const float Softness = max(Globals.Toon.FaceSdfSoftnessRatio, 1e-3);
        const float Soft = clamp(SdfPerM * WidestSoftnessM * ModelScale, 1e-3, Softness);
        // The ramp turns dark at about 0.4 of the way from shade to light: that place stays where it is.
        const float Edge = Threshold - 0.2 * Softness;
        const float SdfLit = smoothstep(Edge - 0.8 * Soft, Edge + 1.2 * Soft, Sdf);
        // A face is one form, so its shade is one color: 0.3 is in the first shade of the ramp.
        Face.RampU = lerp(Face.RampU, lerp(0.3, 1.0, SdfLit), saturate(LhLength * 1.5));
        // With the light behind the head the whole face is far side, like the neck. The ears and the side of the
        // head, which the map gives to the shade first (at 20 to 30 degrees), turn away from the light like any
        // other skin.
        const float FaceTurned = lerp(-0.1, 0.1, smoothstep(-0.95, -0.45, FdotL));
        const float IsFront = smoothstep(0.035, 0.065, Sdf);
        Face.FacesLight = lerp(Face.FacesLight, FaceTurned, IsFront * saturate(LhLength * 1.5));
        if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonFaceSdf) {
            DebugColor = float3(Face.RampU, Face.RampU, Face.RampU);
        }
    }
    if ((Material.ToonFlags & ToonFlagFaceFeatureMap) != 0u) {
        float4 FaceFeatures =
            TableTexture(Material.FaceSdfBindlessIndex)
                .SampleLevel(S.Uv0, 0.0);
        float NoseViewGate = smoothstep(0.20, 0.65, dot(FaceForward, S.V));
        Face.NoseLine = saturate(FaceFeatures.g) * NoseViewGate * saturate(Globals.Toon.FaceNoseLineStrength);
        Face.CheekBlush = saturate(FaceFeatures.b);
    }
    return Face;
}

// The shadow that the fringe throws on the face, from the depth of the hair a few pixels toward the light.
float EvaluateHairShadow(GpuSceneGlobals Globals, ToonSurface S, float2 ScreenUv, float ViewDepth, float DistanceScale,
                         float ModelScale, bool SceneDepthOk) {
    float3 Lv = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
    float LvLength = length(Lv.xy);
    if (LvLength > 1e-3) {
        float CoaxialFade = smoothstep(0.02, 0.15, LvLength);
        float2 Direction = float2(Lv.x, -Lv.y) / LvLength;
        float2 Offset =
            Direction * Globals.Toon.BangsShadowOffsetPixels * DistanceScale * Globals.ViewportSizeAndInverse.zw;
        float OccluderDepth = 0.0;
        if (SampleToonHairViewDepth(Globals, SceneDepthOk, ScreenUv + Offset, OccluderDepth)) {
            float Delta = ViewDepth - OccluderDepth;
            float MaxDepth = max(Globals.Toon.BangsShadowMaxDepthM * ModelScale, 0.02);
            float Occluded =
                smoothstep(0.004, 0.012, Delta) * (1.0 - smoothstep(MaxDepth * 0.8, MaxDepth, Delta));
            return Occluded * CoaxialFade * saturate(Globals.Toon.BangsShadowStrength);
        }
    }
    return 0.0;
}
