struct ToonSurface {
    float3 BaseColor;
    float3 ShadeTextureColor;
    float3 Emissive;
    float3 N;
    float3 GeomN;
    float3 T;
    float3 B;
    float3 V;
    float3 L;
    float3 KeyRadiance;
    float3 CameraRelativePosition;
    float2 Uv0;
    float2 OnIris;
    float2 FragmentCoordinate;
    float Roughness;
    float Metallic;
    float Ao;
    float ScreenAo;
    float ContactShadow;
    bool AllowSceneDepth;
};

struct ToonControlSample {
    float SpecularAndRimMask;
    float LitBias;
    float SpecularSpread;
    float SubResponseMask;
    bool HasControlMap;
};

ToonControlSample SampleToonControl(GpuMaterialData Material, float2 Uv, float MipBias) {
    ToonControlSample Control;
    Control.SpecularAndRimMask = 1.0;
    Control.LitBias = 0.5;
    Control.SpecularSpread = 0.5;
    Control.SubResponseMask = 1.0;
    Control.HasControlMap = Material.ToonControlBindlessIndex != 0xFFFFFFFFu;
    if (Control.HasControlMap) {
        float4 Sampled = TableTexture(Material.ToonControlBindlessIndex)
            .SampleBias(Uv, MipBias);
        Control.SpecularAndRimMask = saturate(Sampled.r);
        Control.LitBias = saturate(Sampled.g);
        Control.SpecularSpread = saturate(Sampled.b);
        Control.SubResponseMask = saturate(Sampled.a);
    }
    return Control;
}

float SampleToonSceneViewDepth(GpuSceneGlobals Globals, float2 Uv) {
    float DeviceDepth =
        Lighting.PrepassDepth
            .SampleLevel(Lighting.NearestClamp, saturate(Uv), 0.0)
            .r;
    return LinearizeSceneDepth(Globals, DeviceDepth);
}

bool SampleToonHairViewDepth(GpuSceneGlobals Globals, bool SceneDepthOk, float2 Uv, out float OutViewDepth) {
    OutViewDepth = 0.0;
    if (Uv.x < 0.0 || Uv.x > 1.0 || Uv.y < 0.0 || Uv.y > 1.0) {
        return false;
    }
    if (Globals.HasToonHairDepth != 0u) {
        float HairDeviceDepth =
            Lighting.ToonHairDepth
                .SampleLevel(Lighting.NearestClamp, Uv, 0.0)
                .r;
        if (HairDeviceDepth >= 0.99999) {
            return false;
        }
        OutViewDepth = LinearizeSceneDepth(Globals, HairDeviceDepth);
        return true;
    }
    if (!SceneDepthOk) {
        return false;
    }
    float SceneDeviceDepth =
        Lighting.PrepassDepth
            .SampleLevel(Lighting.NearestClamp, Uv, 0.0)
            .r;
    if (SceneDeviceDepth >= 0.99999) {
        return false;
    }
    OutViewDepth = LinearizeSceneDepth(Globals, SceneDeviceDepth);
    return true;
}

float ComputeToonFovScale(GpuSceneGlobals Globals) {
    const float ReferenceHalfFovSlope = 0.41421356;
    if (Globals.CameraOrthographic != 0u) {
        return 1.0;
    }
    return clamp(ReferenceHalfFovSlope / max(Globals.CameraParams.z, 0.05), 0.35, 3.0);
}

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
    const float2 FlatOffset = -Vt.xy / max(Vt.z, 0.35) * Globals.ToonEyeParams.x;
    const float Determinant = IrisSlope.x * IrisSlope.w - IrisSlope.y * IrisSlope.z;
    if (Instance.FaceCenterAndRadius.w <= 0.0 || abs(Determinant) < 1e-12) {
        return FlatOffset;
    }
    const float2 Offset = FindBowlOffset(Eye.OnIris, FindLookSlope(Instance, Eye.V),
                                         UnpackEyeLook(Instance).PupilScale);
    const float2 Pixels = float2(Offset.x * IrisSlope.w - Offset.y * IrisSlope.z,
                                 Offset.y * IrisSlope.x - Offset.x * IrisSlope.y) / Determinant;
    return lerp(FlatOffset, UvSlope.xy * Pixels.x + UvSlope.zw * Pixels.y, Globals.GetEyeLayersBlend());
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

        float HorizontalSpan = max(Globals.GetSeeThroughHorizontalCosSpan(), 1e-3);
        float VerticalSpan = max(Globals.GetSeeThroughVerticalCosSpan(), 1e-3);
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
            float MaxGap = max(Globals.GetSeeThroughMaxDepthM() * ModelScale, 0.02);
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

