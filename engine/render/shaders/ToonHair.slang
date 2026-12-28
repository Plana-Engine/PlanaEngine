float StrandNoise(float Strand) {
    const float Cell = floor(Strand);
    const float2 Ends = frac(sin((Cell + float2(0.0, 1.0)) * 78.233) * 43758.5453);
    return lerp(Ends.x, Ends.y, smoothstep(0.0, 1.0, Strand - Cell));
}

// Single hairs, lighter and darker than their lock, from -0.5 to 0.5. They fade out before a hair is thinner than a
// pixel.
float EvaluateFineStrand(GpuInstanceData Instance, ToonSurface S, float3 N, float3 FaceForward, float3 FaceRight) {
    const float3 HeadOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
    const float Around =
        atan2(dot(HeadOffset, FaceRight), dot(HeadOffset, FaceForward)) + dot(N, FaceRight) * 0.18;
    float Sum = 0.0;
    const float2 Scales = float2(60.0, 170.0);
    [unroll]
    for (uint Index = 0u; Index < 2u; ++Index) {
        const float Strand = Around * Scales[Index] + 1024.0;
        Sum += (StrandNoise(Strand) - 0.5) * (1.0 - smoothstep(0.3, 0.9, fwidth(Strand)));
    }
    return Sum * 0.5;
}

float3 EvaluateToonHairSpecular(GpuSceneGlobals Globals, GpuInstanceData Instance, ToonSurface S, float3 N, float3 H,
                                float NdotL, float RampLit, ToonControlSample Control, bool HasFaceFrame,
                                float3 FaceForward, float3 FaceRight) {
    float3 HeadUp = float3(0.0, 1.0, 0.0);
    float3 LocalStrand = HeadUp - N * N.y;
    LocalStrand = (dot(LocalStrand, LocalStrand) > 1e-4) ? normalize(LocalStrand) : normalize(S.B);
    float3 Strand = LocalStrand;
    float StrandShift = 0.0;
    float ToothLength = 0.0;
    float OnCrown = 0.0;
    float CrownEdge = 0.0;
    float Split = 0.0;
    float LengthBand = 0.0;

    if (HasFaceFrame) {
        HeadUp = normalize(cross(FaceRight, FaceForward));
        LocalStrand = HeadUp - N * dot(HeadUp, N);
        LocalStrand = (dot(LocalStrand, LocalStrand) > 1e-4) ? normalize(LocalStrand) : normalize(S.B);

        float3 HeadOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
        float3 EllipsoidOffset = HeadOffset - HeadUp * (dot(HeadOffset, HeadUp) * 0.18);
        float3 SphereNormal = (dot(EllipsoidOffset, EllipsoidOffset) > 1e-6) ? normalize(EllipsoidOffset) : N;
        float3 Meridian = HeadUp - SphereNormal * dot(HeadUp, SphereNormal);
        float3 SphericalStrand = (dot(Meridian, Meridian) > 1e-4) ? normalize(Meridian) : LocalStrand;
        Strand = normalize(lerp(LocalStrand, SphericalStrand, saturate(Globals.Toon.HairShineSphericalBlend)));

        Split = Globals.Toon.HairStrandSplit;
        // The normal bends the pattern along each modeled lock.
        const float Around = atan2(dot(HeadOffset, FaceRight), dot(HeadOffset, FaceForward)) +
                             dot(N - SphereNormal, FaceRight) * 0.18;
        const float Lock = StrandNoise(Around * 5.0 + 64.0);
        const float Tooth = 1.0 - abs(frac(Around * 12.0 + StrandNoise(Around * 6.0 + 256.0) * 0.9) * 2.0 - 1.0);
        StrandShift = (Lock - 0.5) * 0.04 * Split;
        CrownEdge = lerp(-0.08, 0.03, StrandNoise(Around * 7.0 + 32.0));
        OnCrown = smoothstep(0.0, 0.12, dot(SphereNormal, HeadUp)) *
                  smoothstep(0.14, 0.34, StrandNoise(Around * 5.0 + 512.0));
        ToothLength = 0.015 + 0.19 * Tooth * lerp(0.15, 1.0, StrandNoise(Around * 13.0 + 128.0));

        // Long hair hangs past the crown's ring, so it has a band of its own that slides with the light and the view.
        const float Radius = max(Instance.FaceCenterAndRadius.w, 1e-3);
        const float Along = length(HeadOffset) / Radius - 1.7 + dot(H, HeadUp) * 0.5;
        const float BesideFace = 1.0 - smoothstep(0.1, 0.5, dot(HeadOffset, FaceForward) / Radius);
        const float BandStart = CrownEdge * 2.0;
        const float BandEnd = 0.10 + ToothLength * 1.7;
        const float OfLock = lerp(0.4, 0.95, StrandNoise(Around * 5.0 + 512.0));
        LengthBand = BesideFace * OfLock * smoothstep(BandStart, BandStart + 0.10, Along) *
                     (1.0 - smoothstep(BandEnd - 0.05, BandEnd + 0.05, Along));
    }

    float ControlShift = Control.HasControlMap ? ((Control.SpecularSpread - 0.5) * 0.16) : 0.0;
    float3 HairHalf = normalize(lerp(H, S.V, saturate(Globals.Toon.HairShineViewLockBlend)));
    float3 T1 = normalize(Strand + N * (Globals.Toon.HairShineShiftRatio + ControlShift + StrandShift));
    float3 T2 = normalize(Strand + N * (Globals.Toon.HairSecondaryShineShiftRatio + ControlShift * 0.5));
    float TdotH1 = dot(T1, HairHalf);
    float TdotH2 = dot(T2, HairHalf);
    float Lobe1 = pow(sqrt(saturate(1.0 - TdotH1 * TdotH1)), max(Globals.Toon.HairShineExponent, 1.0)) *
                  smoothstep(-1.0, 0.0, TdotH1);
    float Lobe2 = pow(sqrt(saturate(1.0 - TdotH2 * TdotH2)), max(Globals.Toon.HairSecondaryShineExponent, 1.0));
    float AngelRing = smoothstep(0.20, 0.90, Lobe1);
    // Nearly even toward the crown and toothed toward the tips, where TdotH1 grows.
    const float ToothedBand =
        OnCrown * smoothstep(CrownEdge, CrownEdge + 0.02, TdotH1) *
        (1.0 - smoothstep(ToothLength - 0.015, ToothLength + 0.015, TdotH1));
    AngelRing = lerp(AngelRing, max(ToothedBand, LengthBand), Split);
    // The back hangs away from the light and shines with the sky.
    const float PolarityGate = max(lerp(0.30, 1.0, RampLit) * smoothstep(-0.25, 0.35, NdotL), 0.5 * LengthBand);
    return (ToonHighlightTint(S.BaseColor) * (AngelRing * Globals.Toon.HairShineStrength) +
            S.BaseColor * (Lobe2 * Globals.Toon.HairSecondaryShineStrength)) *
           (PolarityGate * Control.SpecularAndRimMask);
}
