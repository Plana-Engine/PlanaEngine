#define REFLECTIONS_LIST_RAYS
#include "ScreenReflections.slang"

static const uint SceneRayMask = RayMaskStatic | RayMaskMoving | RayMaskLightSource;

#include "ProbeGi.slang"
#include "LocalLighting.slang"
#include "RayHitShading.slang"

static const float ReflectionTextureLod = 2.0;

// A ray only tells whether the sky is visible. Its colour is the baked reflection every other surface uses, which is
// already averaged over the roughness and leaves the sun to the sun light.
float3 SampleReflectedSky(GpuSceneGlobals Globals, ReflectionRay Reflection, float3 RayDirection) {
    if (Globals.HasPrefilteredCube == 0u) {
        return SampleSkyRadiance(Globals, RayDirection);
    }
    const float3 Mirror = normalize(CameraRelativeFromScreenView(Globals, Reflection.MirrorDirection));
    return SampleSkyReflection(Globals, Mirror, Reflection.Roughness * PrefilteredCubeMaxLod);
}

// A hit counts as visible when the depth of the picture there differs from its own by less than this share of it.
static const float VisibleHitDepthShare = 0.02;

// The colour of a hit that the camera sees too, with an alpha of 0 for one it does not see.
// Nor does it see a hit behind glass: that pixel shows the glass, which may be the bright pane of a lamp.
float4 SampleVisibleHit(GpuSceneGlobals Globals, float3 HitView, float3 RayDirection) {
    const float2 Uv = UvFromScreenView(HitView);
    if (HitView.z <= Push.Screen.NearPlane || any(Uv <= float2(0.0, 0.0)) || any(Uv >= float2(1.0, 1.0)) ||
        abs(DepthBehindScene(Uv, HitView.z)) > HitView.z * VisibleHitDepthShare || IsGlassAt(Uv)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    return SampleLastFrame(Globals, HitView, Uv, RayDirection);
}

ReflectionOutput TraceSceneReflection(GpuSceneGlobals Globals, ReflectionRay Reflection) {
    RayDesc Ray;
    Ray.Origin = CameraRelativeFromScreenView(Globals, Reflection.Start);
    Ray.Direction = normalize(CameraRelativeFromScreenView(Globals, Reflection.Direction));
    Ray.TMin = 0.0;
    Ray.TMax = GiMissDistance;
    RayQuery<RAY_FLAG_NONE> Query;
    TraceScene(Globals, Ray, SceneRayMask, Query);
    if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        ReflectionOutput Sky;
        Sky.Color = float4(SampleReflectedSky(Globals, Reflection, Ray.Direction), 1.0);
        Sky.HitDistance = GiMissDistance;
        return Sky;
    }
    ReflectionOutput Out;
    Out.HitDistance = Query.CommittedRayT();
    const uint InstanceIndex = Query.CommittedInstanceID() + Query.CommittedGeometryIndex();
    const uint SourceOfLight =
        Scene.Instances[InstanceIndex].SourceOfLight;
    const bool IsLightSource = SourceOfLight < Globals.LocalLightCount;
    const float3 HitView = ScreenViewFromWorldDirection(Globals, Ray.Origin + Ray.Direction * Out.HitDistance);
    // The last frame shows the whole glow of a light's mesh, not the share the light leaves over.
    Out.Color = IsLightSource ? float4(0.0, 0.0, 0.0, 0.0) : SampleVisibleHit(Globals, HitView, Reflection.Direction);
    // Lighting a hit takes a shadow ray per light, so only hits that the camera does not see are lit.
    if (Out.Color.a < 1.0) {
        float SourceShare = 1.0;
        if (IsLightSource) {
            const float3 N = CameraRelativeFromScreenView(Globals, Reflection.Normal);
            const float3 Mirror = CameraRelativeFromScreenView(Globals, Reflection.MirrorDirection);
            SourceShare = TracedHighlightShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin, N, Mirror,
                                               Reflection.Roughness);
        }
        bool BackFace;
        const float3 Lit = ShadeHit(Globals, Ray.Direction, Out.HitDistance, ReflectionTextureLod, InstanceIndex,
                                    Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), SourceShare,
                                    BackFace);
        Out.Color.rgb = lerp(Lit, Out.Color.rgb, Out.Color.a);
    }
    return Out;
}

void StoreTrace(uint2 Pixel, ReflectionOutput Traced) {
    Pass.TracedColor.Store(Pixel, Traced.Color);
    Pass.TracedDistance.Store(Pixel, Traced.HitDistance);
}

static const uint RaysPerGroup = 64u;

[shader("compute")]
[numthreads(8, 8, 1)]
void ListRaysMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint2 Pixel = DispatchThreadId.xy;
    const bool IsInside = all((float2(Pixel) + 0.5) * Push.OutputInverseResolution < 1.0);
    const bool HasRay = IsInside && MakeReflectionRay(Scene.Globals[0], Pixel, true).Valid;
    if (IsInside && !HasRay) {
        StoreTrace(Pixel, NoReflection());
    }
    const uint RayCount = WaveActiveCountBits(HasRay);
    if (RayCount == 0u) {
        return;
    }
    uint FirstRay = 0u;
    if (WaveIsFirstLane()) {
        InterlockedAdd(Pass.RayListSize[3], RayCount, FirstRay);
        InterlockedMax(Pass.RayListSize[0], (FirstRay + RayCount + RaysPerGroup - 1u) / RaysPerGroup);
        InterlockedMax(Pass.RayListSize[1], 1u);
        InterlockedMax(Pass.RayListSize[2], 1u);
    }
    const uint Place = WaveReadLaneFirst(FirstRay) + WavePrefixCountBits(HasRay);
    if (HasRay) {
        Pass.RayPixels[Place] = Pixel.x | (Pixel.y << 16u);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void TraceRaysMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    if (DispatchThreadId.x >= Pass.RayListSize[3]) {
        return;
    }
    const uint Packed = Pass.RayPixels[DispatchThreadId.x];
    const uint2 Pixel = uint2(Packed & 0xFFFFu, Packed >> 16u);
    GpuSceneGlobals Globals = Scene.Globals[0];
    ReflectionOutput Traced = TraceSceneReflection(Globals, MakeReflectionRay(Globals, Pixel, false));
    Traced.Color.a = 1.0;
    StoreTrace(Pixel, Traced);
}
