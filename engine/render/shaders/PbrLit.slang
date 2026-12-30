module PbrLit;

import PbrCommon;
import SceneBindings;
import MeshPlacement;
import SeaShore;
import SurfaceMaterial;

#include "FogVolume.slang"

[[vk::push_constant]] ConstantBuffer<PbrPushConstants> Push;

// The debug views have pipelines of their own, because the values they show would take registers in every lit pixel.
#ifdef DEBUG_VIEWS
static const bool HasDebugViews = true;
#else
static const bool HasDebugViews = false;
#endif

VisualizationMode ActiveVisualizationMode(GpuSceneGlobals Globals) {
    return HasDebugViews ? Globals.ViewMode : VisualizationMode::Lit;
}

#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "Decals.slang"
#include "WeatherSurface.slang"
#include "ReflectionProbes.slang"
#include "FogBeforeSurface.slang"
#include "ProbeGi.slang"
#include "GiUnderSky.slang"
#include "ClothFolds.slang"
#include "ToonShading.slang"

struct PbrVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] uint Normal : NORMAL0;
    [[vk::location(2)]] uint Tangent : TANGENT0;
    [[vk::location(3)]] float2 Uv0 : TEXCOORD0;
};

public struct PbrVertexOutput {
    public float4 Position : SV_Position;
    [[vk::location(0)]] public float3 CameraRelativePosition : TEXCOORD0;
    [[vk::location(1)]] public float3 WorldNormal : NORMAL0;
    [[vk::location(2)]] public float4 WorldTangent : TANGENT0;
    [[vk::location(3)]] public float2 Uv0 : TEXCOORD1;
    [[vk::location(4)]] public float2 Uv1 : TEXCOORD2;
    [[vk::location(5)]] public float4 VertexColor : COLOR0;
    [[vk::location(6)]] public float4 CurrentUnjitteredClip : TEXCOORD3;
    [[vk::location(7)]] public float4 PreviousUnjitteredClip : TEXCOORD4;
    [[vk::location(8)]] public nointerpolation uint InstanceIndex : TEXCOORD5;
};

static float TransparentReactive = 0.0;

public struct PbrTransparentOutput {
    public float4 HdrColor : SV_Target0;
    public float4 Reactive : SV_Target1;
};

public struct PbrFragmentOutput {
    public float4 HdrColor : SV_Target0;
    public float2 Velocity : SV_Target1;
};

PbrVertexOutput EvaluatePbrVertex(
    PbrVertexInput Input, uint VertexId, uint InstanceIndex, uint CopyIndex, bool OutlinePass
) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];

    GpuInstanceData Instance =
        Scene.Instances[InstanceIndex];
    MeshRoot Root = RootOf(Instance);
    if (Instance.FirstCopy != 0xFFFFFFFFu) {
        Root = PlaceCopy(Instance, Scene.MeshCopies
                                                  [Instance.FirstCopy + CopyIndex]);
    }
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];

    float3 PreviousLocalPosition = Input.Position;
    const float3 LocalN = DecodeOctahedralNormal(Input.Normal);
    const float4 LocalTangent = DecodeOctahedralTangent(Input.Tangent);
    float3 OutlineLocalN = LocalN;
    const bool IsDeformed = (Instance.Flags & InstanceFlagDeformed) != 0u;
    if (IsDeformed) {
        const GpuDeformedVertex Deformed =
            Scene.DeformedVertices
                                 [Instance.DeformedVertexBase + VertexId];
        PreviousLocalPosition = Deformed.PreviousPosition;
        OutlineLocalN = DecodeOctahedralNormal(Deformed.OutlineNormal);
    }

    float4 CameraRelativePosition = mul(Instance.CameraRelativeModel, float4(Input.Position, 1.0));
    float4 PreviousCameraRelativePosition =
        mul(Instance.PreviousCameraRelativeModel, float4(PreviousLocalPosition, 1.0));

    const DirectionTransform ModelDirections = DirectionTransform(Instance.CameraRelativeModel);
    float3 RawN = ModelDirections.TransformNormal(LocalN);
    float3 N = (dot(RawN, RawN) > 1e-12) ? normalize(RawN) : float3(0.0, 1.0, 0.0);
    float3 RawT = ModelDirections.TransformDirection(LocalTangent.xyz);
    float3 T = (dot(RawT, RawT) > 1e-12) ? normalize(RawT) : float3(1.0, 0.0, 0.0);
    float HandednessSign = LocalTangent.w * ModelDirections.MirrorSign;

    if (MovesInWind(Instance, Material)) {
        const float HeightM = CameraRelativePosition.y - Root.Position.y;
        CameraRelativePosition.xyz = BendInWind(
            CameraRelativePosition.xyz, Root.Position, N, Material,
            HoldPlantInWind(Globals, CurrentWind(Globals), Root.Position, HeightM));
        PreviousCameraRelativePosition.xyz = BendInWind(
            PreviousCameraRelativePosition.xyz, Root.PreviousPosition, N, Material,
            HoldPlantInWind(Globals, PreviousWind(Globals), Root.Position, HeightM));
    }

    float4 VColor = float4(1.0, 1.0, 1.0, 1.0);
    float2 Uv1 = 0.0;
    bool HasUv1 = false;
    if ((Instance.Flags & InstanceFlagHasExtra) != 0u) {
        uint LocalVertexIndex = VertexId;
        GpuExtraVertex Extra =
            Scene.ExtraVertices
                              [Instance.ExtraVertexBase + LocalVertexIndex];
        if ((Instance.Flags & InstanceFlagColor0) != 0u) {
            VColor = UnpackRgba8Unorm(Extra.Color0Rgba8);
        }
        if ((Instance.Flags & InstanceFlagUv1) != 0u) {
            Uv1 = Extra.GetUv1();
            HasUv1 = true;
        }
        if (!IsDeformed && (Instance.Flags & InstanceFlagOutlineNormal) != 0u) {
            OutlineLocalN = DecodeOctahedralNormal(Extra.OutlineNormal);
        }
    }

    float OutlineDepthBias = 0.0;
    if (OutlinePass) {
        float3 RawOutlineN = ModelDirections.TransformNormal(OutlineLocalN);
        float3 OutlineN = (dot(RawOutlineN, RawOutlineN) > 1e-12) ? normalize(RawOutlineN) : N;

        float FlattenViewZ = saturate(Globals.Toon.OutlineFlattenViewZBlend);
        if (FlattenViewZ > 1e-3) {
            float3 ViewRight = Globals.CameraRelativeView[0].xyz;
            float3 ViewUp = Globals.CameraRelativeView[1].xyz;
            float3 ViewBack = Globals.CameraRelativeView[2].xyz;
            float3 ViewOutlineN = float3(dot(ViewRight, OutlineN), dot(ViewUp, OutlineN), dot(ViewBack, OutlineN));
            ViewOutlineN.z = lerp(ViewOutlineN.z, -0.1, FlattenViewZ);
            if (dot(ViewOutlineN, ViewOutlineN) > 1e-8) {
                ViewOutlineN = normalize(ViewOutlineN);
                OutlineN = normalize(ViewRight * ViewOutlineN.x + ViewUp * ViewOutlineN.y + ViewBack * ViewOutlineN.z);
            }
        }

        float OutlineViewDepth = max(-mul(Globals.CameraRelativeView, CameraRelativePosition).z, 0.01);
        float PixelWorld =
            2.0 * SceneViewHalfExtentAt(Globals, OutlineViewDepth).y / max(Globals.ViewportSizeAndInverse.y, 1.0);
        float WidthScale = max(Material.GetOutlineWidthScale(), 0.0);
        if ((Instance.Flags & InstanceFlagColor0) != 0u) {
            WidthScale *= VColor.a;
        }
        float Fade = 1.0 - smoothstep(Globals.Toon.OutlineFadeStartM,
                                      max(Globals.Toon.OutlineFadeEndM, Globals.Toon.OutlineFadeStartM + 0.01),
                                      OutlineViewDepth);
        float WidthWorld =
            min(Globals.Toon.OutlineWidthPixels * PixelWorld, Globals.Toon.OutlineMaxWidthM) * WidthScale * Fade;
        CameraRelativePosition.xyz += OutlineN * WidthWorld;
        PreviousCameraRelativePosition.xyz += OutlineN * WidthWorld;
        OutlineDepthBias = Globals.Toon.OutlineDepthBiasNdc;
    }

    PbrVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, CameraRelativePosition);
    Out.Position.z += OutlineDepthBias * Out.Position.w;
    Out.CameraRelativePosition = CameraRelativePosition.xyz;
    Out.WorldNormal = N;
    Out.WorldTangent = float4(T, HandednessSign);
    Out.Uv0 = SurfaceUv(Globals, Material, Input.Uv0, CameraRelativePosition.xyz, N) * Instance.UvScale;
    // A mesh's second set is a layout or data of its own, so the size of the material's tiles leaves it alone.
    Out.Uv1 = HasUv1 ? Uv1 : Out.Uv0;
    Out.VertexColor = VColor * Instance.TintColor;
    Out.CurrentUnjitteredClip = mul(Globals.UnjitteredViewProj, CameraRelativePosition);
    Out.PreviousUnjitteredClip = mul(Globals.PreviousUnjitteredViewProj, PreviousCameraRelativePosition);
    Out.InstanceIndex = InstanceIndex;
    return Out;
}