float StrandNoise(float Strand) {
    const float Cell = floor(Strand);
    const float2 Ends = frac(sin((Cell + float2(0.0, 1.0)) * 78.233) * 43758.5453);
    return lerp(Ends.x, Ends.y, smoothstep(0.0, 1.0, Strand - Cell));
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
        Strand = normalize(lerp(LocalStrand, SphericalStrand, saturate(Globals.ToonHairSpecularParams.w)));

        Split = Globals.GetHairSpecularStrandSplit();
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
    float3 HairHalf = normalize(lerp(H, S.V, saturate(Globals.ToonHairSpecularParams2.w)));
    float3 T1 = normalize(Strand + N * (Globals.ToonHairSpecularParams.z + ControlShift + StrandShift));
    float3 T2 = normalize(Strand + N * (Globals.ToonHairSpecularParams2.z + ControlShift * 0.5));
    float TdotH1 = dot(T1, HairHalf);
    float TdotH2 = dot(T2, HairHalf);
    float Lobe1 = pow(sqrt(saturate(1.0 - TdotH1 * TdotH1)), max(Globals.ToonHairSpecularParams.y, 1.0)) *
                  smoothstep(-1.0, 0.0, TdotH1);
    float Lobe2 = pow(sqrt(saturate(1.0 - TdotH2 * TdotH2)), max(Globals.ToonHairSpecularParams2.y, 1.0));
    float AngelRing = smoothstep(0.20, 0.90, Lobe1);
    // Nearly even toward the crown and toothed toward the tips, where TdotH1 grows.
    const float ToothedBand =
        OnCrown * smoothstep(CrownEdge, CrownEdge + 0.02, TdotH1) *
        (1.0 - smoothstep(ToothLength - 0.015, ToothLength + 0.015, TdotH1));
    AngelRing = lerp(AngelRing, max(ToothedBand, LengthBand), Split);
    // The back hangs away from the light and shines with the sky.
    const float PolarityGate = max(lerp(0.30, 1.0, RampLit) * smoothstep(-0.25, 0.35, NdotL), 0.5 * LengthBand);
    return (ToonHighlightTint(S.BaseColor) * (AngelRing * Globals.ToonHairSpecularParams.x) +
            S.BaseColor * (Lobe2 * Globals.ToonHairSpecularParams2.x)) *
           (PolarityGate * Control.SpecularAndRimMask);
}

float3 SampleToonIrradiance(GpuSceneGlobals Globals, ProbeBlend Probes, float3 P, float3 V, float3 Direction) {
    float3 OutsideVolumes = SampleBlendedIrradiance(Globals, Probes, Direction);
    return BlendGiIrradiance(Globals, P, Direction, V, length(P), OutsideVolumes);
}

float SceneExposure(GpuSceneGlobals Globals) {
    return max(Scene.Exposure[0], 1e-4);
}

// Element 1 is the exposed light the tone mapper shows as display white (ExposureAdaptationPass writes both).
float ToonLightMax(GpuSceneGlobals Globals) {
    const float DisplayWhiteLight = Scene.Exposure[1];
    return Globals.ToonLightLimitParams.x * DisplayWhiteLight / SceneExposure(Globals);
}

// Blue light turns skin gray, so skin gets back a share of the red and green that a cool light lacks.
float3 WarmCoolLight(float3 Light, float Share) {
    return Light + max(Light.b - Light.rgb, 0.0) * float3(1.0, 0.6, 0.0) * Share;
}

// A stocking seen at a slant puts more thread in the way, so the skin shows in the middle of a leg and goes at its
// sides.
float3 SeeSkinThroughFabric(GpuMaterialData Material, float3 FabricColor, float NdotV) {
    const float Showing = pow(saturate(Material.SkinUnderFabric.a), 1.0 / max(NdotV, 0.1));
    return lerp(FabricColor, Material.SkinUnderFabric.rgb, Showing);
}

// The shade color of a body part's ramp: just past the edge of the light at 0.5, and darkest at 0.
float3 SampleToonShadowTint(GpuSceneGlobals Globals, uint Role, float RampU) {
    if (Globals.HasToonRampAtlas == 0u) {
        return lerp(float3(0.40, 0.38, 0.55), float3(0.62, 0.60, 0.72), smoothstep(0.10, 0.26, RampU));
    }
    const float RowV = (float(min(Role, 7u)) + 8.5) / 24.0;
    return Lighting.ToonRampAtlas
        .SampleLevel(Lighting.LinearClamp, float2(RampU, RowV), 0.0)
        .rgb;
}

