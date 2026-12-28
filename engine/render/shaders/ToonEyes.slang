struct EyeSurface {
    float2 Uv0;
    float2 OnIris;
    float3 V;
    float3 T;
    float3 B;
    float3 N;
};

// How far the line of sight moves sideways for each unit it goes into the eye.
float2 FindLookSlope(GpuInstanceData Instance, float3 V) {
    const float3 FaceForward = normalize(Instance.FaceForward.xyz);
    const float3 FaceRight = normalize(Instance.FaceRight.xyz);
    return float2(dot(V, FaceRight), dot(V, cross(FaceRight, FaceForward))) / max(dot(V, FaceForward), 0.35);
}

struct EyeLook {
    float PupilScale;
    float Catchlight;
    float Tremble;
};

EyeLook UnpackEyeLook(GpuInstanceData Instance) {
    const uint Packed = uint(Instance.FaceRight.w);
    EyeLook Look;
    Look.PupilScale = max(float(Packed & 255u) / 128.0, 0.25);
    Look.Catchlight = float((Packed >> 8u) & 255u) / 255.0;
    Look.Tremble = float(Packed >> 16u) / 255.0;
    return Look;
}

// The iris is a bowl: its middle lies deeper than its rim. The pupil grows or shrinks and leaves the rim in place.
float2 FindBowlOffset(float2 OnIris, float2 LookSlope, float PupilScale) {
    const float2 Seen = OnIris * lerp(1.0 / PupilScale, 1.0, smoothstep(0.0, 0.85, length(OnIris)));
    return Seen - OnIris - LookSlope * 0.28 * saturate(1.0 - dot(Seen, Seen));
}

float2 ComputeEyeParallaxOffset(GpuSceneGlobals Globals, GpuMaterialData Material, GpuInstanceData Instance,
                                EyeSurface Eye) {
    const float4 IrisSlope = float4(ddx(Eye.OnIris), ddy(Eye.OnIris));
    const float4 UvSlope = float4(ddx(Eye.Uv0), ddy(Eye.Uv0));
    if (Material.ShadingModel != ShadingModelToon || Material.PartRole != PartRoleEye ||
        (Material.ToonFlags & ToonFlagEyeParallax) == 0u) {
        return float2(0.0, 0.0);
    }
    const float3 Vt = float3(dot(Eye.V, Eye.T), dot(Eye.V, Eye.B), dot(Eye.V, Eye.N));
    const float2 FlatOffset = -Vt.xy / max(Vt.z, 0.35) * Globals.Toon.EyeParallaxDepthUv;
    const float Determinant = IrisSlope.x * IrisSlope.w - IrisSlope.y * IrisSlope.z;
    if (Instance.FaceCenterAndRadius.w <= 0.0 || abs(Determinant) < 1e-12) {
        return FlatOffset;
    }
    const float2 Offset = FindBowlOffset(Eye.OnIris, FindLookSlope(Instance, Eye.V),
                                         UnpackEyeLook(Instance).PupilScale);
    const float2 Pixels = float2(Offset.x * IrisSlope.w - Offset.y * IrisSlope.z,
                                 Offset.y * IrisSlope.x - Offset.x * IrisSlope.y) / Determinant;
    return lerp(FlatOffset, UvSlope.xy * Pixels.x + UvSlope.zw * Pixels.y, Globals.Toon.EyeLayersBlend);
}

bool IsBehindLid(GpuSceneGlobals Globals, float3 CameraRelativePosition, float ModelScale) {
    const float3 View = mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).xyz;
    const float Aspect = Globals.ViewportSizeAndInverse.x * Globals.ViewportSizeAndInverse.w;
    const float HalfHeight = Globals.CameraParams.z * (Globals.CameraOrthographic != 0u ? 1.0 : -View.z);
    const float2 Uv = 0.5 + 0.5 * float2(View.x / Aspect, -View.y) / HalfHeight;
    const float LidDeviceDepth =
        Lighting.ToonLidDepth.SampleLevel(Lighting.NearestClamp, saturate(Uv), 0.0).r;
    const float Gap = -View.z - LinearizeSceneDepth(Globals, LidDeviceDepth);
    return Gap > 0.0015 * ModelScale && Gap < 0.022 * ModelScale;
}