float3 PartRoleDebugColor(uint Role) {
    if (Role == PartRoleFace) {
        return float3(1.0, 0.75, 0.6);
    } else if (Role == PartRoleSkin) {
        return float3(1.0, 0.4, 0.3);
    } else if (Role == PartRoleHair) {
        return float3(0.6, 0.3, 1.0);
    } else if (Role == PartRoleEye) {
        return float3(0.1, 0.9, 1.0);
    } else if (Role == PartRoleBrow) {
        return float3(1.0, 0.9, 0.1);
    } else if (Role == PartRoleCloth) {
        return float3(0.2, 0.8, 0.3);
    } else if (Role == PartRoleMetal) {
        return float3(0.2, 0.35, 1.0);
    }
    return float3(0.5, 0.5, 0.5);
}

float3 ShadingModelVisualizationColor(uint Model) {
    if (Model == ShadingModelToon) {
        return float3(1.0, 0.55, 0.15);
    } else if (Model == ShadingModelUnlit) {
        return float3(0.15, 0.85, 1.0);
    }
    return float3(0.7, 0.7, 0.7);
}

float3 MeshLodVisualizationColor(uint Lod) {
    if (Lod == 1u) {
        return float3(0.2, 1.0, 0.2);
    } else if (Lod == 2u) {
        return float3(1.0, 0.9, 0.1);
    } else if (Lod >= 3u) {
        return float3(1.0, 0.2, 0.15);
    }
    return float3(1.0, 1.0, 1.0);
}

float3 LightCountVisualizationColor(uint Count) {
    if (Count == 0u) {
        return float3(0.0, 0.0, 0.0);
    } else if (Count == 1u) {
        return float3(0.1, 0.3, 1.0);
    } else if (Count < 4u) {
        return float3(0.1, 0.9, 0.2);
    } else if (Count < 8u) {
        return float3(1.0, 0.85, 0.1);
    }
    return float3(1.0, 0.15, 0.1);
}

float3 MotionVisualizationColor(float2 VelocityPixels) {
    float Length = length(VelocityPixels);
    if (Length < 1e-3) {
        return float3(0.0, 0.0, 0.0);
    }
    float2 Direction = VelocityPixels / Length;
    float3 Hue = saturate(float3(0.5 + 0.5 * Direction.x, 0.5 + 0.5 * Direction.y, 0.5 - 0.5 * Direction.x));
    return Hue * saturate(Length / 32.0);
}

[shader("vertex")]
PbrVertexOutput VertexMain(PbrVertexInput Input,
                           uint VertexId : SV_VertexID,
                           uint InstanceId : SV_InstanceID,
                           uint BaseInstance : SV_StartInstanceLocation) {
    uint InstanceIndex = (Push.UseExplicitInstance != 0u) ? Push.ExplicitInstanceIndex : BaseInstance;
    return EvaluatePbrVertex(Input, VertexId, InstanceIndex, InstanceId, false);
}

[shader("vertex")]
PbrVertexOutput OutlineVertexMain(PbrVertexInput Input,
                                  uint VertexId : SV_VertexID,
                                  uint InstanceId : SV_InstanceID,
                                  uint BaseInstance : SV_StartInstanceLocation) {
    uint InstanceIndex = (Push.UseExplicitInstance != 0u) ? Push.ExplicitInstanceIndex : BaseInstance;
    return EvaluatePbrVertex(Input, VertexId, InstanceIndex, InstanceId, true);
}

GiLight LoadGiLookup(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    float4 Stored = float4(0.0, 0.0, 0.0, 0.0);
    if (Globals.HasGiLookup != 0u) {
        Stored = Lighting.GiLookup.Load(
            int3(int2(FragmentCoordinate), 0));
    }
    GiLight Light;
    Light.OutsideShare = Stored.a > 0.0 ? 0.0 : 1.0;
    Light.Irradiance = Stored.rgb;
    Light.ReflectedLuminance = Stored.a;
    return Light;
}

// Without rays every rect light takes its shadow from its shadow map.
Optional<TracedRectLightShadow> LoadRectLightShadow(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.HasRectLightDiffuse == 0u) {
        return none;
    }
    const int3 At = int3(int2(FragmentCoordinate), 0);
    TracedRectLightShadow Shadow;
    Shadow.Diffuse = Lighting.RectLightDiffuse.Load(At).rgb;
    Shadow.Specular = Lighting.RectLightSpecular.Load(At).rgb;
    return Shadow;
}

float2 SampleScreenOcclusion(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.HasScreenOcclusion == 0u || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return float2(1.0, 1.0);
    }
    return Lighting.ScreenOcclusion
        .SampleLevel(Lighting.NearestClamp, FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, 0.0)
        .rg;
}

static const float SameReflectorDepthShare = 0.002;

// A pixel has one reflection, traced from the front pane of glass or, where there is none, from the opaque surface.
float4 SampleScreenReflection(GpuSceneGlobals Globals, float4 FragmentPosition) {
    const bool Transparent = (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u;
    const bool HasGlass = Globals.HasReflectionDepth != 0u;
    if (Globals.HasScreenReflection == 0u || (Transparent && !HasGlass)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 FragmentCoordinate = FragmentPosition.xy;
    if (HasGlass) {
        const float Traced = LinearizeSceneDepth(
            Globals, Lighting.ReflectionDepth
                         .SampleLevel(Lighting.NearestClamp, FragmentCoordinate * Globals.ViewportSizeAndInverse.zw,
                             0.0)
                         .r);
        const float Own = LinearizeSceneDepth(Globals, FragmentPosition.z);
        if (abs(Traced - Own) > Own * SameReflectorDepthShare) {
            return float4(0.0, 0.0, 0.0, 0.0);
        }
    }
    float4 Reflection = Lighting.ScreenReflection
                            .SampleLevel(Lighting.LinearClamp, FragmentCoordinate * Globals.ViewportSizeAndInverse.zw,
                                0.0);
    return float4(max(Reflection.rgb, float3(0.0, 0.0, 0.0)), saturate(Reflection.a));
}

// Glass: how much light the surface reflects. Opacity thins the body colour, not the reflection on the surface.
static bool ShadesGlass = false;
// Rain leaves drops on glass, but not on other see-through surfaces, such as a river.
static bool HoldsDrops = false;
static float3 GlassSpecularWeight = float3(0.0, 0.0, 0.0);

static const float MaxProbeRelight = 2.0;

// The sky knows nothing of the houses in front of it, and a reflection probe holds the light of the place where it was
// captured, so a dark corner would reflect a bright street. The probes of the global illumination know how bright it is
// around the reflected direction here; the reflection takes the ratio to the light it was captured in.
float RelightProbeReflection(GiLight Light, float3 CapturedIrradiance) {
    if (!Light.IsInGrid()) {
        return 1.0;
    }
    return min(Light.ReflectedLuminance / max(Luminance(CapturedIrradiance), 1e-4), MaxProbeRelight);
}

// What occlusion leaves of the light once light from the occluders themselves is counted, fitted to path traced scenes:
// J. Jimenez et al., "Practical Real-Time Strategies for Accurate Indirect Occlusion" (SIGGRAPH 2016).
float3 ComputeMultiBounceOcclusion(float Ao, float3 Albedo) {
    const float3 A = 2.0404 * Albedo - 0.3324;
    const float3 B = -4.7951 * Albedo + 0.6417;
    const float3 C = 2.7552 * Albedo + 0.6903;
    return max(float3(Ao, Ao, Ao), ((Ao * A + B) * Ao + C) * Ao);
}

float ComputeSpecularOcclusion(float NdotV, float Ao, float Roughness) {
    return saturate(pow(NdotV + Ao, exp2(-16.0 * Roughness - 1.0)) - 1.0 + Ao);
}

float SampleShadowCascadePcf(GpuSceneGlobals Globals, uint CascadeIndex, float3 CameraRelativePosition,
                             float3 GeomNormal, float3 LightDirection, uint ReceiverCharacter) {
    if (CascadeIndex >= Globals.CascadeCount) {
        return 1.0;
    }

    float CascadeScale = float(1u << CascadeIndex);
    float3 BiasedPosition =
        CameraRelativePosition + GeomNormal * (Globals.ShadowNormalBias * CascadeScale);
    float4 ShadowClip = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition, 1.0));
    float3 ShadowNdc = ShadowClip.xyz / max(ShadowClip.w, 1e-6);

    float2 ShadowUv = float2(ShadowNdc.x * 0.5 + 0.5, 0.5 - ShadowNdc.y * 0.5);
    if (ShadowUv.x <= 0.002 || ShadowUv.x >= 0.998 || ShadowUv.y <= 0.002 ||
        ShadowUv.y >= 0.998 || ShadowNdc.z < 0.0 || ShadowNdc.z >= 1.0) {
        return 1.0;
    }

    float4 ClipAlongLight = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition + LightDirection, 1.0));
    float3 Across =
        normalize(cross(LightDirection, (abs(LightDirection.y) < 0.99) ? float3(0.0, 1.0, 0.0)
                                                                         : float3(1.0, 0.0, 0.0)));
    float4 ClipAcross = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition + Across, 1.0));
    float DepthPerMeter = abs(ClipAlongLight.z - ShadowClip.z);
    float UvPerMeter = 0.5 * length(ClipAcross.xy - ShadowClip.xy);
    float TexelMeters = Globals.SunShadowTexel * Globals.SunShadowFilterScale / max(UvPerMeter, 1e-6);
    float NdotL = saturate(dot(GeomNormal, LightDirection));
    float TangentAngle = min(sqrt(max(1.0 - NdotL * NdotL, 0.0)) / max(NdotL, 1e-3), 5.0);
    float SlopeBiasMeters = TexelMeters * (0.5 + 2.0 * TangentAngle);
    float RefDepth = saturate(ShadowNdc.z - SlopeBiasMeters * DepthPerMeter);

    const ShadowMaps Maps = {Lighting.ShadowArray, Lighting.CascadeCasterMaps, Globals.HasCascadeCasterMaps != 0u};
    return SampleShadowSmooth(Maps, ShadowUv, Globals.SunShadowTexel, Globals.SunShadowFilterScale, float2(0.0, 0.0),
                              float2(1.0, 1.0), float(CascadeIndex), RefDepth, ReceiverCharacter);
}

