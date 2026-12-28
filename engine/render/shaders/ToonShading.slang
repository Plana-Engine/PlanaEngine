#include "ToonSurface.slang"
#include "ToonEyes.slang"
#include "ToonHair.slang"
#include "ToonFace.slang"
#include "ToonFabric.slang"
#include "ToonRim.slang"

float3 SampleToonIrradiance(GpuSceneGlobals Globals, ProbeBlend Probes, float3 P, float3 V, float3 Direction) {
    float3 OutsideVolumes = SampleBlendedIrradiance(Globals, Probes, Direction);
    return BlendGiIrradiance(Globals, P, Direction, V, length(P), OutsideVolumes);
}

float SceneExposure(GpuSceneGlobals Globals) {
    return max(Scene.Exposure[0], 1e-4);
}

// Element 1 is the exposed light the tone mapper shows as display white (LuminanceHistogram.slang writes both).
float ToonLightMax(GpuSceneGlobals Globals) {
    const float DisplayWhiteLight = Scene.Exposure[1];
    return Globals.ToonLightLimitParams.x * DisplayWhiteLight / SceneExposure(Globals);
}

// Blue light turns skin gray, so skin gets back a share of the red and green that a cool light lacks.
float3 WarmCoolLight(float3 Light, float Share) {
    return Light + max(Light.b - Light.rgb, 0.0) * float3(1.0, 0.6, 0.0) * Share;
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

// The picture of a polished ball that a metal mirrors, tinted by the ramp.
float3 SampleToonMatCap(GpuSceneGlobals Globals, GpuMaterialData Material, float3 ViewN, float3 BaseTint,
                        float3 HighlightTint) {
    const float2 MatCapUv = float2(ViewN.x * 0.49 + 0.5, 0.5 - ViewN.y * 0.49);
    const float3 MatCap =
        Material.MatCapBindlessIndex != 0xFFFFFFFFu
            ? TableTexture(Material.MatCapBindlessIndex).SampleLevel(MatCapUv, 0.0).rgb
            : Lighting.ToonMatCap.SampleLevel(Lighting.LinearClamp, MatCapUv, 0.0).rgb;
    const float MatCapPeak = max(MatCap.r, max(MatCap.g, MatCap.b));
    return MatCap * lerp(BaseTint, HighlightTint, smoothstep(0.5, 1.0, MatCapPeak));
}

// The face and hair take ambient light evenly, so that it draws no blotches on them. The rest keeps its direction.
float3 SampleToonAmbient(GpuSceneGlobals Globals, GpuInstanceData Instance, ToonSurface S, float3 N, uint Role) {
    float3 IndirectN = N;
    if (IsFacePart(Role) || Role == PartRoleHair) {
        if (Instance.FaceCenterAndRadius.w > 0.0) {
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
    float3 IrradianceRef = 0.5 * (Irradiances[1] + Irradiances[2]);
    float3 IrradianceHsv = ToonRgbToHsv(Irradiances[0]);
    float RefValue = max(IrradianceRef.r, max(IrradianceRef.g, IrradianceRef.b));
    IrradianceHsv.y = min(IrradianceHsv.y, Globals.ToonIndirectParams.z);
    if (Role == PartRoleFace || Role == PartRoleSkin) {
        IrradianceHsv.y *= Globals.ToonIndirectParams.w;
    }
    IrradianceHsv.z = clamp(IrradianceHsv.z, RefValue * Globals.ToonIndirectRangeAndOutline.x,
                            RefValue * Globals.ToonIndirectRangeAndOutline.y);
    return ToonHsvToRgb(IrradianceHsv);
}

float3 EvaluateToonShading(GpuSceneGlobals Globals, GpuInstanceData Instance, GpuMaterialData Material,
                           ToonSurface S, float CastShadow, out float3 DebugColor) {
    DebugColor = float3(0.0, 0.0, 0.0);
    const uint Role = Material.PartRole;
    const bool HasFaceFrame = Instance.FaceCenterAndRadius.w > 0.0;
    const bool IsFaceLike = IsFacePart(Role);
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

    const float FoldLight = ShadeFold(S, Instance.Fabric, FabricSmoothness);
    float NdotL = dot(N, S.L) + FoldLight;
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

    FaceShade Face = {BaseRampU, FacesLight, 0.0, 0.0};
    if (Role == PartRoleFace && HasFaceFrame && Material.FaceSdfBindlessIndex != 0xFFFFFFFFu) {
        Face = EvaluateFaceShade(Globals, Material, S, FaceForward, FaceRight, Face, DebugColor);
        BaseRampU = Face.RampU;
        FacesLight = Face.FacesLight;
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
        HairShadow = EvaluateHairShadow(Globals, S, ScreenUv, ViewDepth, DistanceScale, ModelScale, SceneDepthOk);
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
    // A shallow fold in the light gives a tone between light and shade.
    RampLit *= 1.0 - 0.45 * smoothstep(0.08, 0.45, -FoldLight);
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
    float3 SurfaceColor = lerp(S.BaseColor, ShadeColor * 0.72, Face.NoseLine);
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
                   (Globals.ToonSssTintAndStrength.w * (Terminator + BackScatter) + Face.CheekBlush * 0.16);
    }

    float FineStrand = 0.0;
    if (IsFabric) {
        ShadeFabric(Globals, S, Control, N, NdotL, RampLit, FabricSmoothness, Diffuse, SurfaceColor);
    }
    if (Instance.Fabric == FabricStocking) {
        Diffuse *= ShadeStockingFold(S);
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
            Specular = EvaluateFabricShine(Globals, S, FabricSmoothness, RampLit);
        } else {
            Specular = FresnelSchlick(VdotH, F0) *
                       (Band * (1.0 - S.Roughness) * Globals.ToonSpecularParams.x * RampLit * 4.0 *
                        Control.SpecularAndRimMask);
        }

        float MetalWeight = ((Role == PartRoleMetal) ? max(S.Metallic, 0.85) : S.Metallic) * Control.SubResponseMask;
        const bool HasOwnMatCap = Material.MatCapBindlessIndex != 0xFFFFFFFFu;
        if (MetalWeight > 0.01 && (HasOwnMatCap || Globals.HasToonMatCap != 0u)) {
            const float3 MatCap = SampleToonMatCap(Globals, Material, ViewN, BaseTint, HighlightTint);
            const float ShadowRetention = lerp(saturate(Globals.ToonSpecularParams.z), 1.0, RampLit);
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
        const ToonRim Edge = EvaluateToonRim(Globals, Material, S, Control, N, ViewN, ScreenUv, ViewDepth,
                                             DistanceScale, RampLit);
        Rim = Edge.Light;
        Diffuse *= 1.0 - Edge.Darkening;
    }

    const float3 Irradiance = SampleToonAmbient(Globals, Instance, S, N, Role);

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
    // The side of a fold that turns away stays visible where the whole cloth lies in shade.
    const float InFold = smoothstep(0.05, 0.4, -FoldLight);
    Ambient *= lerp(float3(1.0, 1.0, 1.0), min(RampTint, float3(0.68, 0.68, 0.70)), InFold);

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