float TraceLidShade(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 ToLid, float ModelScale) {
    const int Steps = 12;
    for (int Step = 1; Step <= Steps; ++Step) {
        float Open = float(Step - 1) / float(Steps);
        float Covered = float(Step) / float(Steps);
        if (!IsBehindLid(Globals, CameraRelativePosition + ToLid * Covered, ModelScale)) {
            continue;
        }
        for (int Halving = 0; Halving < 3; ++Halving) {
            const float Middle = 0.5 * (Open + Covered);
            if (IsBehindLid(Globals, CameraRelativePosition + ToLid * Middle, ModelScale)) {
                Covered = Middle;
            } else {
                Open = Middle;
            }
        }
        return smoothstep(0.0, 0.75, 1.0 - Covered);
    }
    return 0.0;
}

// How much the lid and lashes shade the eye below them, from the depth of the face without its
// hair and eyes, so it follows a blink. Rays side by side blend pointed lashes into one soft edge.
float EvaluateLidShade(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 ToLid, float3 FaceRight,
                       float ModelScale) {
    float Shade = 0.0;
    for (int Ray = -2; Ray <= 2; ++Ray) {
        const float3 Aside = FaceRight * (float(Ray) * 0.0014 * ModelScale);
        Shade += TraceLidShade(Globals, CameraRelativePosition, ToLid + Aside, ModelScale) * (3.0 - abs(float(Ray)));
    }
    return Shade / 9.0;
}

float EvaluateToonSeeThroughFade(GpuSceneGlobals Globals, GpuInstanceData Instance, float2 FragmentCoordinate,
                                 float3 CameraRelativePosition) {
    float FacingFade = 1.0;
    float ModelScale = 1.0;
    if (Instance.FaceCenterAndRadius.w > 0.0) {
        ModelScale = clamp(Instance.FaceCenterAndRadius.w / 0.13, 0.4, 2.5);
        float3 FaceForward = normalize(Instance.FaceForward.xyz);
        float3 FaceRight = normalize(Instance.FaceRight.xyz);
        float3 FaceUp = normalize(cross(FaceRight, FaceForward));
        float3 ToCamera = normalize(Globals.ShadingEyePosition.xyz - Instance.FaceCenterAndRadius.xyz);

        float3 HorizontalView = ToCamera - FaceUp * dot(ToCamera, FaceUp);
        float HorizontalLengthSquared = dot(HorizontalView, HorizontalView);
        float CosTheta = (HorizontalLengthSquared > 1e-6)
                             ? dot(FaceForward, HorizontalView * rsqrt(HorizontalLengthSquared))
                             : 1.0;

        float3 VerticalView = ToCamera - FaceRight * dot(ToCamera, FaceRight);
        float VerticalLengthSquared = dot(VerticalView, VerticalView);
        float CosPhi = (VerticalLengthSquared > 1e-6)
                           ? dot(FaceForward, VerticalView * rsqrt(VerticalLengthSquared))
                           : 1.0;

        float HorizontalSpan = max(Globals.Toon.SeeThroughHorizontalCosineSpan, 1e-3);
        float VerticalSpan = max(Globals.Toon.SeeThroughVerticalCosineSpan, 1e-3);
        float HorizontalFade = 1.0 - saturate((1.0 - max(0.0, CosTheta)) / HorizontalSpan);
        float VerticalFade = 1.0 - saturate((1.0 - max(0.0, CosPhi)) / VerticalSpan);
        float Combined = min(HorizontalFade, VerticalFade);
        FacingFade = Combined * Combined * (3.0 - 2.0 * Combined);
    }

    float DepthGate = 1.0;
    if (Globals.HasToonHairDepth != 0u) {
        float2 ScreenUv = FragmentCoordinate * Globals.ViewportSizeAndInverse.zw;
        float HairDeviceDepth =
            Lighting.ToonHairDepth
                .SampleLevel(Lighting.NearestClamp, saturate(ScreenUv), 0.0)
                .r;
        if (HairDeviceDepth < 0.99999) {
            float HairViewDepth = LinearizeSceneDepth(Globals, HairDeviceDepth);
            float EyeViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
            float DepthGap = EyeViewDepth - HairViewDepth;
            float MaxGap = max(Globals.Toon.SeeThroughMaxDepthM * ModelScale, 0.02);
            DepthGate = smoothstep(-0.006, 0.0, DepthGap) * (1.0 - smoothstep(MaxGap * 0.75, MaxGap, DepthGap));
        } else {
            DepthGate = 0.0;
        }
    }
    if (Globals.HasToonFaceDepth != 0u) {
        float2 FaceUv = FragmentCoordinate * Globals.ViewportSizeAndInverse.zw;
        float FaceDeviceDepth =
            Lighting.ToonFaceDepth.SampleLevel(Lighting.NearestClamp, FaceUv, 0.0).r;
        if (FaceDeviceDepth < 0.99999) {
            float FaceViewDepth = LinearizeSceneDepth(Globals, FaceDeviceDepth);
            float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
            DepthGate *= (ViewDepth <= FaceViewDepth + 0.0008 * ModelScale) ? 1.0 : 0.0;
        }
    }
    return FacingFade * DepthGate;
}