float EvaluateDirectionalShadow(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 GeomNormal,
                                float3 LightDirection, uint ReceiverCharacter = NoCharacter) {
    if (Globals.CascadeCount == 0u) {
        return 1.0;
    }

    float ViewDistance = length(CameraRelativePosition);
    uint CascadeIndex = Globals.CascadeCount - 1u;
    if (ViewDistance < Globals.CascadeEndDistances.x) {
        CascadeIndex = 0u;
    } else if (Globals.CascadeCount > 1u && ViewDistance < Globals.CascadeEndDistances.y) {
        CascadeIndex = 1u;
    } else if (Globals.CascadeCount > 2u && ViewDistance < Globals.CascadeEndDistances.z) {
        CascadeIndex = 2u;
    } else if (Globals.CascadeCount > 3u && ViewDistance < Globals.CascadeEndDistances.w) {
        CascadeIndex = 3u;
    } else {
        return 1.0;
    }

    const float SplitEnd = Globals.CascadeEndDistances[CascadeIndex];
    const float SplitStart = (CascadeIndex == 0u) ? 0.0 : Globals.CascadeEndDistances[CascadeIndex - 1u];
    const float BlendBand = max((SplitEnd - SplitStart) * 0.12, 0.25);
    const float OwnShare =
        (CascadeIndex + 1u < Globals.CascadeCount) ? saturate((SplitEnd - ViewDistance) / BlendBand) : 1.0;
    // One loop, not two calls: the shadow filter is a large part of what a lit shader takes to compile.
    const uint LastCascade = (OwnShare < 1.0) ? CascadeIndex + 1u : CascadeIndex;
    float Shadow = 0.0;
    for (uint Cascade = CascadeIndex; Cascade <= LastCascade; ++Cascade) {
        Shadow += SampleShadowCascadePcf(Globals, Cascade, CameraRelativePosition, GeomNormal, LightDirection,
                                         ReceiverCharacter) *
                  ((Cascade == CascadeIndex) ? OwnShare : 1.0 - OwnShare);
    }
    return Shadow;
}

// Traced where the frame has rays and this surface is the one in the depth image, otherwise from the shadow maps.
float EvaluateSunVisibility(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 CameraRelativePosition,
                            float3 GeomNormal, float3 LightDirection) {
    if (Globals.HasSunVisibility == 0u || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return EvaluateDirectionalShadow(Globals, CameraRelativePosition, GeomNormal, LightDirection);
    }
    // Rays see flat triangles. Where a round surface is grazed by the sun, those that turn away from it would be dark.
    static const float GrazingCos = 0.02; // the rays take the normal from the depth, which is not exact
    const float3 Across = normalize(cross(ddx(CameraRelativePosition), ddy(CameraRelativePosition)));
    const float3 Facet = dot(Across, GeomNormal) < 0.0 ? -Across : Across;
    const bool OnlyFacetTurnsAway =
        dot(Facet, LightDirection) < GrazingCos && dot(GeomNormal, LightDirection) > GrazingCos;
    const float Traced =
        OnlyFacetTurnsAway ? 1.0 : Lighting.SunVisibility.Load(int3(int2(FragmentCoordinate), 0)).r;
    if ((Globals.RaysMissCasters == 0u && !OnlyFacetTurnsAway) || Traced <= 0.0) {
        return Traced;
    }
    return min(Traced, EvaluateDirectionalShadow(Globals, CameraRelativePosition, GeomNormal, LightDirection));
}

