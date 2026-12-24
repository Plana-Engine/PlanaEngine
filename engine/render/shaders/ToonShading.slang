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
    float ShadowBias;
    float SpecularThreshold;
    float SubResponseMask;
    bool HasControlMap;
};

ToonControlSample SampleToonControl(GpuMaterialData Material, float2 Uv) {
    ToonControlSample Control;
    Control.SpecularAndRimMask = 1.0;
    Control.ShadowBias = 0.5;
    Control.SpecularThreshold = 0.5;
    Control.SubResponseMask = 1.0;
    Control.HasControlMap = Material.ToonControlBindlessIndex != 0xFFFFFFFFu;
    if (Control.HasControlMap) {
        float4 Sampled = BindlessTextures[NonUniformResourceIndex(Material.ToonControlBindlessIndex)].Sample(Uv);
        Control.SpecularAndRimMask = saturate(Sampled.r);
        Control.ShadowBias = saturate(Sampled.g);
        Control.SpecularThreshold = saturate(Sampled.b);
        Control.SubResponseMask = saturate(Sampled.a);
    }
    return Control;
}

float SampleToonSceneViewDepth(GpuSceneGlobals Globals, float2 Uv) {
    float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Globals.PrepassDepthBindless)]
            .SampleLevel(saturate(Uv), 0.0)
            .r;
    return LinearizeSceneDepth(Globals, DeviceDepth);
}

bool SampleToonHairViewDepth(GpuSceneGlobals Globals, bool SceneDepthOk, float2 Uv, out float OutViewDepth) {
    OutViewDepth = 0.0;
    if (Uv.x < 0.0 || Uv.x > 1.0 || Uv.y < 0.0 || Uv.y > 1.0) {
        return false;
    }
    if (Globals.ToonHairDepthBindless != 0xFFFFFFFFu) {
        float HairDeviceDepth =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonHairDepthBindless)]
                .SampleLevel(Uv, 0.0)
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
        BindlessTextures[NonUniformResourceIndex(Globals.PrepassDepthBindless)]
            .SampleLevel(Uv, 0.0)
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

float2 ComputeEyeParallaxOffset(GpuSceneGlobals Globals, GpuMaterialData Material, float3 V, float3 T,
                                float3 B, float3 N) {
    if (Material.ShadingModel != ShadingModelToon || Material.PartRole != PartRoleEye ||
        (Material.ToonFlags & ToonFlagEyeParallax) == 0u) {
        return float2(0.0, 0.0);
    }
    float3 Vt = float3(dot(V, T), dot(V, B), dot(V, N));
    return -Vt.xy / max(Vt.z, 0.35) * Globals.ToonEyeParams.x;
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
    if (Globals.ToonHairDepthBindless != 0xFFFFFFFFu) {
        float2 ScreenUv = FragmentCoordinate * Globals.ViewportSizeAndInverse.zw;
        float HairDeviceDepth =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonHairDepthBindless)]
                .SampleLevel(saturate(ScreenUv), 0.0)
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
    if (Globals.ToonFaceDepthBindless != 0xFFFFFFFFu) {
        float2 FaceUv = FragmentCoordinate * Globals.ViewportSizeAndInverse.zw;
        float FaceDeviceDepth =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonFaceDepthBindless)].SampleLevel(FaceUv, 0.0).r;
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
                             dot(N - SphereNormal, FaceRight) * 0.35;
        const float Lock = StrandNoise(Around * 5.0 + 64.0);
        const float Tooth = 1.0 - abs(frac(Around * 12.0 + StrandNoise(Around * 6.0 + 256.0) * 0.9) * 2.0 - 1.0);
        StrandShift = (Lock - 0.5) * 0.04 * Split;
        CrownEdge = lerp(-0.055, 0.02, StrandNoise(Around * 7.0 + 32.0));
        OnCrown = smoothstep(0.0, 0.12, dot(SphereNormal, HeadUp)) *
                  smoothstep(0.22, 0.34, StrandNoise(Around * 4.0 + 512.0));
        ToothLength = 0.015 + 0.19 * Tooth * lerp(0.15, 1.0, StrandNoise(Around * 13.0 + 128.0));
    }

    float ControlShift = Control.HasControlMap ? ((Control.SpecularThreshold - 0.5) * 0.16) : 0.0;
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
        OnCrown * smoothstep(CrownEdge, CrownEdge + 0.02, TdotH1) * (1.0 - smoothstep(ToothLength - 0.015, ToothLength + 0.015, TdotH1));
    AngelRing = lerp(AngelRing, ToothedBand, Split);
    float HairPeak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
    float3 RingColor = lerp(float3(1.0, 1.0, 1.0), S.BaseColor / max(HairPeak, 1e-3), 0.5);
    float PolarityGate = lerp(0.30, 1.0, RampLit) * smoothstep(-0.25, 0.35, NdotL);
    return (RingColor * (AngelRing * Globals.ToonHairSpecularParams.x) +
            S.BaseColor * (Lobe2 * Globals.ToonHairSpecularParams2.x)) *
           (PolarityGate * Control.SpecularAndRimMask);
}