// The wet surface mirrors the sky as a tilted oval. Red bends less than blue, so its rim is warm.
float3 EvaluateCatchlight(float2 FromMiddle, float2 Radii) {
    const float2 Tilted = float2(FromMiddle.x * 0.90 + FromMiddle.y * 0.44, FromMiddle.y * 0.90 - FromMiddle.x * 0.44);
    const float Edge = length(Tilted / Radii);
    return 1.0 - smoothstep(float3(1.00, 0.93, 0.86), float3(1.14, 1.03, 0.96), float3(Edge, Edge, Edge));
}

// The painted eye seen as a glass bead: dark under the lid, light gathered across from the sun, the sky on its wet
// surface.
float3 EvaluateEyeLayers(GpuSceneGlobals Globals, GpuInstanceData Instance, ToonSurface S, bool IsIris,
                         bool HasPaintedHighlights, float ModelScale) {
    const float3 FaceForward = normalize(Instance.FaceForward.xyz);
    const float3 FaceRight = normalize(Instance.FaceRight.xyz);
    const float LightSide = dot(S.L, FaceRight);
    float LidShade = 0.0;
    if (HasPaintedHighlights && !IsIris) {
        return S.BaseColor;
    }
    if (Globals.HasToonLidDepth != 0u) {
        const float3 ToLid = cross(FaceRight, FaceForward) + FaceRight * clamp(LightSide, -0.6, 0.6);
        LidShade = EvaluateLidShade(Globals, S.CameraRelativePosition, ToLid * (0.0080 * ModelScale), FaceRight,
                                    ModelScale);
    }
    float3 Color = S.BaseColor;
    float3 Glow = float3(0.0, 0.0, 0.0);
    float3 Catchlight = float3(0.0, 0.0, 0.0);
    if (IsIris) {
        const float2 LookSlope = FindLookSlope(Instance, S.V);
        const EyeLook Look = UnpackEyeLook(Instance);
        const float2 Deep = S.OnIris + FindBowlOffset(S.OnIris, LookSlope, Look.PupilScale);
        const float Inside = 1.0 - smoothstep(0.80, 0.90, length(S.OnIris));
        Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.40, 0.26, 0.55), smoothstep(-0.2, 0.75, Deep.y) * Inside);

        const float2 Gather = float2(-0.34 * clamp(LightSide * 1.6, -1.0, 1.0), -0.50);
        const float2 FromGather = (Deep - Gather) / float2(0.62, 0.40);
        const float Angle = atan2(Deep.y, Deep.x);
        const float Threads = lerp(0.55, 1.45, StrandNoise(Angle * 9.0 + 40.0)) *
                              lerp(0.75, 1.25, StrandNoise(Angle * 23.0 + 90.0));
        const float Peak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
        const float3 Pure = pow(S.BaseColor / max(Peak, 1e-3), float3(1.8, 1.8, 1.8));
        Glow = (Pure + 0.12) * (smoothstep(0.01, 0.25, Peak) * exp(-dot(FromGather, FromGather)) * Inside *
                       lerp(1.0, Threads, smoothstep(0.15, 0.55, length(Deep))));

        const float Time = Globals.PatternOriginAndTime.w;
        const float2 Shiver = float2(sin(Time * 41.0) + 0.6 * sin(Time * 67.0), sin(Time * 53.0)) * Look.Tremble;
        const float2 OnCornea = S.OnIris + LookSlope * float2(0.10, 0.35) + Shiver * 0.022;
        const float Swell = 1.0 + 0.35 * Look.Tremble + 0.05 * Shiver.y;
        const float2 Catch = float2(0.42 * LightSide * rsqrt(LightSide * LightSide + 0.01), 0.42);
        Catchlight = EvaluateCatchlight(OnCornea - Catch, float2(0.27, 0.21) * Swell) +
                     EvaluateCatchlight(OnCornea + Catch * float2(0.45, 1.25), float2(0.09, 0.07) * Swell * Swell);
        Catchlight *= HasPaintedHighlights ? 0.0 : Look.Catchlight;
        Glow *= lerp(0.15, 1.0, Look.Catchlight);
        Color *= lerp(0.65, 1.0, Look.Catchlight);
    }
    Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.60, 0.55, 0.76), LidShade);
    return Color + Glow * (1.0 - 0.6 * LidShade) + Catchlight;
}