// Sunlight on the far side of a leaf that comes out here.
float3 EvaluateLeafSunlight(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 GeomN, PbrSurface Surface,
                            float Translucency, float3 L, float3 SunRadiance) {
    const float LightOnFarSide = saturate(-dot(Surface.N, L));
    if (Translucency <= 0.0 || LightOnFarSide <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    const float3 TowardSun = dot(GeomN, L) < 0.0 ? -GeomN : GeomN;
    const float Visibility = EvaluateDirectionalShadow(Globals, CameraRelativePosition, TowardSun, L);
    return Surface.DiffuseAlbedo / Pi * (Translucency * LightOnFarSide * Visibility) * SunRadiance;
}

struct SurfaceFrame {
    float3 GeomN;
    float3 T;
    float3 B;
};

SurfaceFrame ComputeSurfaceFrame(PbrVertexOutput Input, GpuMaterialData Material, bool IsFrontFace) {
    SurfaceFrame Frame;
    Frame.GeomN = normalize(Input.WorldNormal);
    float FaceSign = 1.0;
    if (!IsFrontFace && (Material.MaterialFlags & MaterialFlagDoubleSided) != 0u) {
        Frame.GeomN = -Frame.GeomN;
        FaceSign = -1.0;
    }

    float3 T = (Input.WorldTangent.xyz * FaceSign) -
               Frame.GeomN * dot(Frame.GeomN, Input.WorldTangent.xyz * FaceSign);
    float TLengthSquared = dot(T, T);
    Frame.T = (TLengthSquared > 1e-6)
                  ? (T * rsqrt(TLengthSquared))
                  : normalize((abs(Frame.GeomN.y) < 0.99) ? cross(float3(0.0, 1.0, 0.0), Frame.GeomN)
                                                          : cross(float3(1.0, 0.0, 0.0), Frame.GeomN));
    Frame.B = cross(Frame.GeomN, Frame.T) * (Input.WorldTangent.w * FaceSign);
    return Frame;
}

float3 DecodeNormalMap(float4 Texel) {
    float2 Xy = Texel.xy * 2.0 - 1.0;
    return float3(Xy, sqrt(saturate(1.0 - dot(Xy, Xy))));
}

// Fine marks that repeat over a surface, so that it stays crisp when the texels of its own textures are large.
struct SurfaceDetail {
    float3 Normal;
    float Brightness; // of the base color, 1 = unchanged
};

// Red and green hold a normal map, blue the brightness, where 128 of 255 leaves the color as it is.
SurfaceDetail SampleDetail(GpuMaterialData Material, float2 Uv, float MipBias) {
    SurfaceDetail Detail = {float3(0.0, 0.0, 1.0), 1.0};
    if (Material.DetailBindlessIndex == InvalidBindlessIndex) {
        return Detail;
    }
    const float4 Texel =
        TableTexture(Material.DetailBindlessIndex).SampleBias(Uv * Material.DetailUvScale, MipBias);
    Detail.Normal = DecodeNormalMap(Texel);
    Detail.Normal.xy *= Material.DetailStrength;
    Detail.Normal = normalize(Detail.Normal);
    Detail.Brightness = max(0.0, lerp(1.0, Texel.b * (255.0 / 128.0), Material.DetailStrength));
    return Detail;
}

float3 SampleShadingNormal(GpuMaterialData Material, SurfaceDetail Detail, SurfaceFrame Frame, float2 Uv,
                           float MipBias) {
    float3 NormalMapSample =
        DecodeNormalMap(TableTexture(Material.NormalBindlessIndex)
            .SampleBias(Uv, MipBias));
    NormalMapSample.xy *= Material.EmissiveNitsAndNormalScale.w;
    if (Material.DetailBindlessIndex != InvalidBindlessIndex) {
        float3 Base = normalize(NormalMapSample) + float3(0.0, 0.0, 1.0);
        float3 Reoriented = Detail.Normal * float3(-1.0, -1.0, 1.0);
        NormalMapSample = Base * dot(Base, Reoriented) / Base.z - Reoriented;
    }
    return normalize(Frame.T * NormalMapSample.x + Frame.B * NormalMapSample.y + Frame.GeomN * NormalMapSample.z);
}

float SampleRoughness(GpuMaterialData Material, float2 Uv, float MipBias) {
    float OrmRoughness = TableTexture(Material.OrmBindlessIndex).SampleBias(Uv, MipBias).g;
    return clamp(OrmRoughness * Material.GetRoughnessFactor(), 0.045, 1.0);
}

static const uint NoLocalLight = 0xFFFFFFFFu;

struct ToonKeyLight {
    float3 L;
    float3 Radiance;
    float CastShadow;
    uint LightIndex;
};

ToonKeyLight EvaluateToonKeyLight(GpuSceneGlobals Globals, float3 P, float3 GeomN, uint Character) {
    ToonKeyLight Key;
    Key.L = normalize(Globals.DirectionToSunAndIntensity.xyz);
    Key.Radiance = Globals.SunColorAndIblIntensity.rgb * Globals.DirectionToSunAndIntensity.w;
    Key.LightIndex = NoLocalLight;
    if (Globals.LocalLightCount == 0u || Globals.ToonKeyLightIndex >= Globals.LocalLightCount) {
        Key.CastShadow = EvaluateDirectionalShadow(Globals, P, GeomN, Key.L, Character);
        return Key;
    }
    Key.LightIndex = Globals.ToonKeyLightIndex;
    GpuLocalLight Light = LoadLocalLight(Globals, Key.LightIndex);
    float3 LocalL;
    float3 LocalRadiance;
    if (!EvaluatePointOrSpotLight(Light, P, LocalL, LocalRadiance)) {
        LocalRadiance = float3(0.0, 0.0, 0.0);
    }
    float3 ToKey = Light.PositionAndRange.xyz - P;
    Key.L = (dot(ToKey, ToKey) > 1e-8) ? normalize(ToKey) : Key.L;
    Key.Radiance = LocalRadiance;
    Key.CastShadow = EvaluateLocalShadow(Globals, Light, P, GeomN, Character);
    return Key;
}

uint ResolveShadingModel(GpuInstanceData Instance, GpuMaterialData Material) {
    if ((Instance.Flags & InstanceFlagOverrideShading) != 0u) {
        return (Instance.Flags >> InstanceOverrideModelShift) & InstanceOverrideModelMask;
    }
    return Material.ShadingModel;
}

float2 ComputeAlbedoUv(PbrVertexOutput Input, GpuSceneGlobals Globals, GpuMaterialData Material,
                       GpuInstanceData Instance, SurfaceFrame Frame) {
    const float3 V = normalize(-Input.CameraRelativePosition);
    const EyeSurface Eye = {Input.Uv0, Input.Uv1, V, Frame.T, Frame.B, Frame.GeomN};
    return Input.Uv0 + ComputeEyeParallaxOffset(Globals, Material, Instance, Eye);
}

// How a surface that turns within the pixel, such as a distant wire, reflects its surroundings on average. The grazing
// rim that mirrors them is then thinner than a pixel, and a single sample would give the whole pixel its brightness.
struct PixelFootprint {
    float NdotVSpread; // half of how much N.V changes across the pixel
    float NormalVariance;

    float AverageNdotV(float NdotV) {
        const float Mean = (abs(NdotV) < NdotVSpread)
            ? (NdotV + NdotVSpread) * (NdotV + NdotVSpread) / (4.0 * NdotVSpread)
            : NdotV;
        return max(Mean, 1e-4);
    }

    // Y. Tokuyoshi and A. S. Kaplanyan, "Improved Geometric Specular Antialiasing" (2019).
    float WidenRoughness(float Roughness) {
        const float MostAddedAlphaSquared = 0.18;
        const float Alpha = Roughness * Roughness;
        return sqrt(sqrt(saturate(Alpha * Alpha + min(2.0 * NormalVariance, MostAddedAlphaSquared))));
    }
};

PixelFootprint MeasurePixelFootprint(float3 GeomNDx, float3 GeomNDy, float3 V) {
    PixelFootprint Footprint;
    Footprint.NdotVSpread = 0.5 * (abs(dot(GeomNDx, V)) + abs(dot(GeomNDy, V)));
    Footprint.NormalVariance = (dot(GeomNDx, GeomNDx) + dot(GeomNDy, GeomNDy)) / 12.0;
    return Footprint;
}

// Where the line of sight meets the relief of a scanned surface (N. Tatarchuk, "Practical Parallax Occlusion Mapping",
// 2006). Only what the lit, normal and roughness passes read from textures follows the relief. Depth, and with it
// ambient occlusion, shadows, decals and what a traced ray hits, stays that of the flat mesh.
float2 TraceRelief(PbrVertexOutput Input, GpuMaterialData Material, float3 GeomN, float3 V) {
    const float3 PositionDx = ddx(Input.CameraRelativePosition);
    const float3 PositionDy = ddy(Input.CameraRelativePosition);
    const float2 UvDx = ddx(Input.Uv0);
    const float2 UvDy = ddy(Input.Uv0);
    const float DepthM = Material.GetReliefDepthM();
    if (DepthM <= 0.0) {
        return Input.Uv0;
    }
    // How the texture moves along the surface while the line of sight sinks from the mesh to the bottom of the relief.
    const float NdotV = dot(GeomN, V);
    const float3 AlongM = (GeomN * NdotV - V) / max(NdotV, 0.12) * DepthM;
    const float Xx = dot(PositionDx, PositionDx);
    const float Xy = dot(PositionDx, PositionDy);
    const float Yy = dot(PositionDy, PositionDy);
    const float AlongX = dot(AlongM, PositionDx);
    const float AlongY = dot(AlongM, PositionDy);
    const float2 DeepestOffset =
        ((Yy * AlongX - Xy * AlongY) * UvDx + (Xx * AlongY - Xy * AlongX) * UvDy) / max(Xx * Yy - Xy * Xy, 1e-20);

    TableTexture AlbedoAndHeight = TableTexture(Material.AlbedoBindlessIndex);
    float2 SizeTexels;
    AlbedoAndHeight.GetDimensions(SizeTexels.x, SizeTexels.y);
    const float2 TexelsDx = UvDx * SizeTexels;
    const float2 TexelsDy = UvDy * SizeTexels;
    const float Lod = max(0.5 * log2(max(dot(TexelsDx, TexelsDx), dot(TexelsDy, TexelsDy))), 0.0);
    const float OffsetTexels = length(DeepestOffset * SizeTexels) * exp2(-Lod);
    // Flattens with distance and is gone where the whole depth moves nothing by more than a texel of the drawn mip.
    const float Strength = saturate(OffsetTexels - 1.0);
    if (Strength <= 0.0) {
        return Input.Uv0;
    }
    const uint StepCount = uint(clamp(OffsetTexels * 0.7, 4.0, 32.0));
    const float StepDepth = 1.0 / float(StepCount);
    float RayDepth = 0.0;
    float Gap = 1.0 - AlbedoAndHeight.SampleLevel(Input.Uv0, Lod).a;
    float PreviousGap = Gap;
    for (uint Step = 0u; Step < StepCount && Gap > 0.0; ++Step) {
        PreviousGap = Gap;
        RayDepth += StepDepth;
        Gap = 1.0 - AlbedoAndHeight.SampleLevel(Input.Uv0 + DeepestOffset * RayDepth, Lod).a - RayDepth;
    }
    const float HitDepth = RayDepth - StepDepth * saturate(Gap / min(Gap - PreviousGap, -1e-5));
    return Input.Uv0 + DeepestOffset * (saturate(HitDepth) * Strength);
}

struct MaterialSurface {
    SurfaceFrame Frame;
    float2 AlbedoUv;
    float4 BaseColor;
    float3 Emissive;
    float3 N;
    float3 V;
    float Metallic;
    float Roughness;
    float Ao;
    float3 DielectricF0;
    float SnowHold;
    PixelFootprint Footprint;
};

// The lit passes and the normal and roughness passes all read a surface here, so they always agree about it.
MaterialSurface EvaluateMaterialSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput MeshInput,
    bool IsFrontFace,
    GpuSceneGlobals Globals,
    GpuInstanceData Instance,
    GpuMaterialData Material,
    TSurface SurfaceShader
) {
    MaterialSurface Surface;
    Surface.Frame = ComputeSurfaceFrame(MeshInput, Material, IsFrontFace);
    const float3 GeomNDx = ddx(Surface.Frame.GeomN);
    const float3 GeomNDy = ddy(Surface.Frame.GeomN);
    Surface.V = (Globals.CameraOrthographic != 0u)
        ? Globals.CameraRelativeView[2].xyz
        : normalize(Globals.ShadingEyePosition.xyz - MeshInput.CameraRelativePosition);
    PbrVertexOutput Input = MeshInput;
    Input.Uv0 = TraceRelief(MeshInput, Material, Surface.Frame.GeomN, Surface.V);
    Surface.AlbedoUv = ComputeAlbedoUv(Input, Globals, Material, Instance, Surface.Frame);
    Surface.Footprint = MeasurePixelFootprint(GeomNDx, GeomNDy, Surface.V);

    float3 OrmSample =
        TableTexture(Material.OrmBindlessIndex)
            .SampleBias(Input.Uv0, Globals.MaterialMipBias).rgb;
    float3 EmissiveNits =
        TableTexture(Material.EmissiveBindlessIndex)
            .SampleBias(Input.Uv0, Globals.MaterialMipBias).rgb *
        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale;
    if ((Instance.Flags & InstanceFlagLightSource) != 0u) {
        EmissiveNits *= Globals.LightSourceShare;
    }

    SurfaceEvaluationInput EvaluationInput;
    EvaluationInput.Ripples.Exist = Globals.HasWaterRipple != 0u;
    EvaluationInput.Ripples.Corner = Globals.WaterRippleCorner;
    EvaluationInput.Sea.HasWaves = Globals.HasSeaWaves != 0u;
    EvaluationInput.Sea.PatchSizesM = Globals.SeaPatchSizesM;
    EvaluationInput.Sea.LevelY = Globals.SeaLevelY;
    EvaluationInput.Sea.AxisX = Globals.SeaAxisX;
    EvaluationInput.Sea.Origin = Globals.SeaOrigin;
    EvaluationInput.Sea.Shore.Data = Globals.SeaShore;
    const bool SeesSceneBehind = (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u;
    EvaluationInput.Behind.IsSeen =
        SeesSceneBehind && Globals.HasSceneBehindColor != 0u && Globals.HasPrepassDepth != 0u;
    EvaluationInput.Behind.CameraExposure = Globals.CameraExposure;
    EvaluationInput.Behind.ViewProj = Globals.UnjitteredViewProj;
    EvaluationInput.Behind.InverseViewProj = Globals.InverseViewProj;
    EvaluationInput.FragmentUv = Input.Position.xy * Globals.ViewportSizeAndInverse.zw;
    EvaluationInput.CameraRelativePosition = Input.CameraRelativePosition;
    EvaluationInput.WrappedWorldPosition = Input.CameraRelativePosition + Globals.PatternOriginAndTime.xyz;
    EvaluationInput.GeomNormal = Surface.Frame.GeomN;
    const SurfaceDetail Detail = SampleDetail(Material, Input.Uv0, Globals.MaterialMipBias);
    EvaluationInput.ShadingNormal =
        SampleShadingNormal(Material, Detail, Surface.Frame, Input.Uv0, Globals.MaterialMipBias);
    EvaluationInput.ViewDirection = Surface.V;
    EvaluationInput.Uv0 = Input.Uv0;
    EvaluationInput.Uv1 = Input.Uv1;
    EvaluationInput.VertexColor = Input.VertexColor;
    EvaluationInput.ShaderParams = Instance.ShaderParams;
    EvaluationInput.BaseColor =
        TableTexture(Material.AlbedoBindlessIndex)
            .SampleBias(Surface.AlbedoUv, Globals.MaterialMipBias) *
        Material.BaseColorFactor * Input.VertexColor;
    EvaluationInput.BaseColor.rgb *= Detail.Brightness;
    EvaluationInput.EmissiveNits = EmissiveNits;
    EvaluationInput.Metallic = saturate(OrmSample.b * Material.GetMetallicFactor());
    EvaluationInput.Roughness = SampleRoughness(Material, Input.Uv0, Globals.MaterialMipBias);
    EvaluationInput.Ao = lerp(1.0, OrmSample.r, saturate(Material.GetOcclusionStrength()));
    EvaluationInput.DielectricF0 = Material.DielectricSpecular.rgb;
    EvaluationInput.TimeSec = Globals.PatternOriginAndTime.w;
    EvaluationInput.Material = Material;

    SurfaceEvaluationOutput EvaluationOutput = SurfaceShader.EvaluateSurface(EvaluationInput);
    Surface.BaseColor = EvaluationOutput.BaseColor;
    Surface.Emissive = EvaluationOutput.EmissiveNits * Globals.CameraExposure;
    Surface.N = EvaluationOutput.ShadingNormal;
    Surface.Metallic = saturate(EvaluationOutput.Metallic);
    Surface.Roughness = clamp(EvaluationOutput.Roughness, 0.045, 1.0);
    Surface.Ao = saturate(EvaluationOutput.Ao);
    TransparentReactive = saturate(EvaluationOutput.Reactive);
    Surface.DielectricF0 = saturate(EvaluationOutput.DielectricF0);
    Surface.SnowHold = EvaluationOutput.SnowHold;

    if (IsCutOut(Material, TableTexture(Material.AlbedoBindlessIndex), Surface.AlbedoUv,
                 Surface.BaseColor.a)) {
        discard;
    }
    return Surface;
}

struct SurfaceDecals {
    DecalBlend Blend;
    float WetDarkening;
    float WaterCoverage;
    float Snow; // share of the surface under snow that lies still
};

// Large where no wave of the sea has been lately.
float SinceWetBySeaSec(GpuSceneGlobals Globals, float3 CameraRelativePosition) {
    SeaShore Beach;
    Beach.Data = Globals.SeaShore;
    const float OverStillM = CameraRelativePosition.y - Globals.SeaLevelY;
    const float HighestWaveM = 2.0 * Beach.Data.WaveHeightM;
    if (!Beach.Exists() || OverStillM > HighestWaveM) {
        return 1000.0;
    }
    const float2 From = CameraRelativePosition.xz - Globals.SeaOrigin;
    const float2 SeaAxisZ = float2(-Globals.SeaAxisX.y, Globals.SeaAxisX.x);
    const float2 OnSea = float2(dot(From, Globals.SeaAxisX), dot(From, SeaAxisZ));
    const ShoreWater Water = Beach.At(OnSea, 0.0);
    // What stands on the beach is wet as high as the water that runs around it is deep.
    const float SheetTopM = 0.15 - min(Water.DepthM, 0.0);
    const bool UnderWaves = OverStillM < (Water.DepthM > 0.0 ? 0.6 * Beach.Data.WaveHeightM : SheetTopM);
    return UnderWaves ? Water.SinceWetSec : 1000.0;
}

GroundRole GroundRoleOf(GpuInstanceData Instance, GpuMaterialData Material) {
    GroundRole Role;
    Role.IsSnow = (Instance.Flags & InstanceFlagSnow) != 0u;
    Role.KeepsSnow = Role.IsSnow || (Instance.Flags & (InstanceFlagDeformed | InstanceFlagParticle)) == 0u;
    Role.Sways = MovesInWind(Instance, Material);
    return Role;
}

// What leans away from the viewer is not seen, and a normal that does so finds no light to mirror. The surface itself
// may be seen from as low as it is.
float3 FaceViewer(float3 N, float3 GeomN, float3 V) {
    const float LeastCos = clamp(dot(GeomN, V), 0.0, 0.02);
    return normalize(N + V * max(LeastCos - dot(N, V), 0.0));
}

// Snow and mud that stick to feet and legs, in patches that move with the skin.
void ApplyCoating(inout MaterialSurface Surface, GpuInstanceData Instance, PbrVertexOutput Input) {
    static const float3 MudColor = float3(0.085, 0.062, 0.044);
    static const float MudRoughness = 0.6;
    if (max(Instance.Coating.x, Instance.Coating.y) <= 0.0) {
        return;
    }
    const float3 Feet = mul(Instance.CameraRelativeModel, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    const float AboveM = Input.CameraRelativePosition.y - Feet.y;
    const float Up = AboveM / Instance.Coating.z;
    if (Up >= 1.5) {
        return;
    }
    const float2 Place = 2.0 * Input.Uv0;
    const float Patches = 0.6 * GroundNoise(Place, 0.0625, 95u) + 0.4 * GroundNoise(Place, 0.015625, 96u);
    const float2 Held = Instance.Coating.xy * (1.0 - smoothstep(0.2, 1.5, Up)) * float2(1.0, 1.25);
    const float2 Share = smoothstep(Patches - 0.1, Patches + 0.1, Held) * step(1e-3, Held);
    const float3 Colors[2] = { MudColor, FreshSnowColor };
    const float2 Roughnesses = float2(MudRoughness, FreshSnowRoughness);
    [unroll]
    for (uint Layer = 0u; Layer < 2u; ++Layer) {
        const float Covered = Layer == 0u ? Share.y : Share.x;
        Surface.BaseColor.rgb = lerp(Surface.BaseColor.rgb, Colors[Layer], Covered);
        Surface.Roughness = lerp(Surface.Roughness, Roughnesses[Layer], Covered);
        Surface.Metallic *= 1.0 - Covered;
    }
}

// Decals, then the weather on top of them.
SurfaceDecals ApplyDecals(
    inout MaterialSurface Surface,
    PbrVertexOutput Input,
    GpuSceneGlobals Globals,
    GpuMaterialData Material,
    GpuInstanceData Instance,
    float3 PositionDx,
    float3 PositionDy
) {
    const GroundRole Role = GroundRoleOf(Instance, Material);
    ApplyCoating(Surface, Instance, Input);
    SurfaceDecals Decals;
    Decals.Blend = NoDecals();
    Decals.WetDarkening = 1.0;
    Decals.WaterCoverage = 0.0;
    const bool SeesThrough = (Material.MaterialFlags & MaterialFlagAlphaBlend) != 0u; // glass, and the sea itself
    const float SinceWetSec = SeesThrough ? 1000.0 : SinceWetBySeaSec(Globals, Input.CameraRelativePosition);
    if (SinceWetSec < 60.0) {
        const WetSurface Wet = WetFromWaves(Surface.N, Surface.Frame.GeomN, Surface.Roughness, Surface.Metallic,
                                            SinceWetSec);
        Surface.N = Wet.N;
        Surface.Roughness = Wet.Roughness;
        Surface.BaseColor.rgb *= Wet.Darkening;
        Decals.WetDarkening = Wet.Darkening;
    }
    if (Globals.DecalCount > 0u) {
        Decals.Blend = EvaluateDecals(Globals, Input.Position.xy, Input.CameraRelativePosition, Surface.Frame.GeomN,
                                      PositionDx, PositionDy, SeesThrough);
        Surface.BaseColor.rgb = lerp(Surface.BaseColor.rgb, Decals.Blend.Color, Decals.Blend.Coverage);
        Surface.Roughness = lerp(Surface.Roughness, Decals.Blend.Roughness, Decals.Blend.RoughnessWeight);
    }
    WeatheredSurface Weathered;
    Weathered.Snow = 0.0;
    Decals.Snow = 0.0;
    float Soaked = 1.0;
    const bool IsMarked = Globals.HasGroundMarks != 0u && Role.TakesMarks();
    if ((max(Globals.GroundWetness, Globals.SnowCover) > 0.0 || IsMarked) && !SeesThrough) {
        const float PixelM = max(length(PositionDx), length(PositionDy));
        Weathered = EvaluateWeatheredSurface(Globals, Input.CameraRelativePosition, Surface.Frame.GeomN, Surface.N,
                                             PixelM, Surface.SnowHold, Role);
        if (any(Weathered.MudSlope != 0.0)) {
            const float3 Pressed = Surface.N - float3(Weathered.MudSlope.x, 0.0, Weathered.MudSlope.y);
            Surface.N = FaceViewer(normalize(Pressed), Surface.Frame.GeomN, Surface.V);
        }
        Surface.Ao *= Weathered.MudAo;
        if (Weathered.Wetness > Decals.Blend.Wetness) {
            Decals.Blend.Wetness = Weathered.Wetness;
            Decals.Blend.WaterNormal = Weathered.WaterNormal;
            Soaked = Weathered.Soaked;
        }
    }
    if (HoldsDrops && Role.KeepsSnow && Globals.GroundWetness > 0.0) {
        const float PixelM = max(length(PositionDx), length(PositionDy));
        const DropsOnGlass Drops = EvaluateDropsOnGlass(Globals, Input.CameraRelativePosition, Surface.Frame.GeomN,
                                                        Surface.N, PixelM);
        Surface.N = Drops.N;
        Surface.Roughness = lerp(Surface.Roughness, 0.08, Drops.Coverage);
        Surface.BaseColor = lerp(Surface.BaseColor, Drops.Lens, Drops.Coverage);
    }
    if (Decals.Blend.Wetness > 0.0) {
        const WetSurface Wet = WetTheSurface(Surface.N, Decals.Blend.WaterNormal, Surface.Roughness,
                                             Surface.Metallic, Decals.Blend.Wetness);
        Surface.N = FaceViewer(Wet.N, Surface.Frame.GeomN, Surface.V);
        Surface.Roughness = Wet.Roughness;
        Surface.BaseColor.rgb *= Wet.Darkening;
        Decals.WetDarkening *= pow(Wet.Darkening, Soaked);
        Decals.WaterCoverage = Wet.WaterCoverage;
    }
    if (Weathered.Snow > 0.0) {
        const float Snow = Weathered.Snow;
        Decals.Snow = Role.Sways ? 0.0 : Snow;
        Surface.BaseColor.rgb = lerp(Surface.BaseColor.rgb, Weathered.SnowColor, Snow);
        Surface.Roughness = lerp(Surface.Roughness, Weathered.SnowRoughness, Snow);
        Surface.Metallic *= 1.0 - Snow;
        Surface.Ao = lerp(Surface.Ao, Weathered.SnowAo, Snow);
        Surface.N = FaceViewer(normalize(lerp(Surface.N, Weathered.SnowNormal, Snow)), Surface.Frame.GeomN, Surface.V);
        Decals.WaterCoverage *= 1.0 - Snow;
        Decals.WetDarkening = lerp(Decals.WetDarkening, 1.0, Snow);
        Decals.Blend.Color = lerp(Decals.Blend.Color, Weathered.SnowColor, Snow);
        Decals.Blend.Coverage = lerp(Decals.Blend.Coverage, 1.0, Snow);
    }
    return Decals;
}

// ReadsScreenLight: the surface is the one in the depth and normal prepass, so the light that passes gathered for that
// image is its own.
public PbrFragmentOutput
EvaluatePbrFragmentWithSurface<TSurface : ISurfaceMaterial, let IncludeToon : bool, let ReadsScreenLight : bool>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];

    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    MaterialSurface Evaluated =
        EvaluateMaterialSurface<TSurface>(Input, IsFrontFace, Globals, Instance, Material, SurfaceShader);
    float3 SurfaceBaseColor = Evaluated.BaseColor.rgb;
    const SurfaceDecals AppliedDecals =
        ApplyDecals(Evaluated, Input, Globals, Material, Instance, PositionDx, PositionDy);
    const DecalBlend Decals = AppliedDecals.Blend;
    const float WetDarkening = AppliedDecals.WetDarkening;
    const float WaterCoverage = AppliedDecals.WaterCoverage;

    const float2 AlbedoUv = Evaluated.AlbedoUv;
    const float3 GeomN = Evaluated.Frame.GeomN;
    const float3 T = Evaluated.Frame.T;
    const float3 B = Evaluated.Frame.B;
    const float3 V = Evaluated.V;
    float4 BaseColor = Evaluated.BaseColor;
    float3 Emissive = Evaluated.Emissive;
    float3 N = Evaluated.N;
    float Metallic = Evaluated.Metallic;
    float Roughness = Evaluated.Roughness;
    float Ao = Evaluated.Ao;

    const VisualizationMode Mode = ActiveVisualizationMode(Globals);
    bool NeutralMaterial = Mode == VisualizationMode::LightingOnly || Mode == VisualizationMode::DetailLighting;
    float3 MaterialBaseColor = BaseColor.rgb;
    if (NeutralMaterial) {
        BaseColor.rgb = float3(0.5, 0.5, 0.5);
        Metallic = 0.0;
        Emissive = float3(0.0, 0.0, 0.0);
        if (Mode == VisualizationMode::LightingOnly) {
            N = GeomN;
        }
    }

    uint ShadingModel = ResolveShadingModel(Instance, Material);
    const ClothFolds Folds = SampleClothFolds(Instance, Input.Uv0, Input.WorldTangent.w, T, B, N);

    float3 L = normalize(Globals.DirectionToSunAndIntensity.xyz);
    float SunIntensity = Globals.DirectionToSunAndIntensity.w;
    float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunIntensity;

    float3 FinalHdr = float3(0.0, 0.0, 0.0);
    float3 ToonDebugColor = float3(0.0, 0.0, 0.0);
    float2 ScreenOcclusion = SampleScreenOcclusion(Globals, Input.Position.xy);
    float4 ScreenReflection = float4(0.0, 0.0, 0.0, 0.0);

    if (ShadingModel == ShadingModelUnlit) {
        FinalHdr = BaseColor.rgb + Emissive;
    } else if (IncludeToon && ShadingModel == ShadingModelToon) {
        ToonSurface Surface;
        Surface.BaseColor = BaseColor.rgb;
        Surface.ShadeTextureColor =
            TableTexture(Material.CustomBindlessIndex)
                .SampleBias(AlbedoUv, Globals.MaterialMipBias).rgb;
        float3 ShadeRatio = saturate(Surface.ShadeTextureColor / max(SurfaceBaseColor, float3(1e-3, 1e-3, 1e-3)));
        Surface.ShadeTextureColor = lerp(Surface.ShadeTextureColor, Decals.Color * ShadeRatio, Decals.Coverage) *
                                    WetDarkening;
        if (NeutralMaterial) {
            Surface.ShadeTextureColor = BaseColor.rgb;
        }
        Surface.Emissive = Emissive;
        Surface.FoldSlope = Folds.N - N;
        Surface.FoldDepth = Folds.Depth;
        // The other parts of the look keep the plain cloth, as a rim along every fold would look like glass.
        Surface.N = N;
        Surface.GeomN = GeomN;
        Surface.T = T;
        Surface.B = B;
        Surface.V = V;
        Surface.CameraRelativePosition = Input.CameraRelativePosition;
        Surface.Uv0 = Input.Uv0;
        Surface.OnIris = Input.Uv1;
        Surface.FragmentCoordinate = Input.Position.xy;
        Surface.Roughness = Roughness;
        Surface.Metallic = Metallic;
        Surface.Ao = Ao;
        Surface.AllowSceneDepth = (Push.PassFlags & PassFlagNoSceneDepth) == 0u;
        Surface.ScreenAo = ScreenOcclusion.x;
        Surface.ContactShadow = ScreenOcclusion.y;
        ToonKeyLight Key = EvaluateToonKeyLight(Globals, Input.CameraRelativePosition, GeomN,
                                                Instance.GetShadowCharacter());
        Surface.L = Key.L;
        Surface.KeyRadiance = Key.Radiance;
        if (Key.LightIndex != NoLocalLight) {
            Surface.ContactShadow = 1.0;
        }
        FinalHdr = EvaluateToonShading(Globals, Instance, Material, Surface, Key.CastShadow, ToonDebugColor);
        if (Globals.LocalLightCount > 0u) {
            FinalHdr += EvaluateLocalLightsToon(Globals, Input.Position.xy, Input.CameraRelativePosition, N, GeomN, V,
                                                BaseColor.rgb, Key.LightIndex, ToonLightMax(Globals));
        }
    } else {
        N = Folds.N;
        float NdotV = Evaluated.Footprint.AverageNdotV(dot(N, V));
        float3 F0 = lerp(lerp(Evaluated.DielectricF0, BaseColor.rgb, Metallic), WaterSpecular, WaterCoverage);
        float F90 = lerp(lerp(Material.DielectricSpecular.a, 1.0, Metallic), 1.0, WaterCoverage);

        const float2 EnvironmentBrdf =
            Lighting.BrdfLut
                .SampleLevel(Lighting.LinearClamp, float2(NdotV, Evaluated.Footprint.WidenRoughness(Roughness)), 0.0)
                .rg;

        PbrSurface Surface;
        Surface.N = N;
        Surface.V = V;
        Surface.NdotV = NdotV;
        Surface.DiffuseAlbedo = BaseColor.rgb * (1.0 - Metallic) * (ShadesGlass ? BaseColor.a : 1.0);
        Surface.F0 = F0;
        Surface.F90 = F90;
        Surface.Roughness = Roughness;
        Surface.EnergyCompensation = ComputeEnergyCompensation(F0, EnvironmentBrdf);
        Surface.ClearcoatFactor = Material.GetClearcoatFactor();
        Surface.ClearcoatRoughness = Material.GetClearcoatRoughness();
        Surface.GeomN = GeomN;
        Surface.BumpAlphaSquared = ComputeBumpAlphaSquared(GeomN, N);
        Surface.ClearcoatNdotV = max(dot(GeomN, V), 1e-4);
        Surface.HighlightShare = 1.0;
        Surface.ClearcoatHighlightShare = 1.0;

        float Shadow =
            (dot(N, L) > 0.0 && dot(GeomN, L) > 0.0)
                ? EvaluateSunVisibility(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, L) *
                      ScreenOcclusion.y
                : 0.0;
        float3 DirectLighting = EvaluatePbrDirectLight(Surface, L, SunRadiance * Shadow);
        if (AppliedDecals.Snow > 0.0 && Shadow > 0.0) {
            const float PixelM = max(length(PositionDx), length(PositionDy));
            const float2 WrappedXzM = (Input.CameraRelativePosition + Globals.PatternOriginAndTime.xyz).xz;
            DirectLighting += SunRadiance * (Shadow * AppliedDecals.Snow * saturate(dot(GeomN, L)) *
                                             SnowSparkle(WrappedXzM, GeomN, normalize(V + L), PixelM));
        }
        DirectLighting += EvaluateLeafSunlight(Globals, Input.CameraRelativePosition, GeomN, Surface,
                                               Material.Translucency, L, SunRadiance);

        float3 FAmbient = FresnelSchlickRoughness(NdotV, F0, Roughness);

        ProbeBlend Probes = ComputeProbeBlend(Globals, Input.CameraRelativePosition);
        float3 Irradiance = SampleBlendedIrradiance(Globals, Probes, N);

        float3 R = reflect(-V, N);
        const GiLight Gi = ReadsScreenLight ? LoadGiLookup(Globals, Input.Position.xy)
                                            : SampleGiLightUnderSky(Globals, Input.CameraRelativePosition, N, R, V);
        float3 DiffuseIrradiance = Gi.IsInGrid() ? Gi.Irradiance : Irradiance;
        if (Material.Translucency > 0.0) {
            // The lookup knows only the light in front of a leaf. Behind it the light is dimmed as much.
            const float Dimmed =
                Gi.IsInGrid() ? saturate(Luminance(Gi.Irradiance) / max(Luminance(Irradiance), 1e-4)) : 1.0;
            DiffuseIrradiance += SampleBlendedIrradiance(Globals, Probes, -N) * (Material.Translucency * Dimmed);
        }
        const float ProbeRelight = RelightProbeReflection(Gi, SampleBlendedIrradiance(Globals, Probes, R));
        float3 PrefilteredSpecular =
            SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, R, Roughness * PrefilteredCubeMaxLod) *
            ProbeRelight;

        float HorizonOcclusion = saturate(1.0 + dot(R, GeomN));
        HorizonOcclusion *= HorizonOcclusion;

        float3 SpecularWeight = FAmbient * EnvironmentBrdf.x + F90 * EnvironmentBrdf.y;
        float Ems = 1.0 - (EnvironmentBrdf.x + EnvironmentBrdf.y);
        float3 FresnelAverage = F0 + (1.0 - F0) / 21.0;
        float3 MultiScatter = SpecularWeight * FresnelAverage * Ems / (1.0 - Ems * FresnelAverage);
        float3 AmbientDiffuse =
            (max(1.0 - SpecularWeight - MultiScatter, 0.0) * Surface.DiffuseAlbedo + MultiScatter) *
            DiffuseIrradiance;
        float3 AmbientSpecular = PrefilteredSpecular * SpecularWeight * HorizonOcclusion;
        float ScreenAo = ScreenOcclusion.x;
        ScreenReflection = SampleScreenReflection(Globals, Input.Position);
        if (ShadesGlass) {
            GlassSpecularWeight = SpecularWeight;
            Emissive *= BaseColor.a;
        }
        const bool HasClearcoat = Surface.ClearcoatFactor > 0.0;
        float BaseScreenReflection = HasClearcoat ? 0.0 : ScreenReflection.a;
        float3 DiffuseOcclusion = ComputeMultiBounceOcclusion(ScreenAo, Surface.DiffuseAlbedo);
        float3 Ambient = (AmbientDiffuse * DiffuseOcclusion + AmbientSpecular *
                                                          ComputeSpecularOcclusion(NdotV, ScreenAo, Roughness) *
                                                          (1.0 - BaseScreenReflection)) *
                             Ao +
                         ScreenReflection.rgb * SpecularWeight * (BaseScreenReflection * Ao);
        if (HasClearcoat) {
            float CoatFresnel = ClearcoatFresnel(Surface.ClearcoatNdotV, Surface.ClearcoatFactor);
            float3 CoatR = reflect(-V, Surface.GeomN);
            float3 CoatProbe =
                SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, CoatR,
                                      Surface.ClearcoatRoughness * PrefilteredCubeMaxLod) *
                ProbeRelight *
                ComputeSpecularOcclusion(Surface.ClearcoatNdotV, ScreenAo, Surface.ClearcoatRoughness);
            float3 Coat = (CoatProbe * (1.0 - ScreenReflection.a) +
                           ScreenReflection.rgb * ScreenReflection.a) *
                          (CoatFresnel * Ao);
            Ambient = Ambient * (1.0 - CoatFresnel) + Coat;
        }

        FinalHdr = DirectLighting + Ambient + Emissive;
        if (Globals.LocalLightCount > 0u) {
            Optional<TracedRectLightShadow> RectLightShadow = none;
            if (ReadsScreenLight) {
                RectLightShadow = LoadRectLightShadow(Globals, Input.Position.xy);
            }
            FinalHdr +=
                EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface,
                                       ScreenReflection.a, RectLightShadow);
        }
    }

    float2 Velocity = float2(2.0, 2.0);
    if (Input.CurrentUnjitteredClip.w > 1e-3 && Input.PreviousUnjitteredClip.w > 1e-3) {
        float2 CurrentUv =
            float2((Input.CurrentUnjitteredClip.x / Input.CurrentUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.CurrentUnjitteredClip.y / Input.CurrentUnjitteredClip.w) * 0.5);
        float2 PreviousUv =
            float2((Input.PreviousUnjitteredClip.x / Input.PreviousUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.PreviousUnjitteredClip.y / Input.PreviousUnjitteredClip.w) * 0.5);
        Velocity = CurrentUv - PreviousUv;
    }

    float VisualizationShape = 0.35 + 0.65 * saturate(dot(N, V));
    if (Mode == VisualizationMode::WorldNormal) {
        FinalHdr = N * 0.5 + 0.5;
    } else if (Mode == VisualizationMode::OrmMaterial) {
        FinalHdr = float3(Ao, Roughness, Metallic);
    } else if (Mode == VisualizationMode::ScreenOcclusion) {
        FinalHdr = float3(ScreenOcclusion.x, ScreenOcclusion.y, 0.0);
    } else if (Mode == VisualizationMode::ToonRamp || Mode == VisualizationMode::ToonShadow ||
               Mode == VisualizationMode::ToonFaceSdf || Mode == VisualizationMode::ToonTones) {
        FinalHdr = ToonDebugColor;
    } else if (Mode == VisualizationMode::PartRole) {
        FinalHdr =
            (ShadingModel == ShadingModelToon) ? PartRoleDebugColor(Material.PartRole) : float3(0.05, 0.05, 0.05);
    } else if (Mode == VisualizationMode::CsmCascades) {
        float ViewDistance = length(Input.CameraRelativePosition);
        if (ViewDistance < Globals.CascadeEndDistances.x) {
            FinalHdr *= float3(1.2, 0.6, 0.6);
        } else if (ViewDistance < Globals.CascadeEndDistances.y) {
            FinalHdr *= float3(0.6, 1.2, 0.6);
        } else if (ViewDistance < Globals.CascadeEndDistances.z) {
            FinalHdr *= float3(0.6, 0.8, 1.3);
        } else {
            FinalHdr *= float3(1.2, 1.1, 0.5);
        }
    } else if (Mode == VisualizationMode::Unlit) {
        FinalHdr = MaterialBaseColor + Emissive;
    } else if (Mode == VisualizationMode::BaseColor) {
        FinalHdr = MaterialBaseColor;
    } else if (Mode == VisualizationMode::Roughness) {
        FinalHdr = float3(Roughness, Roughness, Roughness);
    } else if (Mode == VisualizationMode::Metallic) {
        FinalHdr = float3(Metallic, Metallic, Metallic);
    } else if (Mode == VisualizationMode::ShadingModel) {
        FinalHdr = ShadingModelVisualizationColor(ShadingModel) * VisualizationShape;
    } else if (Mode == VisualizationMode::Wireframe) {
        FinalHdr = ((Push.PassFlags & PassFlagWireframe) != 0u) ? float3(0.3, 0.9, 1.0)
                                                                 : float3(0.06, 0.06, 0.07) * VisualizationShape;
    } else if (Mode == VisualizationMode::MeshLod) {
        uint Lod = (Instance.Flags >> InstanceLodLevelShift) & InstanceLodLevelMask;
        FinalHdr = MeshLodVisualizationColor(Lod) * VisualizationShape;
    } else if (Mode == VisualizationMode::SceneDepth) {
        float ViewDistance = length(Input.CameraRelativePosition);
        float Near = 1.0 - saturate(log2(1.0 + ViewDistance) / log2(1001.0));
        FinalHdr = float3(Near, Near, Near);
    } else if (Mode == VisualizationMode::MotionVectors) {
        float2 VelocityPixels = (Velocity.x > 1.5) ? float2(0.0, 0.0) : Velocity * Globals.ViewportSizeAndInverse.xy;
        FinalHdr = MotionVisualizationColor(VelocityPixels);
    } else if (Mode == VisualizationMode::ScreenReflections) {
        FinalHdr = ScreenReflection.rgb * ScreenReflection.a;
    } else if (Mode == VisualizationMode::LightComplexity) {
        uint LightCount = 0u;
        if (Globals.LocalLightCount > 0u) {
            LightCount = LoadLocalLightCluster(Globals, Input.Position.xy, Input.CameraRelativePosition).y;
        }
        FinalHdr = LightCountVisualizationColor(LightCount) * VisualizationShape;
    }

    PbrFragmentOutput Out;
    Out.HdrColor = float4(LimitToSceneColorRange(max(FinalHdr, float3(0.0, 0.0, 0.0))), BaseColor.a);
    Out.Velocity = Velocity;
    return Out;
}