float3 SampleToonIrradiance(GpuSceneGlobals Globals, ProbeBlend Probes, float3 P, float3 V, float3 Direction) {
    float3 OutsideVolumes = SampleBlendedIrradiance(Globals, Probes, Direction);
    return BlendGiIrradiance(Globals, P, Direction, V, OutsideVolumes);
}

float SceneExposure(GpuSceneGlobals Globals) {
    return max(ExposureBuffers[NonUniformResourceIndex(Globals.ExposureBufferBindless)][0], 1e-4);
}

// Element 1 is the exposed light the tone mapper shows as display white (ExposureAdaptationPass writes both).
float ToonLightMax(GpuSceneGlobals Globals) {
    const float DisplayWhiteLight = ExposureBuffers[NonUniformResourceIndex(Globals.ExposureBufferBindless)][1];
    return Globals.ToonLightLimitParams.x * DisplayWhiteLight / SceneExposure(Globals);
}

// Blue light turns skin gray, so skin gets back a share of the red and green that a cool light lacks.
float3 WarmCoolLight(float3 Light, float Share) {
    return Light + max(Light.b - Light.rgb, 0.0) * float3(1.0, 0.6, 0.0) * Share;
}

float InsideTriangle(float2 P, float2 A, float2 B, float2 C, float Soft) {
    const float2 Ab = normalize(B - A);
    const float2 Bc = normalize(C - B);
    const float2 Ca = normalize(A - C);
    const float3 Sides = float3(dot(P - A, float2(-Ab.y, Ab.x)), dot(P - B, float2(-Bc.y, Bc.x)),
                                dot(P - C, float2(-Ca.y, Ca.x)));
    return smoothstep(-Soft, Soft, min(Sides.x, min(Sides.y, Sides.z)));
}

float Bump(float Value, float Center, float Width) {
    const float Away = (Value - Center) / Width;
    return exp(-Away * Away);
}

// What a face shadow map would hold here for an average anime face: how far round the light can go before this point
// falls into shade. The far cheek keeps a triangle of light under the eye.
float AverageFaceSdf(float3 HeadOffset, float LightSide, float3 FaceForward, float3 FaceRight, float3 FaceUp,
                     float ModelScale) {
    const float3 P = float3(dot(HeadOffset, FaceRight) * LightSide, dot(HeadOffset, FaceUp),
                            dot(HeadOffset, FaceForward)) / ModelScale;
    float LimitDegrees = 90.0 + degrees(atan2(P.x, max(P.z - 0.012, 1e-4))) * 0.78;
    // Brow, eye and lips bend the edge, which a round head would draw as a straight line down the face.
    LimitDegrees += 7.0 * smoothstep(-0.02, 0.02, P.y) - 9.0 * Bump(P.y, -0.032, 0.014) +
                    10.0 * Bump(P.y, -0.073, 0.013);
    const float Triangle = InsideTriangle(P.xy, float2(-0.013, -0.039), float2(-0.052, -0.035),
                                          float2(-0.031, -0.079), 0.006);
    LimitDegrees = lerp(LimitDegrees, max(LimitDegrees, 82.0), Triangle);
    return 0.5 - 0.5 * cos(radians(clamp(LimitDegrees, 3.0, 177.0)));
}