float3 EvaluateToonShading(GpuSceneGlobals Globals, GpuInstanceData Instance, GpuMaterialData Material,
                           ToonSurface S, float CastShadow, out float3 DebugColor) {
    DebugColor = float3(0.0, 0.0, 0.0);
    const uint Role = Material.PartRole;
    const bool HasFaceFrame = Instance.FaceCenterAndRadius.w > 0.0;
    const bool IsFaceLike = (Role == PartRoleFace || Role == PartRoleBrow || Role == PartRoleEye);
    const float ModelScale = HasFaceFrame ? clamp(Instance.FaceCenterAndRadius.w / 0.13, 0.4, 2.5) : 1.0;

    ToonControlSample Control = SampleToonControl(Material, S.Uv0, Globals.MaterialMipBias);

    float3 SunRadiance = S.KeyRadiance;

    float3 N = S.N;
    if (Material.SkinUnderFabric.a > 0.0) {
        const float NdotV = saturate(dot(N, S.V));
        S.BaseColor = SeeSkinThroughFabric(Material, S.BaseColor, NdotV);
        S.ShadeTextureColor = SeeSkinThroughFabric(Material, S.ShadeTextureColor, NdotV);
    }
    float3 FaceForward = float3(0.0, 0.0, -1.0);
    float3 FaceRight = float3(1.0, 0.0, 0.0);
    if (HasFaceFrame) {
        FaceForward = normalize(Instance.FaceForward.xyz);
        FaceRight = normalize(Instance.FaceRight.xyz);
        if (IsFaceLike || Role == PartRoleHair) {
            float3 SphereOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
            float SphereOffsetLength = length(SphereOffset);
            if (SphereOffsetLength > 1e-4) {
                const float Radius = Instance.FaceCenterAndRadius.w;
                const float OnHead = 1.0 - smoothstep(Radius * 1.3, Radius * 2.6, SphereOffsetLength);
                const float Blend = IsFaceLike ? saturate(Globals.GetFaceSphericalNormalBlend())
                                               : Globals.GetHairSphericalNormalBlend() * OnHead;
                N = normalize(lerp(N, SphereOffset / SphereOffsetLength, Blend));
            }
        }
    }

    const bool IsFabric = (Material.ToonFlags & ToonFlagFabricSheen) != 0u && !IsFaceLike;
    const float FabricSmoothness = 1.0 - smoothstep(0.35, 0.8, S.Roughness);
    if (IsFabric) {
        // Through the hard step of the ramp, fine folds on glossy cloth tear the shade into blots.
        N = normalize(lerp(N, S.GeomN, 0.85 * FabricSmoothness));
    }

    float NdotL = dot(N, S.L);
    float BaseRampU = saturate(NdotL * 0.5 + 0.5 + Material.ShadingShift * 0.5);
    if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonFaceSdf && Role == PartRoleFace) {
        DebugColor = float3(0.0, 0.0, BaseRampU);
    }

    // How far the surface faces the light, without the shade settings that move a material's ramp.
    float FacesLight = NdotL;
    if (IsFaceLike && HasFaceFrame) {
        // A face turns dark from one side to the other and never from the chin up, so the light's height is left out.
        const float3 FaceUp = normalize(cross(FaceRight, FaceForward));
        const float3 LevelL = S.L - FaceUp * dot(S.L, FaceUp);
        const float LevelLength = length(LevelL);
        FacesLight = lerp(1.0, dot(N, LevelL / max(LevelLength, 1e-3)), saturate(LevelLength * 1.5));
    }

    float NoseLineMask = 0.0;
    float CheekBlushMask = 0.0;
    if (Role == PartRoleFace && HasFaceFrame && Material.FaceSdfBindlessIndex != 0xFFFFFFFFu) {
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
            float Soft = max(Globals.GetFaceSdfSoftness(), 1e-3);
            float SdfLit = smoothstep(Threshold - Soft, Threshold + Soft, Sdf);
            // A face is one form, so its shade is one color: 0.3 is in the first shade of the ramp.
            BaseRampU = lerp(BaseRampU, lerp(0.3, 1.0, SdfLit), saturate(LhLength * 1.5));
            // With the light behind the head the whole face is far side, like the neck. The ears and the side of the
            // head, which the map gives to the shade first (at 20 to 30 degrees), turn away from the light like any
            // other skin.
            const float FaceTurned = lerp(-0.1, 0.1, smoothstep(-0.95, -0.45, FdotL));
            const float IsFront = smoothstep(0.035, 0.065, Sdf);
            FacesLight = lerp(FacesLight, FaceTurned, IsFront * saturate(LhLength * 1.5));
            if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonFaceSdf) {
                DebugColor = float3(BaseRampU, BaseRampU, BaseRampU);
            }
        }
        if ((Material.ToonFlags & ToonFlagFaceFeatureMap) != 0u) {
            float4 FaceFeatures =
                TableTexture(Material.FaceSdfBindlessIndex)
                    .SampleLevel(S.Uv0, 0.0);
            float NoseViewGate = smoothstep(0.20, 0.65, dot(FaceForward, S.V));
            NoseLineMask = saturate(FaceFeatures.g) * NoseViewGate * saturate(Globals.GetFaceNoseLineStrength());
            CheekBlushMask = saturate(FaceFeatures.b);
        }
    }

    float PermanentShadow = 1.0;
    float HighlightProtect = 0.0;
    if (Control.HasControlMap && !IsFaceLike) {
        BaseRampU = saturate(BaseRampU + (Control.LitBias - 0.5) * 0.85);
        PermanentShadow = smoothstep(0.02, 0.08, Control.LitBias);
        HighlightProtect = smoothstep(0.92, 0.98, Control.LitBias);
    }

    const float ShadowScale = saturate(Material.GetShadowScale());
    const float KeyVisibility = lerp(1.0, CastShadow, ShadowScale);
    const float Shadow = IsFaceLike ? 1.0 : lerp(1.0, S.ContactShadow, ShadowScale);

    float ViewDepth = -mul(Globals.CameraRelativeView, float4(S.CameraRelativePosition, 1.0)).z;
    float2 InverseViewport = Globals.ViewportSizeAndInverse.zw;
    float2 ScreenUv = S.FragmentCoordinate * InverseViewport;
    float FovScale = ComputeToonFovScale(Globals);
    float DistanceScale = clamp((2.0 / max(ViewDepth, 0.05)) * FovScale * ModelScale, 0.2, 3.0);
    bool SceneDepthOk = S.AllowSceneDepth && Globals.HasPrepassDepth != 0u;
    bool HairDepthAvailable = Globals.HasToonHairDepth != 0u || SceneDepthOk;

    float HairShadow = 0.0;
    if (HairDepthAvailable && Role == PartRoleFace && Globals.ToonHairShadowParams.w > 0.5) {
        float3 Lv = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
        float LvLength = length(Lv.xy);
        if (LvLength > 1e-3) {
            float CoaxialFade = smoothstep(0.02, 0.15, LvLength);
            float2 Direction = float2(Lv.x, -Lv.y) / LvLength;
            float2 Offset = Direction * Globals.ToonHairShadowParams.x * DistanceScale * InverseViewport;
            float OccluderDepth = 0.0;
            if (SampleToonHairViewDepth(Globals, SceneDepthOk, ScreenUv + Offset, OccluderDepth)) {
                float Delta = ViewDepth - OccluderDepth;
                float MaxDepth = max(Globals.ToonHairShadowParams.z * ModelScale, 0.02);
                float Occluded =
                    smoothstep(0.004, 0.012, Delta) * (1.0 - smoothstep(MaxDepth * 0.8, MaxDepth, Delta));
                HairShadow = Occluded * CoaxialFade * saturate(Globals.ToonHairShadowParams.y);
            }
        }
    }

    float EffectiveShadow = lerp(Shadow, 1.0, HighlightProtect);
    // The contact shadow fades with distance. Put through the hard step of the ramp, the fade becomes a ragged line,
    // so it dims what the ramp gives instead.
    float FormRampU = BaseRampU * (1.0 - HairShadow) * PermanentShadow;
    float PrimaryRampU = FormRampU * EffectiveShadow;
    float SecondaryRampU = BaseRampU * PermanentShadow;

    if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonRamp) {
        DebugColor = float3(PrimaryRampU, PrimaryRampU, SecondaryRampU);
    } else if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonShadow) {
        float BangsLit = Shadow * (1.0 - HairShadow);
        DebugColor = float3(KeyVisibility * Shadow, KeyVisibility * BangsLit, KeyVisibility * BangsLit);
    }

    const float RoughFabric = IsFabric ? Globals.GetFabricRoughnessLookBlend() * (1.0 - FabricSmoothness) : 0.0;

    float RampLit = smoothstep(0.45, 0.55, FormRampU);
    float3 BaseTint = float3(1.0, 1.0, 1.0);
    float3 HighlightTint = float3(1.0, 1.0, 1.0);
    float FirstShade = smoothstep(0.10, 0.26, SecondaryRampU);
    if (Globals.HasToonRampAtlas != 0u) {
        const float RowIndex = float(min(Role, 7u));
        const float4 PrimaryBand = Lighting.ToonRampAtlas.SampleLevel(Lighting.LinearClamp,
            float2(FormRampU, (RowIndex + 0.5) / 24.0), 0.0);
        RampLit = PrimaryBand.a;
        BaseTint = PrimaryBand.rgb;
        FirstShade = Lighting.ToonRampAtlas.SampleLevel(Lighting.LinearClamp,
            float2(SecondaryRampU, (RowIndex + 8.5) / 24.0), 0.0).a;
        HighlightTint = Lighting.ToonRampAtlas.SampleLevel(Lighting.LinearClamp,
            float2(0.5, (RowIndex + 16.5) / 24.0), 0.0).rgb;
    }
    // A hard shade edge reads as gloss, so rough cloth gets a wide one.
    RampLit = lerp(RampLit, smoothstep(0.15, 0.85, FormRampU), RoughFabric) * EffectiveShadow;
    float3 RampTint = lerp(SampleToonShadowTint(Globals, Role, SecondaryRampU), float3(1.0, 1.0, 1.0), RampLit);
    if (Material.RampBindlessIndex != 0xFFFFFFFFu) {
        float3 CustomPrimary =
            TableTexture(Material.RampBindlessIndex)
                .SampleLevel(float2(FormRampU, 0.5), 0.0)
                .rgb;
        float3 CustomShadowFloor =
            TableTexture(Material.RampBindlessIndex)
                .SampleLevel(float2(max(PrimaryRampU, min(SecondaryRampU, 0.32)), 0.5), 0.0)
                .rgb;
        RampTint = lerp(CustomShadowFloor, CustomPrimary, lerp(1.0 - HairShadow, 1.0, RampLit));
    }
    if (Role == PartRoleEye) {
        float EyeKeep = saturate(Globals.GetEyeAlwaysLitRatio());
        RampLit = lerp(RampLit, 1.0, EyeKeep);
        RampTint = lerp(RampTint, float3(1.0, 1.0, 1.0), EyeKeep);
        FacesLight = lerp(FacesLight, 1.0, EyeKeep);
    }

    bool HasShadeColor = (Material.ToonFlags & ToonFlagHasShadeColor) != 0u;
    float3 ShadeColor = HasShadeColor ? (Material.ShadeColorFactor.rgb * S.ShadeTextureColor) : S.BaseColor;
    float3 SurfaceColor = lerp(S.BaseColor, ShadeColor * 0.72, NoseLineMask);
    const bool IsIris = Role == PartRoleEye && (Material.ToonFlags & ToonFlagEyeParallax) != 0u;
    if (Role == PartRoleEye && HasFaceFrame && Globals.GetEyeLayersBlend() > 0.0) {
        SurfaceColor = lerp(SurfaceColor, EvaluateEyeLayers(Globals, Instance, S, IsIris,
                                                          (Material.ToonFlags & ToonFlagPaintedEyeHighlights) != 0u,
                                                          ModelScale),
                            Globals.GetEyeLayersBlend());
    }
    float3 Tint = HasShadeColor ? lerp(float3(1.0, 1.0, 1.0), RampTint, 0.35) : RampTint;
    float3 Diffuse = lerp(ShadeColor, SurfaceColor * BaseTint, RampLit) * Tint;
    // A material may ask its ramp never to darken. The side away from the light is still in the character's own
    // shadow, which the shadow maps leave out for toon.
    const float3 FarSide = SurfaceColor * SampleToonShadowTint(Globals, Role, saturate(FacesLight * 0.5 + 0.5)) *
                           Globals.GetFarSideShadowRatio();
    const float FarSideSoftness = lerp(0.1, 0.7, RoughFabric);
    Diffuse = lerp(min(Diffuse, FarSide), Diffuse, smoothstep(-FarSideSoftness, FarSideSoftness, FacesLight));

    if (Role == PartRoleFace || Role == PartRoleSkin) {
        float Terminator = RampLit * (1.0 - RampLit) * 4.0;
        float BackScatter = pow(saturate(dot(S.V, -S.L)), 3.0) * (1.0 - RampLit) * 0.5;
        // Skin turning away from the light or the eye goes deeper and warmer, which rounds an arm or a leg inside its
        // lit side. The face is drawn flatter.
        const float AwayFromLight = (1.0 - smoothstep(0.0, 0.85, FacesLight)) * RampLit;
        const float AwayFromEye = pow(1.0 - saturate(dot(N, S.V)), 2.0);
        const float Turned =
            Role == PartRoleSkin ? saturate(0.8 * AwayFromLight + 0.7 * AwayFromEye) : 0.35 * AwayFromEye;
        Diffuse *= lerp(float3(1.0, 1.0, 1.0), float3(0.86, 0.59, 0.52), Turned);
        Diffuse += SurfaceColor * Globals.ToonSssTintAndStrength.rgb *
                   (Globals.ToonSssTintAndStrength.w * (Terminator + BackScatter) + CheekBlushMask * 0.16);
    }

    float FineStrand = 0.0;
    if (IsFabric) {
        float NdotV = saturate(dot(N, S.V));
        float SheenMask = Control.SpecularAndRimMask * Control.SubResponseMask;
        float CenterSheen = pow(NdotV, 3.0) * Globals.GetFabricSheenStrength() * SheenMask;
        const float LookBlend = Globals.GetFabricRoughnessLookBlend();
        const float RoughOnly = lerp(1.0, 1.0 - FabricSmoothness, LookBlend);
        float EdgeDarken = 1.0 - saturate(pow(1.0 - NdotV, 2.2) * Globals.GetFabricRimDarkening() *
                                          Control.SubResponseMask);
        const float FiberAngle = lerp(pow(NdotV, 3.0), 0.35 + 1.4 * pow(1.0 - NdotV, 2.0), LookBlend);
        const float Fiber = FiberAngle * Globals.GetFabricFiberRatio() * SheenMask * RoughOnly;
        Diffuse = (Diffuse + SurfaceColor * (CenterSheen * lerp(0.40, 1.0, RampLit)) +
                   Fiber * smoothstep(-0.4, 1.0, NdotL)) * EdgeDarken;
        SurfaceColor += Fiber;
        // Light on black pile is weak but wide, so a matte black part shows its form where a glossy one stays deep.
        const float Darkness = 1.0 - smoothstep(0.012, 0.075, max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b)));
        const float Pile = Darkness * RoughOnly * Globals.GetFabricSheenStrength();
        Diffuse *= 1.0 + Pile * 2.4 * smoothstep(-0.2, 0.9, NdotL);
        SurfaceColor *= 1.0 + Pile * 0.8;
        Diffuse *= 1.0 + Darkness * FabricSmoothness * LookBlend * 0.5 * RampLit;
    }

    if (Role == PartRoleHair && HasFaceFrame && Globals.GetHairFineStrandStrength() > 0.0) {
        FineStrand = EvaluateFineStrand(Instance, S, N, FaceForward, FaceRight) * Globals.GetHairFineStrandStrength();
        Diffuse *= 1.0 + FineStrand;
    }

    float3 H = normalize(S.V + S.L);
    float3 Specular = float3(0.0, 0.0, 0.0);
    float SpecularScale = Material.GetSpecularScale();
    float3 ViewN = mul(Globals.CameraRelativeView, float4(N, 0.0)).xyz;

    if (Role == PartRoleHair) {
        Specular = EvaluateToonHairSpecular(Globals, Instance, S, N, H, NdotL, RampLit, Control, HasFaceFrame,
                                            FaceForward, FaceRight) *
                   (1.0 + 2.0 * FineStrand);
    } else if (Role == PartRoleEye) {
        if (IsIris) {
            float Catchlight = pow(saturate(dot(N, H)), max(Globals.ToonEyeParams.z, 1.0));
            Specular = float3(1.0, 1.0, 1.0) *
                       (Catchlight * Globals.ToonEyeParams.y * (1.0 - Globals.GetEyeLayersBlend()));
        }
    } else if (Role != PartRoleFace && Role != PartRoleSkin && Role != PartRoleBrow) {
        float NdotV = max(dot(N, S.V), 1e-4);
        float ClampedNdotL = saturate(NdotL);
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(S.V, H));
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), S.BaseColor, S.Metallic);
        float Lobe = DistributionGgx(NdotH, S.Roughness) *
                     VisibilitySmithGgxCorrelated(NdotV, ClampedNdotL, S.Roughness) * ClampedNdotL;
        float ThresholdBias = Control.HasControlMap ? ((Control.SpecularSpread - 0.5) * 0.35) : 0.0;
        float BandLow = clamp(0.15 - ThresholdBias, 0.02, 0.65);
        float BandHigh = max(BandLow + 0.25, clamp(0.45 - ThresholdBias, 0.12, 0.90));
        float Band = smoothstep(BandLow, BandHigh, Lobe);
        if (IsFabric) {
            // Glossy cloth shines softly along its folds, in its own color.
            const float3 FoldN = normalize(lerp(S.GeomN, S.N, 0.6));
            const float TowardLight = dot(FoldN, normalize(S.V + S.L * 0.6));
            const float Shine =
                0.55 * smoothstep(0.88, 0.96, TowardLight) + 0.45 * smoothstep(0.962, 0.974, TowardLight);
            const float Peak = max(max(S.BaseColor.r, S.BaseColor.g), max(S.BaseColor.b, 0.02));
            const float3 Tint = lerp(ToonHighlightTint(S.BaseColor), S.BaseColor / Peak, 0.6);
            Specular = Tint * (Shine * FabricSmoothness * Globals.GetFabricSheenStrength() *
                               lerp(0.08, 0.30, RampLit));
        } else {
            Specular = FresnelSchlick(VdotH, F0) *
                       (Band * (1.0 - S.Roughness) * Globals.ToonSpecularParams.x * RampLit * 4.0 *
                        Control.SpecularAndRimMask);
        }

        float MetalWeight = ((Role == PartRoleMetal) ? max(S.Metallic, 0.85) : S.Metallic) * Control.SubResponseMask;
        const bool HasOwnMatCap = Material.MatCapBindlessIndex != 0xFFFFFFFFu;
        if (MetalWeight > 0.01 && (HasOwnMatCap || Globals.HasToonMatCap != 0u)) {
            float2 MatCapUv = float2(ViewN.x * 0.49 + 0.5, 0.5 - ViewN.y * 0.49);
            float3 MatCap =
                HasOwnMatCap ? TableTexture(Material.MatCapBindlessIndex).SampleLevel(MatCapUv, 0.0).rgb
                             : Lighting.ToonMatCap.SampleLevel(Lighting.LinearClamp, MatCapUv, 0.0).rgb;
            float MatCapPeak = max(MatCap.r, max(MatCap.g, MatCap.b));
            MatCap *= lerp(BaseTint, HighlightTint, smoothstep(0.5, 1.0, MatCapPeak));
            float ShadowRetention = lerp(saturate(Globals.ToonSpecularParams.z), 1.0, RampLit);
            Diffuse = lerp(Diffuse, S.BaseColor * MatCap * (2.0 * ShadowRetention),
                           saturate(MetalWeight * Globals.ToonSpecularParams.y));
        }
    }
    Specular *= SpecularScale;
    const float OnHighlight = smoothstep(0.05, 0.20, max(Specular.r, max(Specular.g, Specular.b)));
    Specular *= HighlightTint;
    // Light only adds up, so on a pale surface a colored shine shows by what it takes from the color below.
    Diffuse *= lerp(float3(1.0, 1.0, 1.0), saturate(HighlightTint), OnHighlight);

    if (ActiveVisualizationMode(Globals) == VisualizationMode::ToonTones) {
        float3 Shade = lerp(float3(0.10, 0.04, 0.22), float3(0.10, 0.28, 0.75), FirstShade);
        float3 Tone = lerp(Shade, float3(0.95, 0.45, 0.20), RampLit);
        DebugColor = lerp(Tone, float3(1.0, 0.90, 0.25), OnHighlight);
    }

    float3 Rim = float3(0.0, 0.0, 0.0);
    if (SceneDepthOk && Globals.ToonRimParams.w > 0.5 && Role != PartRoleEye && Role != PartRoleBrow) {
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
            float2 Offset =
                Direction * (Globals.ToonRimParams.x * RimWidthScale) * DistanceScale * InverseViewport;
            float SceneDepth = SampleToonSceneViewDepth(Globals, ScreenUv + Offset);
            float Threshold = Globals.ToonRimParams.y * max(1.0, ViewDepth * 0.5);
            float FresnelRim = pow(1.0 - saturate(dot(N, S.V)), max(Globals.ToonLightLimitParams.z, 0.25));
            float FresnelGate = lerp(0.35, 1.0, FresnelRim);
            float RimMask =
                smoothstep(Threshold * 0.5, Threshold * 1.5, SceneDepth - ViewDepth) *
                saturate(ViewNLength * 1.5) * FresnelGate;
            float SideScale = lerp(Globals.ToonRimParams.z, 1.0, RampLit);
            float Facing = smoothstep(-0.1 - 0.7 * BackLit, 0.5, TowardLight);
            float FacingMask = lerp(1.0, Facing, saturate(ScreenLLength * 2.0) * Globals.ToonLightLimitParams.y);
            // At a grazing angle a surface mirrors the light instead of taking its own color, so with the light behind,
            // black cloth gets as bright an edge as pale skin.
            const float SurfacePeak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
            const float3 SurfaceTint = lerp(S.BaseColor, ToonHighlightTint(S.BaseColor), 0.5) *
                lerp(Globals.GetRimBlackSurfaceScale(), 1.0, smoothstep(0.02, 0.25, SurfacePeak));
            Rim = Globals.ToonRimColorAndStrength.rgb * lerp(SurfaceTint, float3(1.0, 1.0, 1.0), BackLitSquared) *
                  ((1.0 + BackLitSquared) * Globals.ToonRimColorAndStrength.w * RimMask * SideScale * FacingMask *
                   Material.GetRimScale());

            float DarkRim =
                saturate(RimMask * (1.0 - RampLit) * (1.0 - Facing * 0.7) * Globals.ToonLightLimitParams.w *
                         Material.GetRimScale());
            Diffuse *= (1.0 - DarkRim);
        }
    }

    // The face and hair take ambient light evenly, so that it draws no blotches on them. The rest keeps its direction.
    float3 IndirectN = N;
    if (IsFaceLike || Role == PartRoleHair) {
        if (HasFaceFrame) {
            float3 SphereOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
            float SphereOffsetLength = length(SphereOffset);
            if (SphereOffsetLength > 1e-4) {
                IndirectN = normalize(
                    lerp(IndirectN, SphereOffset / SphereOffsetLength, saturate(Globals.ToonIndirectParams.y)));
            }
        }
        float3 PulledN = lerp(IndirectN, S.V, saturate(Globals.ToonIndirectParams.x));
        PulledN = dot(PulledN, PulledN) > 1e-6 ? normalize(PulledN) : S.V;
        IndirectN = normalize(lerp(PulledN, float3(0.0, 1.0, 0.0), saturate(Globals.ToonLightParams.z)));
    }
    ProbeBlend Probes = ComputeProbeBlend(Globals, S.CameraRelativePosition);
    const float3 Directions[3] = {IndirectN, float3(0.0, 1.0, 0.0), float3(0.0, -1.0, 0.0)};
    float3 Irradiances[3];
    [loop]
    for (uint Index = 0u; Index < 3u; ++Index) {
        Irradiances[Index] =
            SampleToonIrradiance(Globals, Probes, S.CameraRelativePosition, S.V, Directions[Index]);
    }
    float3 Irradiance = Irradiances[0];
    float3 IrradianceRef = 0.5 * (Irradiances[1] + Irradiances[2]);
    float3 IrradianceHsv = ToonRgbToHsv(Irradiance);
    float RefValue = max(IrradianceRef.r, max(IrradianceRef.g, IrradianceRef.b));
    IrradianceHsv.y = min(IrradianceHsv.y, Globals.ToonIndirectParams.z);
    if (Role == PartRoleFace || Role == PartRoleSkin) {
        IrradianceHsv.y *= Globals.ToonIndirectParams.w;
    }
    IrradianceHsv.z = clamp(IrradianceHsv.z, RefValue * Globals.ToonIndirectRangeAndOutline.x,
                            RefValue * Globals.ToonIndirectRangeAndOutline.y);
    Irradiance = ToonHsvToRgb(IrradianceHsv);

    float3 AmbientLight = Irradiance * Globals.ToonLightParams.y;
    float3 DirectLight = SunRadiance * (KeyVisibility * Globals.ToonLightParams.x / Pi);

    if (Role == PartRoleFace || Role == PartRoleSkin) {
        DirectLight = WarmCoolLight(DirectLight, Globals.GetSkinCoolLightWarmingRatio());
        AmbientLight = WarmCoolLight(AmbientLight, Globals.GetSkinCoolLightWarmingRatio());
    }

    float3 TotalLight = DirectLight + AmbientLight;
    float TotalPeak = max(TotalLight.r, max(TotalLight.g, TotalLight.b));
    const float LightMax = ToonLightMax(Globals);
    if (TotalPeak > LightMax) {
        float Cap = LightMax / TotalPeak;
        DirectLight *= Cap;
        AmbientLight *= Cap;
    }
    const float MinShadowLight = Globals.ToonLightParams.w / SceneExposure(Globals);
    DirectLight = max(DirectLight, float3(MinShadowLight, MinShadowLight, MinShadowLight));

    float ScreenAo = IsFaceLike ? 1.0 : lerp(1.0, S.ScreenAo, saturate(Globals.ToonScreenAoStrength));
    float EffectiveAo = S.Ao * PermanentShadow;
    float3 Ambient = lerp(SurfaceColor, SurfaceColor * BaseTint, RampLit) * AmbientLight *
                     (lerp(1.0, EffectiveAo, 0.5) * ScreenAo);
    if (Role == PartRoleFace || Role == PartRoleSkin) {
        // The sky alone would fill the drawn shade of pale skin until it is hardly seen.
        const float LightBehind = saturate(dot(S.L, -S.V));
        Ambient *= lerp(float3(1.0, 1.0, 1.0), RampTint, 0.55 * (1.0 - 0.8 * LightBehind));
    }
    if (Role == PartRoleHair) {
        // Dark hair would lose its strands in one black mass.
        const float Peak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
        Ambient *= lerp(float3(1.0, 1.0, 1.0), RampTint, 0.6 * smoothstep(0.02, 0.2, Peak));
    }

    // Light that reaches the shade comes from the sky, so the shade takes the sky's color at the light's own
    // brightness.
    const float3 Luma = float3(0.2126, 0.7152, 0.0722);
    // Blood under the skin keeps its shade warm.
    const float ShadeSkyBlend =
        Globals.ToonShadeSkyColorBlend * (Role == PartRoleFace || Role == PartRoleSkin ? 0.45 : 1.0);
    const float3 SkyLight = AmbientLight * (dot(DirectLight, Luma) / max(dot(AmbientLight, Luma), 1e-6));
    Diffuse *= lerp(DirectLight, SkyLight, ShadeSkyBlend * (1.0 - RampLit));

    // Past display white an edge loses the light's color, so it stops there.
    Rim *= DirectLight + AmbientLight * 0.5;
    Rim *= min(1.0, 1.15 * LightMax / max(max(Rim.r, max(Rim.g, Rim.b)), 1e-6));

    return Diffuse + Specular * (DirectLight + AmbientLight * 0.5) + Rim + Ambient +
           S.Emissive;
}