public PbrTransparentOutput EvaluatePbrTransparentWithSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    ShadesGlass = true;
    PbrFragmentOutput Output = EvaluatePbrFragmentWithSurface<TSurface, true, false>(Input, IsFrontFace, SurfaceShader);
    float Alpha = saturate(Output.HdrColor.a);
    if (any(GlassSpecularWeight > 0.0)) {
        const float Reflected = saturate(Luminance(GlassSpecularWeight));
        Alpha = max(1.0 - (1.0 - Alpha) * (1.0 - Reflected), 1e-3);
        Output.HdrColor.rgb /= Alpha;
    }
    if ((Push.PassFlags & PassFlagSeeThrough) != 0u) {
        GpuSceneGlobals SeeThroughGlobals =
            Scene.Globals[0];
        GpuInstanceData Instance =
            Scene.Instances[Input.InstanceIndex];
        float SeeThroughFade = EvaluateToonSeeThroughFade(SeeThroughGlobals, Instance, Input.Position.xy,
                                                          Input.CameraRelativePosition);
        Alpha *= Push.PassAlphaScale * SeeThroughFade;
    }
    float3 Color = Output.HdrColor.rgb;
    GpuSceneGlobals Globals = Scene.Globals[0];
    if ((Push.PassFlags & PassFlagApplyFog) != 0u) {
        float ViewDepth = -mul(Globals.CameraRelativeView, float4(Input.CameraRelativePosition, 1.0)).z;
        const float4 Volume = FogAndAirInFrontOf(Globals, Input.Position.xy, ViewDepth);
        Color = Color * Volume.a + Volume.rgb;
    }
    PbrTransparentOutput Result;
    Result.HdrColor = float4(Color, Alpha);
    Result.Reactive = float4(TransparentReactive, 0.0, 0.0, Alpha);
    return Result;
}