float3 EvaluateToonShading(GpuSceneGlobals Globals, GpuInstanceData Instance, GpuMaterialData Material,
                           ToonSurface S, float CastShadow, out float3 DebugColor) {
    DebugColor = float3(0.0, 0.0, 0.0);
    const uint Role = Material.PartRole;
    const bool HasFaceFrame = Instance.FaceCenterAndRadius.w > 0.0;
    const bool IsFaceLike = (Role == PartRoleFace || Role == PartRoleBrow || Role == PartRoleEye);
    const float ModelScale = HasFaceFrame ? clamp(Instance.FaceCenterAndRadius.w / 0.13, 0.4, 2.5) : 1.0;

    ToonControlSample Control = SampleToonControl(Material, S.Uv0);

    float3 SunRadiance = S.KeyRadiance;

    float3 N = S.N;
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

    float NdotL = dot(N, S.L);
    float BaseRampU = saturate(NdotL * 0.5 + 0.5 + Material.GetShadingShift() * 0.5);
    if (ActiveVisualizationMode(Globals) == VisualizationModeToonFaceSdf && Role == PartRoleFace) {
        DebugColor = float3(0.0, 0.0, BaseRampU);
    }

    float NoseLineMask = 0.0;
    float CheekBlushMask = 0.0;
    const bool HasFaceSdfMap = Material.FaceSdfBindlessIndex != 0xFFFFFFFFu;
    const float FaceSdfBlend = HasFaceSdfMap ? 1.0 : Globals.GetFaceShapedShadeBlend();
    if (Role == PartRoleFace && HasFaceFrame && FaceSdfBlend > 0.0) {
        float3 FaceUp = normalize(cross(FaceRight, FaceForward));
        float3 Lh = S.L - FaceUp * dot(S.L, FaceUp);
        float LhLength = length(Lh);
        if (LhLength > 1e-3) {
            Lh /= LhLength;
            float FdotL = dot(FaceForward, Lh);
            float RdotL = dot(FaceRight, Lh);
            float2 SdfUv = (RdotL <= 0.0) ? S.Uv0 : float2(1.0 - S.Uv0.x, S.Uv0.y);
            const float3 HeadOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
            float Sdf = HasFaceSdfMap ? BindlessTextures[NonUniformResourceIndex(Material.FaceSdfBindlessIndex)]
                                            .SampleLevel(SdfUv, 0.0)
                                            .r
                                      : AverageFaceSdf(HeadOffset, RdotL < 0.0 ? -1.0 : 1.0, FaceForward, FaceRight,
                                                       FaceUp, ModelScale);
            float Threshold = 1.0 - (FdotL * 0.5 + 0.5);
            float Soft = max(Globals.GetFaceSdfSoftness(), 1e-3);
            float SdfLit = smoothstep(Threshold - Soft, Threshold + Soft, Sdf);
            BaseRampU = lerp(BaseRampU, SdfLit, saturate(LhLength * 1.5) * FaceSdfBlend);
            if (ActiveVisualizationMode(Globals) == VisualizationModeToonFaceSdf) {
                DebugColor = float3(BaseRampU, BaseRampU, BaseRampU);
            }
        }
        if (HasFaceSdfMap && (Material.ToonFlags & ToonFlagFaceFeatureMap) != 0u) {
            float4 FaceFeatures =
                BindlessTextures[NonUniformResourceIndex(Material.FaceSdfBindlessIndex)]
                    .SampleLevel(S.Uv0, 0.0);
            float NoseViewGate = smoothstep(0.20, 0.65, dot(FaceForward, S.V));
            NoseLineMask = saturate(FaceFeatures.g) * NoseViewGate * saturate(Globals.GetFaceNoseLineStrength());
            CheekBlushMask = saturate(FaceFeatures.b);
        }
    }

    float PermanentShadow = 1.0;
    float HighlightProtect = 0.0;
    if (Control.HasControlMap && !IsFaceLike) {
        BaseRampU = saturate(BaseRampU + (Control.ShadowBias - 0.5) * 0.85);
        PermanentShadow = smoothstep(0.02, 0.08, Control.ShadowBias);
        HighlightProtect = smoothstep(0.92, 0.98, Control.ShadowBias);
    }

    const float ShadowScale = saturate(Material.GetShadowScale());
    const float KeyVisibility = lerp(1.0, CastShadow, ShadowScale);
    const float Shadow = IsFaceLike ? 1.0 : lerp(1.0, S.ContactShadow, ShadowScale);

    float ViewDepth = -mul(Globals.CameraRelativeView, float4(S.CameraRelativePosition, 1.0)).z;
    float2 InverseViewport = Globals.ViewportSizeAndInverse.zw;
    float2 ScreenUv = S.FragmentCoordinate * InverseViewport;
    float FovScale = ComputeToonFovScale(Globals);
    float DistanceScale = clamp((2.0 / max(ViewDepth, 0.05)) * FovScale * ModelScale, 0.2, 3.0);
    bool SceneDepthOk = S.AllowSceneDepth && Globals.PrepassDepthBindless != 0xFFFFFFFFu;
    bool HairDepthAvailable = Globals.ToonHairDepthBindless != 0xFFFFFFFFu || SceneDepthOk;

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
    float PrimaryRampU = BaseRampU * EffectiveShadow * (1.0 - HairShadow) * PermanentShadow;
    float SecondaryRampU = BaseRampU * PermanentShadow;

    if (ActiveVisualizationMode(Globals) == VisualizationModeToonRamp) {
        DebugColor = float3(PrimaryRampU, PrimaryRampU, SecondaryRampU);
    } else if (ActiveVisualizationMode(Globals) == VisualizationModeToonShadow) {
        float BangsLit = Shadow * (1.0 - HairShadow);
        DebugColor = float3(KeyVisibility * Shadow, KeyVisibility * BangsLit, KeyVisibility * BangsLit);
    }

    float RampLit = smoothstep(0.45, 0.55, PrimaryRampU);
    float DeepLit = smoothstep(0.10, 0.26, SecondaryRampU);
    float3 FallbackShadow = lerp(float3(0.40, 0.38, 0.55), float3(0.62, 0.60, 0.72), DeepLit);
    float3 RampTint = lerp(FallbackShadow, float3(1.0, 1.0, 1.0), RampLit);
    if (Globals.ToonRampAtlasBindless != 0xFFFFFFFFu) {
        float RowIndex = float(min(Role, 7u));
        float PrimaryRowV = (RowIndex + 0.5) / 16.0;
        float SecondaryRowV = (RowIndex + 8.5) / 16.0;
        float4 PrimaryBand =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonRampAtlasBindless)]
                .SampleLevel(float2(PrimaryRampU, PrimaryRowV), 0.0);
        float4 SecondaryBand =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonRampAtlasBindless)]
                .SampleLevel(float2(SecondaryRampU, SecondaryRowV), 0.0);
        RampLit = PrimaryBand.a;
        RampTint = lerp(SecondaryBand.rgb, float3(1.0, 1.0, 1.0), RampLit);
    }
    if (Material.RampBindlessIndex != 0xFFFFFFFFu) {
        float3 CustomPrimary =
            BindlessTextures[NonUniformResourceIndex(Material.RampBindlessIndex)]
                .SampleLevel(float2(PrimaryRampU, 0.5), 0.0)
                .rgb;
        float3 CustomShadowFloor =
            BindlessTextures[NonUniformResourceIndex(Material.RampBindlessIndex)]
                .SampleLevel(float2(max(PrimaryRampU, min(SecondaryRampU, 0.32)), 0.5), 0.0)
                .rgb;
        RampTint = lerp(CustomShadowFloor, CustomPrimary, lerp(1.0 - HairShadow, 1.0, RampLit));
    }
    if (Role == PartRoleEye) {
        float EyeKeep = saturate(Globals.GetEyeAlwaysLitRatio());
        RampLit = lerp(RampLit, 1.0, EyeKeep);
        RampTint = lerp(RampTint, float3(1.0, 1.0, 1.0), EyeKeep);
    }

    bool HasShadeColor = (Material.ToonFlags & ToonFlagHasShadeColor) != 0u;
    float3 ShadeColor = HasShadeColor ? (Material.ShadeColorFactor.rgb * S.ShadeTextureColor) : S.BaseColor;
    float3 SurfaceColor = lerp(S.BaseColor, ShadeColor * 0.72, NoseLineMask);
    float3 Tint = HasShadeColor ? lerp(float3(1.0, 1.0, 1.0), RampTint, 0.35) : RampTint;
    float3 Diffuse = lerp(ShadeColor, SurfaceColor, RampLit) * Tint;

    if (Role == PartRoleFace || Role == PartRoleSkin) {
        float Terminator = RampLit * (1.0 - RampLit) * 4.0;
        float BackScatter = pow(saturate(dot(S.V, -S.L)), 3.0) * (1.0 - RampLit) * 0.5;
        Diffuse += SurfaceColor * Globals.ToonSssTintAndStrength.rgb *
                   (Globals.ToonSssTintAndStrength.w * (Terminator + BackScatter) + CheekBlushMask * 0.16);
    }

    if ((Material.ToonFlags & ToonFlagFabricSheen) != 0u && !IsFaceLike) {
        float NdotV = saturate(dot(N, S.V));
        float SheenMask = Control.SpecularAndRimMask * Control.SubResponseMask;
        float CenterSheen = pow(NdotV, 3.0) * Globals.GetFabricSheenStrength() * SheenMask;
        float EdgeDarken =
            1.0 - saturate(pow(1.0 - NdotV, 2.2) * Globals.GetFabricRimDarkening() * Control.SubResponseMask);
        const float Fiber = pow(NdotV, 3.0) * Globals.GetFabricFiberRatio() * SheenMask;
        Diffuse = (Diffuse + SurfaceColor * (CenterSheen * lerp(0.40, 1.0, RampLit)) +
                   Fiber * smoothstep(-0.4, 1.0, NdotL)) * EdgeDarken;
        SurfaceColor += Fiber;
    }

    float3 H = normalize(S.V + S.L);
    float3 Specular = float3(0.0, 0.0, 0.0);
    float SpecularScale = Material.GetSpecularScale();
    float3 ViewN = mul(Globals.CameraRelativeView, float4(N, 0.0)).xyz;

    if (Role == PartRoleHair) {
        Specular = EvaluateToonHairSpecular(Globals, Instance, S, N, H, NdotL, RampLit, Control, HasFaceFrame,
                                            FaceForward, FaceRight);
    } else if (Role == PartRoleEye) {
        if ((Material.ToonFlags & ToonFlagEyeParallax) != 0u) {
            float Catchlight = pow(saturate(dot(N, H)), max(Globals.ToonEyeParams.z, 1.0));
            Specular = float3(1.0, 1.0, 1.0) * (Catchlight * Globals.ToonEyeParams.y);
        }
    } else if (Role != PartRoleFace && Role != PartRoleSkin && Role != PartRoleBrow) {
        float NdotV = max(dot(N, S.V), 1e-4);
        float ClampedNdotL = saturate(NdotL);
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(S.V, H));
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), S.BaseColor, S.Metallic);
        float Lobe = DistributionGgx(NdotH, S.Roughness) *
                     VisibilitySmithGgxCorrelated(NdotV, ClampedNdotL, S.Roughness) * ClampedNdotL;
        float ThresholdBias = Control.HasControlMap ? ((Control.SpecularThreshold - 0.5) * 0.35) : 0.0;
        float BandLow = clamp(0.15 - ThresholdBias, 0.02, 0.65);
        float BandHigh = max(BandLow + 0.25, clamp(0.45 - ThresholdBias, 0.12, 0.90));
        float Band = smoothstep(BandLow, BandHigh, Lobe);
        Specular = FresnelSchlick(VdotH, F0) *
                   (Band * (1.0 - S.Roughness) * Globals.ToonSpecularParams.x * RampLit * 4.0 *
                    Control.SpecularAndRimMask);

        float MetalWeight = ((Role == PartRoleMetal) ? max(S.Metallic, 0.85) : S.Metallic) * Control.SubResponseMask;
        uint MatCapIndex = (Material.MatCapBindlessIndex != 0xFFFFFFFFu) ? Material.MatCapBindlessIndex
                                                                         : Globals.ToonMatCapBindless;
        if (MetalWeight > 0.01 && MatCapIndex != 0xFFFFFFFFu) {
            float2 MatCapUv = float2(ViewN.x * 0.49 + 0.5, 0.5 - ViewN.y * 0.49);
            float3 MatCap =
                BindlessTextures[NonUniformResourceIndex(MatCapIndex)].SampleLevel(MatCapUv, 0.0).rgb;
            float ShadowRetention = lerp(saturate(Globals.ToonSpecularParams.z), 1.0, RampLit);
            Diffuse = lerp(Diffuse, S.BaseColor * MatCap * (2.0 * ShadowRetention),
                           saturate(MetalWeight * Globals.ToonSpecularParams.y));
        }
    }
    Specular *= SpecularScale;

    float3 Rim = float3(0.0, 0.0, 0.0);
    if (SceneDepthOk && Globals.ToonRimParams.w > 0.5 && Role != PartRoleEye && Role != PartRoleBrow) {
        float ViewNLength = length(ViewN.xy);
        if (ViewNLength > 1e-3) {
            float2 Direction = float2(ViewN.x, -ViewN.y) / ViewNLength;
            float RimWidthScale = Control.SpecularAndRimMask;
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
            float3 ViewL = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
            float2 ScreenL = float2(ViewL.x, -ViewL.y);
            float ScreenLLength = length(ScreenL);
            float BackLit = saturate(dot(S.L, -S.V));
            float Facing =
                smoothstep(-0.1 - 0.7 * BackLit, 0.5, dot(Direction, ScreenL / max(ScreenLLength, 1e-4)));
            float FacingMask = lerp(1.0, Facing, saturate(ScreenLLength * 2.0) * Globals.ToonLightLimitParams.y);
            Rim = Globals.ToonRimColorAndStrength.rgb *
                  lerp(S.BaseColor, float3(1.0, 1.0, 1.0), 0.5) *
                  (Globals.ToonRimColorAndStrength.w * RimMask * SideScale * FacingMask * Material.GetRimScale());
            const float SurfacePeak = max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b));
            Rim *= lerp(Globals.GetRimBlackSurfaceScale(), 1.0, smoothstep(0.02, 0.25, SurfacePeak));

            float DarkRim =
                saturate(RimMask * (1.0 - RampLit) * (1.0 - Facing * 0.7) * Globals.ToonLightLimitParams.w *
                         Material.GetRimScale());
            Diffuse *= (1.0 - DarkRim);
        }
    }

    float3 IndirectN = N;
    if (HasFaceFrame && (IsFaceLike || Role == PartRoleHair)) {
        float3 SphereOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
        float SphereOffsetLength = length(SphereOffset);
        if (SphereOffsetLength > 1e-4) {
            IndirectN =
                normalize(lerp(IndirectN, SphereOffset / SphereOffsetLength, saturate(Globals.ToonIndirectParams.y)));
        }
    }
    float3 PulledN = lerp(IndirectN, S.V, saturate(Globals.ToonIndirectParams.x));
    IndirectN = dot(PulledN, PulledN) > 1e-6 ? normalize(PulledN) : S.V;
    float3 FlatN = normalize(lerp(IndirectN, float3(0.0, 1.0, 0.0), saturate(Globals.ToonLightParams.z)));
    ProbeBlend Probes = ComputeProbeBlend(Globals, S.CameraRelativePosition);
    const float3 Directions[3] = {FlatN, float3(0.0, 1.0, 0.0), float3(0.0, -1.0, 0.0)};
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
        DirectLight = WarmCoolLight(DirectLight, Globals.GetSkinCoolLightWarming());
        AmbientLight = WarmCoolLight(AmbientLight, Globals.GetSkinCoolLightWarming());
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
    float3 Ambient = SurfaceColor * AmbientLight * (lerp(1.0, EffectiveAo, 0.5) * ScreenAo);

    return Diffuse * DirectLight + (Specular + Rim) * (DirectLight + AmbientLight * 0.5) + Ambient +
           S.Emissive;
}
