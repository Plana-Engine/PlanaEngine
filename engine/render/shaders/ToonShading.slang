// Subculture (NPR / PBR hybrid) character shading for ShadingModel::Toon.
//
// Textually included by PbrLit.slang AFTER its Bindless resource declarations (BindlessTextures,
// BindlessCubemaps) and `import PbrCommon;`, so every Toon sub-profile shares the single Uber-Shader
// lighting path instead of exploding into shader variants:
//   other roles (cloth, metal)  : multi-layer Ramp LUT + stylized GGX specular + MatCap
//   PartRoleFace / PartRoleSkin : FaceSdf shadow (or spherical-normal fallback) + SSS warm tint
//   PartRoleHair                : Kajiya-Kay anisotropic angel-ring highlight
//   PartRoleEye                 : parallax iris + catchlight highlight
// plus Depth-Offset screen-space rim light, bangs -> face depth-offset shadow, flattened + HSV-clamped character IBL.

struct ToonSurface {
    float3 BaseColor;     // Albedo * BaseColorFactor * VertexColor
    float3 ShadeTextureColor; // MToon shade-multiply texture sample (white when absent)
    float3 Emissive;
    float3 N;             // Normal-mapped shading normal
    float3 GeomN;
    float3 T;
    float3 B;
    float3 V;
    float3 L;
    float3 KeyRadiance;   // Radiance of the key light along L (sun, or the ToonKeyLight spot)
    float3 CameraRelativePosition;
    float2 Uv0;
    float2 FragmentCoordinate;
    float Roughness;
    float Metallic;
    float Ao;
    float ScreenAo;       // screen-space AO visibility (1 = off)
    float ContactShadow;  // sun contact shadow visibility (1 = off or the key light is a spot)
    bool AllowSceneDepth; // false while the prepass depth target is bound as an attachment
};

// RGB <-> HSV (hue in [0, 1)) for clamping the character's indirect light. Value is max(r, g, b) and is not
// limited to 1, so HDR irradiance keeps its brightness.
float3 ToonRgbToHsv(float3 C) {
    float MaxC = max(C.r, max(C.g, C.b));
    float MinC = min(C.r, min(C.g, C.b));
    float Delta = MaxC - MinC;
    float Hue = 0.0;
    if (Delta > 1e-6) {
        if (MaxC == C.r) {
            Hue = (C.g - C.b) / Delta;
        } else if (MaxC == C.g) {
            Hue = 2.0 + (C.b - C.r) / Delta;
        } else {
            Hue = 4.0 + (C.r - C.g) / Delta;
        }
        Hue = frac(Hue / 6.0);
    }
    float Sat = MaxC > 1e-6 ? Delta / MaxC : 0.0;
    return float3(Hue, Sat, MaxC);
}