[shader("fragment")]
PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<DefaultSurfaceMaterial, true, false>(Input, IsFrontFace,
                                                                               DefaultSurfaceMaterial());
}

[shader("fragment")]
PbrFragmentOutput FragmentMainWithoutToon(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<DefaultSurfaceMaterial, false, true>(Input, IsFrontFace,
                                                                               DefaultSurfaceMaterial());
}

[shader("fragment")]
PbrTransparentOutput FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    HoldsDrops = true;
    return EvaluatePbrTransparentWithSurface<DefaultSurfaceMaterial>(Input, IsFrontFace, DefaultSurfaceMaterial());
}

// A pixel this keeps and the lit pass discards stays black, because the lit pass starts from this depth.
[shader("fragment")]
void FragmentMainDepthOnly(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        const float2 AlbedoUv =
            ComputeAlbedoUv(Input, Globals, Material, Instance, ComputeSurfaceFrame(Input, Material, IsFrontFace));
        float Alpha =
            TableTexture(Material.AlbedoBindlessIndex)
                .SampleBias(AlbedoUv, Globals.MaterialMipBias).a *
            Material.BaseColorFactor.a * Input.VertexColor.a;
        if (IsCutOut(Material, TableTexture(Material.AlbedoBindlessIndex), AlbedoUv,
                     Alpha)) {
            discard;
        }
    }
}

// For the depth of a surface whose own shader may cut holes. What only the light needs is compiled away.
public void CutHolesWithSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];
    EvaluateMaterialSurface<TSurface>(Input, IsFrontFace, Globals, Instance, Material, SurfaceShader);
}

PrepassSurface EvaluatePrepassSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    GpuInstanceData Instance,
    TSurface SurfaceShader
) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];
    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    MaterialSurface Surface =
        EvaluateMaterialSurface<TSurface>(Input, IsFrontFace, Globals, Instance, Material, SurfaceShader);
    const uint ShadingModel = ResolveShadingModel(Instance, Material);
    if (ShadingModel == ShadingModelToon || ShadingModel == ShadingModelUnlit) {
        return PrepassSurface(Surface.N, 1.0, false, false);
    }
    if (Material.GetClearcoatFactor() > 0.0) {
        return PrepassSurface(Surface.Frame.GeomN, Material.GetClearcoatRoughness(), false, false);
    }
    ApplyDecals(Surface, Input, Globals, Material, Instance, PositionDx, PositionDy);
    return PrepassSurface(Surface.N, Surface.Roughness, false, false);
}

public float4 EvaluateOpaqueNormalRoughnessWithSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    PrepassSurface Surface = EvaluatePrepassSurface<TSurface>(Input, IsFrontFace, Instance, SurfaceShader);
    Surface.IsLightSource = (Instance.Flags & InstanceFlagLightSource) != 0u;
    return Surface.Pack();
}