float3 ToonHsvToRgb(float3 Hsv) {
    float3 K = saturate(abs(frac(Hsv.x + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
    return Hsv.z * lerp(float3(1.0, 1.0, 1.0), K, Hsv.y);
}

float SampleToonSceneViewDepth(GpuSceneGlobals Globals, float2 Uv) {
    float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Globals.PrepassDepthBindless)]
            .SampleLevel(saturate(Uv), 0.0)
            .r;
    return LinearizeViewDepth(DeviceDepth, Globals.CameraParams.x, Globals.CameraParams.y);
}

// Parallax iris UV offset in tangent space (procedural fallback: uniform inset of the iris island).
float2 ComputeEyeParallaxOffset(GpuSceneGlobals Globals, GpuMaterialData Material, float3 V, float3 T,
                                float3 B, float3 N) {
    if (Material.ShadingModel != ShadingModelToon || Material.PartRole != PartRoleEye ||
        (Material.ToonFlags & ToonFlagEyeParallax) == 0u) {
        return float2(0.0, 0.0);
    }
    float3 Vt = float3(dot(V, T), dot(V, B), dot(V, N));
    return -Vt.xy / max(Vt.z, 0.35) * Globals.ToonEyeParams.x;
}

// DebugColor: what the active Toon visualization mode (VisualizationModeToon*) shows for this pixel; black otherwise.
float3 EvaluateToonShading(GpuSceneGlobals Globals, GpuInstanceData Instance, GpuMaterialData Material,
                           ToonSurface S, float CsmShadow, out float3 DebugColor) {
    DebugColor = float3(0.0, 0.0, 0.0);
    const uint Role = Material.PartRole;
    const bool HasFaceFrame = Instance.FaceCenterAndRadius.w > 0.0;
    const bool IsFaceLike = (Role == PartRoleFace || Role == PartRoleBrow || Role == PartRoleEye);

    float3 SunRadiance = S.KeyRadiance;
    float IblIntensity = Globals.SunColorAndIblIntensity.w;

    // --- 1. Spherical normal correction: face parts shade like a smooth sphere around the head ---
    float3 N = S.N;
    // Engine axes (AGENTS.md rule `axis-convention`): forward -Z, right +X, up +Y.
    float3 FaceForward = float3(0.0, 0.0, -1.0);
    float3 FaceRight = float3(1.0, 0.0, 0.0);
    if (HasFaceFrame) {
        FaceForward = normalize(Instance.FaceForward.xyz);
        FaceRight = normalize(Instance.FaceRight.xyz);
        if (IsFaceLike) {
            float3 SphereOffset = S.CameraRelativePosition - Instance.FaceCenterAndRadius.xyz;
            float SphereOffsetLength = length(SphereOffset);
            if (SphereOffsetLength > 1e-4) {
                N = normalize(lerp(N, SphereOffset / SphereOffsetLength, saturate(Globals.ToonFaceParams.y)));
            }
        }
    }

    float NdotL = dot(N, S.L);
    float RampU = saturate(NdotL * 0.5 + 0.5 + Material.CustomParams.x * 0.5);
    if (Globals.VisualizationMode == VisualizationModeToonFaceSdf && Role == PartRoleFace) {
        DebugColor = float3(0.0, 0.0, RampU); // blue: no face SDF, spherical-normal fallback
    }

    // --- 2. Face SDF shadow: light azimuth around the head picks the shadow threshold ---
    if (Role == PartRoleFace && HasFaceFrame && Material.FaceSdfBindlessIndex != 0xFFFFFFFFu) {
        float3 FaceUp = normalize(cross(FaceRight, FaceForward));
        float3 Lh = S.L - FaceUp * dot(S.L, FaceUp);
        float LhLength = length(Lh);
        if (LhLength > 1e-3) {
            Lh /= LhLength;
            float FdotL = dot(FaceForward, Lh);
            float RdotL = dot(FaceRight, Lh);
            // The SDF texture is drawn lit from the face's left; light from the right samples it mirrored.
            float2 SdfUv = (RdotL <= 0.0) ? S.Uv0 : float2(1.0 - S.Uv0.x, S.Uv0.y);
            float Sdf =
                BindlessTextures[NonUniformResourceIndex(Material.FaceSdfBindlessIndex)]
                    .SampleLevel(SdfUv, 0.0)
                    .r;
            float Threshold = 1.0 - (FdotL * 0.5 + 0.5);
            float Soft = max(Globals.ToonFaceParams.x, 1e-3);
            float SdfLit = smoothstep(Threshold - Soft, Threshold + Soft, Sdf);
            // Near-vertical sun has no stable azimuth: fade back to the spherical half-lambert.
            RampU = lerp(RampU, SdfLit, saturate(LhLength * 1.5));
            if (Globals.VisualizationMode == VisualizationModeToonFaceSdf) {
                DebugColor = float3(RampU, RampU, RampU);
            }
        }
    }

    // --- 3. Cast shadows: 4-CSM + depth-offset bangs shadow on the face ---
    // Face parts skip contact shadows (the face SDF and the bangs shadow own them); the rest takes them before the
    // ramp so they band like any other shadow.
    float Shadow = CsmShadow;
    if (IsFaceLike) {
        Shadow = smoothstep(0.25, 0.75, Shadow);
    } else {
        Shadow *= S.ContactShadow;
    }

    float ViewDepth = -mul(Globals.CameraRelativeView, float4(S.CameraRelativePosition, 1.0)).z;
    float2 InverseViewport = Globals.ViewportSizeAndInverse.zw;
    float2 ScreenUv = S.FragmentCoordinate * InverseViewport;
    float DistanceScale = clamp(2.0 / max(ViewDepth, 0.05), 0.2, 2.5);
    bool SceneDepthOk = S.AllowSceneDepth && Globals.PrepassDepthBindless != 0xFFFFFFFFu;

    float HairShadow = 0.0;
    if (SceneDepthOk && Role == PartRoleFace && Globals.ToonHairShadowParams.w > 0.5) {
        float3 Lv = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
        float LvLength = length(Lv.xy);
        if (LvLength > 1e-3) {
            float2 Direction = float2(Lv.x, -Lv.y) / LvLength;
            float2 Offset = Direction * Globals.ToonHairShadowParams.x * DistanceScale * InverseViewport;
            float OccluderDepth = SampleToonSceneViewDepth(Globals, ScreenUv + Offset);
            float Delta = ViewDepth - OccluderDepth;
            float MaxDepth = max(Globals.ToonHairShadowParams.z, 0.02);
            float Occluded =
                smoothstep(0.004, 0.012, Delta) * (1.0 - smoothstep(MaxDepth * 0.8, MaxDepth, Delta));
            HairShadow = Occluded * saturate(Globals.ToonHairShadowParams.y);
        }
    }
    RampU *= Shadow * (1.0 - HairShadow);
    if (Globals.VisualizationMode == VisualizationModeToonRamp) {
        DebugColor = float3(RampU, RampU, RampU);
    } else if (Globals.VisualizationMode == VisualizationModeToonShadow) {
        // White = lit, black = cast shadow (cascades / spot atlas x contact), red = bangs shadow on the face.
        float BangsLit = Shadow * (1.0 - HairShadow);
        DebugColor = float3(Shadow, BangsLit, BangsLit);
    }

    // --- 4. Multi-layer Ramp LUT (global atlas row per part role, optional material ramp tint) ---
    float RampLit = smoothstep(0.45, 0.55, RampU);
    float3 RampTint = lerp(float3(0.62, 0.60, 0.72), float3(1.0, 1.0, 1.0), RampLit);
    if (Globals.ToonRampAtlasBindless != 0xFFFFFFFFu) {
        float RowV = (float(min(Role, 7u)) + 0.5) / 8.0;
        float4 Ramp =
            BindlessTextures[NonUniformResourceIndex(Globals.ToonRampAtlasBindless)]
                .SampleLevel(float2(RampU, RowV), 0.0);
        RampTint = Ramp.rgb;
        RampLit = Ramp.a;
    }
    if (Material.RampBindlessIndex != 0xFFFFFFFFu) {
        RampTint =
            BindlessTextures[NonUniformResourceIndex(Material.RampBindlessIndex)]
                .SampleLevel(float2(RampU, 0.5), 0.0)
                .rgb;
    }

    bool HasShadeColor = (Material.ToonFlags & ToonFlagHasShadeColor) != 0u;
    float3 ShadeColor = HasShadeColor ? (Material.ShadeColorFactor.rgb * S.ShadeTextureColor) : S.BaseColor;
    // MToon materials already author their shade color: keep only a hint of the global ramp tint.
    float3 Tint = HasShadeColor ? lerp(float3(1.0, 1.0, 1.0), RampTint, 0.35) : RampTint;
    float3 Diffuse = lerp(ShadeColor, S.BaseColor, RampLit) * Tint;

    // --- 5. Skin sub-surface warm tint along the terminator + thin back-scatter ---
    if (Role == PartRoleFace || Role == PartRoleSkin) {
        float Terminator = RampLit * (1.0 - RampLit) * 4.0;
        float BackScatter = pow(saturate(dot(S.V, -S.L)), 3.0) * (1.0 - RampLit) * 0.5;
        Diffuse += S.BaseColor * Globals.ToonSssTintAndStrength.rgb *
                   (Globals.ToonSssTintAndStrength.w * (Terminator + BackScatter));
    }

    // --- 6. Role-specific specular ---
    float3 H = normalize(S.V + S.L);
    float3 Specular = float3(0.0, 0.0, 0.0);
    float SpecularScale = Material.ToonParams.z;
    float3 ViewN = mul(Globals.CameraRelativeView, float4(N, 0.0)).xyz;

    if (Role == PartRoleHair) {
        // Kajiya-Kay: strands hang along world up projected onto the surface (robust against
        // missing / faceted hair-card tangents); shifting along N moves the angel ring up or down.
        float3 Strand = float3(0.0, 1.0, 0.0) - N * N.y;
        Strand = (dot(Strand, Strand) > 1e-4) ? normalize(Strand) : normalize(S.B);
        float3 T1 = normalize(Strand + N * Globals.ToonHairSpecularParams.z);
        float3 T2 = normalize(Strand + N * Globals.ToonHairSpecularParams2.z);
        float TdotH1 = dot(T1, H);
        float TdotH2 = dot(T2, H);
        float Lobe1 = pow(sqrt(saturate(1.0 - TdotH1 * TdotH1)), max(Globals.ToonHairSpecularParams.y, 1.0)) *
                      smoothstep(-1.0, 0.0, TdotH1);
        float Lobe2 = pow(sqrt(saturate(1.0 - TdotH2 * TdotH2)), max(Globals.ToonHairSpecularParams2.y, 1.0));
        float AngelRing = smoothstep(0.20, 0.90, Lobe1);
        Specular = (float3(1.0, 1.0, 1.0) * (AngelRing * Globals.ToonHairSpecularParams.x) +
                    S.BaseColor * (Lobe2 * Globals.ToonHairSpecularParams2.x)) *
                   lerp(0.35, 1.0, RampLit) * saturate(NdotL * 0.5 + 0.5);
    } else if (Role == PartRoleEye) {
        if ((Material.ToonFlags & ToonFlagEyeParallax) != 0u) {
            float Catchlight = pow(saturate(dot(N, H)), max(Globals.ToonEyeParams.z, 1.0));
            Specular = float3(1.0, 1.0, 1.0) * (Catchlight * Globals.ToonEyeParams.y);
        }
    } else if (Role != PartRoleFace && Role != PartRoleSkin && Role != PartRoleBrow) {
        // Cloth / metal / default: real GGX lobe, band-quantized for a hand-painted highlight.
        float NdotV = max(dot(N, S.V), 1e-4);
        float ClampedNdotL = saturate(NdotL);
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(S.V, H));
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), S.BaseColor, S.Metallic);
        float Lobe = DistributionGgx(NdotH, S.Roughness) *
                     VisibilitySmithGgxCorrelated(NdotV, ClampedNdotL, S.Roughness) * ClampedNdotL;
        float Band = smoothstep(0.15, 0.45, Lobe);
        Specular = FresnelSchlick(VdotH, F0) *
                   (Band * (1.0 - S.Roughness) * Globals.ToonSpecularParams.x * RampLit * 4.0);

        float MetalWeight = (Role == PartRoleMetal) ? max(S.Metallic, 0.85) : S.Metallic;
        uint MatCapIndex = (Material.MatCapBindlessIndex != 0xFFFFFFFFu) ? Material.MatCapBindlessIndex
                                                                     : Globals.ToonMatCapBindless;
        if (MetalWeight > 0.01 && MatCapIndex != 0xFFFFFFFFu) {
            float2 MatCapUv = float2(ViewN.x * 0.49 + 0.5, 0.5 - ViewN.y * 0.49);
            float3 MatCap =
                BindlessTextures[NonUniformResourceIndex(MatCapIndex)].SampleLevel(MatCapUv, 0.0).rgb;
            Diffuse = lerp(Diffuse, S.BaseColor * MatCap * 2.0,
                           saturate(MetalWeight * Globals.ToonSpecularParams.y));
        }
    }
    Specular *= SpecularScale;

    // --- 7. Depth-Offset screen-space rim light ---
    float3 Rim = float3(0.0, 0.0, 0.0);
    if (SceneDepthOk && Globals.ToonRimParams.w > 0.5 && Role != PartRoleEye && Role != PartRoleBrow) {
        float ViewNLength = length(ViewN.xy);
        if (ViewNLength > 1e-3) {
            float2 Direction = float2(ViewN.x, -ViewN.y) / ViewNLength;
            float2 Offset = Direction * Globals.ToonRimParams.x * DistanceScale * InverseViewport;
            float SceneDepth = SampleToonSceneViewDepth(Globals, ScreenUv + Offset);
            float Threshold = Globals.ToonRimParams.y * max(1.0, ViewDepth * 0.5);
            float RimMask =
                smoothstep(Threshold * 0.5, Threshold * 1.5, SceneDepth - ViewDepth) *
                saturate(ViewNLength * 1.5);
            float SideScale = lerp(Globals.ToonRimParams.z, 1.0, RampLit);
            // Keep the rim on the silhouette edge that faces the key light on screen. A light straight behind or in
            // front of the character has no screen direction, so the whole silhouette keeps its rim then.
            float3 ViewL = mul(Globals.CameraRelativeView, float4(S.L, 0.0)).xyz;
            float2 ScreenL = float2(ViewL.x, -ViewL.y);
            float ScreenLLength = length(ScreenL);
            // A back light wraps its rim further around the silhouette than a side light does.
            float BackLit = saturate(dot(S.L, -S.V));
            float Facing = smoothstep(-0.1 - 0.7 * BackLit, 0.5, dot(Direction, ScreenL / max(ScreenLLength, 1e-4)));
            float FacingMask = lerp(1.0, Facing, saturate(ScreenLLength * 2.0) * Globals.ToonLightLimitParams.y);
            Rim = Globals.ToonRimColorAndStrength.rgb *
                  lerp(S.BaseColor, float3(1.0, 1.0, 1.0), 0.5) *
                  (Globals.ToonRimColorAndStrength.w * RimMask * SideScale * FacingMask * Material.ToonParams.y);
        }
    }

    // --- 8. Character indirect light (Wuthering Waves UE Fest 2025 talk): head parts take the indirect
    //        light on a sphere around the head, every part's normal leans toward the camera, then the
    //        result is clamped in HSV against the sky's average so coloured skies cannot stain or crush
    //        the character, and skin keeps even less of the surrounding hue. ---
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
    // Inside a reflection probe box the probe's irradiance (and its own up/down average as the reference) replaces
    // the sky's, so a character indoors takes the room's darker, tinted fill.
    ProbeBlend Probes = ComputeProbeBlend(Globals, S.CameraRelativePosition);
    float3 Irradiance = SampleBlendedIrradiance(Globals, Probes, FlatN);
    float3 IrradianceRef = 0.5 * (SampleBlendedIrradiance(Globals, Probes, float3(0.0, 1.0, 0.0)) +
                                  SampleBlendedIrradiance(Globals, Probes, float3(0.0, -1.0, 0.0)));
    float3 IrradianceHsv = ToonRgbToHsv(Irradiance);
    float RefValue = max(IrradianceRef.r, max(IrradianceRef.g, IrradianceRef.b));
    IrradianceHsv.y = min(IrradianceHsv.y, Globals.ToonIndirectParams.z);
    if (Role == PartRoleFace || Role == PartRoleSkin) {
        IrradianceHsv.y *= Globals.ToonIndirectParams.w;
    }
    IrradianceHsv.z = clamp(IrradianceHsv.z, RefValue * Globals.ToonIndirectRangeAndSelfShadow.x,
                            RefValue * Globals.ToonIndirectRangeAndSelfShadow.y);
    Irradiance = ToonHsvToRgb(IrradianceHsv);

    float3 AmbientLight = Irradiance * (IblIntensity * Globals.ToonLightParams.y);
    float3 DirectLight = SunRadiance * (Globals.ToonLightParams.x / Pi);

    // Key light + sky fill together stay under LightMax (hue kept), like lilToon's light max limit, so lit skin
    // (BaseColor * total light) stays below tone-map white in strong sun. Darker scenes are untouched.
    float3 TotalLight = DirectLight + AmbientLight;
    float TotalPeak = max(TotalLight.r, max(TotalLight.g, TotalLight.b));
    if (TotalPeak > Globals.ToonLightLimitParams.x) {
        float Cap = Globals.ToonLightLimitParams.x / TotalPeak;
        DirectLight *= Cap;
        AmbientLight *= Cap;
    }
    DirectLight =
        max(DirectLight, float3(Globals.ToonLightParams.w, Globals.ToonLightParams.w, Globals.ToonLightParams.w));

    float ScreenAo = IsFaceLike ? 1.0 : lerp(1.0, S.ScreenAo, saturate(Globals.ToonScreenAoStrength));
    float3 Ambient = S.BaseColor * AmbientLight * (lerp(1.0, S.Ao, 0.5) * ScreenAo);

    return Diffuse * DirectLight + (Specular + Rim) * (DirectLight + AmbientLight * 0.5) + Ambient +
           S.Emissive;
}