public float4 EvaluateGlassNormalRoughnessWithSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    PrepassSurface Surface = EvaluatePrepassSurface<TSurface>(Input, IsFrontFace, Instance, SurfaceShader);
    Surface.IsGlass = true;
    return Surface.Pack();
}

[shader("fragment")]
float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateOpaqueNormalRoughnessWithSurface<DefaultSurfaceMaterial>(Input, IsFrontFace,
                                                                            DefaultSurfaceMaterial());
}

[shader("fragment")]
float4 FragmentMainGlassNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateGlassNormalRoughnessWithSurface<DefaultSurfaceMaterial>(Input, IsFrontFace,
                                                                           DefaultSurfaceMaterial());
}

[shader("fragment")]
PbrFragmentOutput OutlineFragmentMain(PbrVertexOutput Input) {
    GpuSceneGlobals Globals =
        Scene.Globals[0];
    GpuInstanceData Instance =
        Scene.Instances[Input.InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];

    float4 AlbedoSample =
        TableTexture(Material.AlbedoBindlessIndex)
            .SampleBias(Input.Uv0, Globals.MaterialMipBias);
    float4 BaseColor = AlbedoSample * Material.BaseColorFactor * float4(Input.VertexColor.rgb, 1.0);
    if (IsCutOut(Material, TableTexture(Material.AlbedoBindlessIndex), Input.Uv0,
                 BaseColor.a)) {
        discard;
    }
    if (Material.ToonControlBindlessIndex != 0xFFFFFFFFu) {
        float OutlineMask =
            TableTexture(Material.ToonControlBindlessIndex)
                .SampleBias(Input.Uv0, Globals.MaterialMipBias).a;
        if (OutlineMask < 0.02) {
            discard;
        }
    }

    float3 Emissive =
        TableTexture(Material.EmissiveBindlessIndex)
            .SampleBias(Input.Uv0, Globals.MaterialMipBias).rgb *
        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale * Globals.CameraExposure;
    float3 RichBase = lerp(BaseColor.rgb, BaseColor.rgb * BaseColor.rgb, 0.40);
    float3 Tint = lerp(Globals.Toon.OutlineTint, Material.OutlineColor.rgb,
                       saturate(Material.OutlineColor.a));
    ToonKeyLight Key = EvaluateToonKeyLight(Globals, Input.CameraRelativePosition, normalize(Input.WorldNormal),
                                            Instance.GetShadowCharacter());
    float KeyVisibility = lerp(1.0, Key.CastShadow, saturate(Material.GetShadowScale()));
    float3 V = (Globals.CameraOrthographic != 0u)
        ? Globals.CameraRelativeView[2].xyz
        : normalize(Globals.ShadingEyePosition.xyz - Input.CameraRelativePosition);
    ProbeBlend Probes = ComputeProbeBlend(Globals, Input.CameraRelativePosition);
    float3 Irradiance =
        SampleToonIrradiance(Globals, Probes, Input.CameraRelativePosition, V, float3(0.0, 1.0, 0.0));
    float3 Light =
        Key.Radiance * (KeyVisibility * Globals.Toon.DirectScale / Pi) * 0.6 + Irradiance * Globals.Toon.AmbientScale;

    float2 Velocity = float2(2.0, 2.0);
    if (Input.CurrentUnjitteredClip.w > 1e-3 && Input.PreviousUnjitteredClip.w > 1e-3) {
        float2 CurrentUv =
            float2((Input.CurrentUnjitteredClip.x / Input.CurrentUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.CurrentUnjitteredClip.y / Input.CurrentUnjitteredClip.w) * 0.5);
        float2 PreviousUv =
            float2((Input.PreviousUnjitteredClip.x / Input.PreviousUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.PreviousUnjitteredClip.y / Input.PreviousUnjitteredClip.w) * 0.5);
        Velocity = CurrentUv - PreviousUv;
    }

    PbrFragmentOutput Out;
    Out.HdrColor = float4(max(RichBase * Tint * Light + Emissive * 0.35, float3(0.0, 0.0, 0.0)), 1.0);
    Out.Velocity = Velocity;
    return Out;
}
