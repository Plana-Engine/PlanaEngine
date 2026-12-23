#include "ScreenReflections.slang"

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskStatic | RayMaskDeformed | RayMaskLightSource;

#include "ProbeGi.slang"
#include "LocalLighting.slang"
#include "RayHitShading.slang"

static const float ReflectionTextureLod = 2.0;

// A ray only tells whether the sky is visible. Its colour is the baked reflection every other surface uses, which is
// already averaged over the roughness and leaves the sun to the sun light.
float3 SampleReflectedSky(GpuSceneGlobals Globals, ReflectionRay Reflection, float3 RayDirection) {
    if (Globals.PrefilteredCubeBindless == 0xFFFFFFFFu) {
        return SampleSkyRadiance(Globals, RayDirection);
    }
    const float3 Mirror = normalize(CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection));
    return BindlessCubemaps[NonUniformResourceIndex(Globals.PrefilteredCubeBindless)]
               .SampleLevel(Mirror, Reflection.Roughness * PrefilteredCubeMaxLod)
               .rgb *
           Globals.SunColorAndIblIntensity.w;
}

ReflectionOutput TraceSceneReflection(GpuSceneGlobals Globals, ReflectionRay Reflection) {
    RayDesc Ray;
    Ray.Origin = CameraRelativeFromViewPosition(Globals, Reflection.Start);
    Ray.Direction = normalize(CameraRelativeFromViewPosition(Globals, Reflection.Direction));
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
    bool BackFace;
    ReflectionOutput Out;
    Out.HitDistance = Query.CommittedRayT();
    Out.Color.a = 1.0;
    const uint InstanceIndex = Query.CommittedInstanceID() + Query.CommittedGeometryIndex();
    const uint SourceOfLight =
        InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex].SourceOfLight;
    float SourceShare = 1.0;
    if (SourceOfLight < Globals.LocalLightCount) {
        const float3 N = CameraRelativeFromViewPosition(Globals, Reflection.Normal);
        const float3 Mirror = CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection);
        SourceShare = TracedHighlightShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin, N, Mirror,
                                           Reflection.Roughness);
    }
    Out.Color.rgb = ShadeHit(Globals, Ray.Direction, ReflectionTextureLod, InstanceIndex,
                             Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), SourceShare,
                             BackFace);
    return Out;
}

[shader("fragment")]
ReflectionOutput TraceWithRaysMain(FullscreenOutput Input) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy));
    if (!Ray.Valid) {
        return NoReflection();
    }
    const ReflectionOutput Screen = SampleScreenHit(Globals, Ray);
    ReflectionOutput Out = Screen;
    if (Screen.Color.a < 1.0) {
        const ReflectionOutput Scene = TraceSceneReflection(Globals, Ray);
        Out.Color.rgb = lerp(Scene.Color.rgb, Screen.Color.rgb, Screen.Color.a);
        Out.HitDistance = lerp(Scene.HitDistance, Screen.HitDistance, Screen.Color.a);
    }
    Out.Color.a = Ray.RoughnessFade;
    return Out;
}

float BlockerDistance(GpuSceneGlobals Globals, float3 Origin, float3 Direction, float Distance, uint Mask) {
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> Query;
    RayDesc Ray;
    Ray.Origin = Origin;
    Ray.Direction = Direction;
    Ray.TMin = 0.0;
    Ray.TMax = Distance;
    TraceScene(Globals, Ray, Mask, Query);
    return Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? max(Query.CommittedRayT(), 1e-6) : 0.0;
}

float3 FaceNormal(float2 Uv, float3 P) {
    const float2 Px = float2(Push.OutputInverseResolution.x, 0.0);
    const float2 Py = float2(0.0, Push.OutputInverseResolution.y);
    const float3 Left = ViewPositionFromUv(Uv - Px, ViewDepthFromDevice(SampleDeviceDepth(Uv - Px)));
    const float3 Right = ViewPositionFromUv(Uv + Px, ViewDepthFromDevice(SampleDeviceDepth(Uv + Px)));
    const float3 Up = ViewPositionFromUv(Uv - Py, ViewDepthFromDevice(SampleDeviceDepth(Uv - Py)));
    const float3 Down = ViewPositionFromUv(Uv + Py, ViewDepthFromDevice(SampleDeviceDepth(Uv + Py)));
    const float3 Dx = abs(Right.z - P.z) < abs(P.z - Left.z) ? Right - P : P - Left;
    const float3 Dy = abs(Down.z - P.z) < abs(P.z - Up.z) ? Down - P : P - Up;
    const float3 N = cross(Dy, Dx);
    const float LengthSquared = dot(N, N);
    const float3 Unit = LengthSquared < 1e-20 ? TowardEye(P) : N * rsqrt(LengthSquared);
    return dot(Unit, P) > 0.0 ? -Unit : Unit;
}

// Two numbers from 0 to 1 for every pixel. The four pixels of a quad and the frames after each other spread evenly.
float2 QuadNoise(uint2 Pixel, float Salt) {
    const float2 Quad = float2(Pixel >> 1u) + Salt;
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float2 Noise = float2(frac(52.9829189 * frac(dot(Quad, float2(0.06711056, 0.00583715)))),
                                frac(52.9829189 * frac(dot(Quad + float2(47.0, 17.0), float2(0.06711056, 0.00583715)))));
    return frac(Noise + float(Push.NoiseFrame) * float2(0.75487767, 0.56984029) + InQuad * float2(0.25, 0.38196601));
}

static const float PenumbraPixelsMax = 64.0;

float ShareInQuad(float Open, float PenumbraM, float QuadM) {
    const float OpenAll = 0.25 * (Open + QuadReadAcrossX(Open) + QuadReadAcrossY(Open) + QuadReadAcrossDiagonal(Open));
    const float Widest = max(max(PenumbraM, QuadReadAcrossX(PenumbraM)),
                             max(QuadReadAcrossY(PenumbraM), QuadReadAcrossDiagonal(PenumbraM)));
    return lerp(Open, OpenAll, saturate(Widest / max(QuadM, 1e-6) - 1.0));
}

[shader("fragment")]
float4 LightVisibilityMain(FullscreenOutput Input) : SV_Target0 {
    static const bool TRACESUN = true;
    static const bool TRACEPANELS = true;
    static const int RAYS = 1;
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.OutputInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    float SunOpen = 1.0;
    float SunPenumbraM = 0.0;
    float PanelsOpen = 1.0;
    float PanelPenumbraM = 0.0;
    const float3 ViewP = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    if (DeviceDepth < 1.0) {
        const float3 N = normalize(CameraRelativeFromViewPosition(Globals, FaceNormal(Uv, ViewP)));
        const float3 P = CameraRelativeFromViewPosition(Globals, ViewP);
        const float3 Origin = P + N * 0.005;
        const float3 L = normalize(Globals.SunDirectionAndIntensity.xyz);
        if (TRACESUN && Globals.SunDirectionAndIntensity.w > 0.0 && Globals.CascadeCount > 0u) {
            const float2 Point = QuadNoise(Pixel, 0.0);
            const float3 Side = normalize(cross(L, abs(L.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0)));
            SunOpen = 0.0;
            for (int Ray = 0; Ray < RAYS; ++Ray) {
            const float R = sqrt((float(Ray) + Point.x) / float(RAYS)) * Globals.SunHalfAngleTangent;
            const float T = (Point.y + float(Ray) * 0.61803399) * 6.2831853;
            const float3 Way = normalize(L + (Side * cos(T) + cross(L, Side) * sin(T)) * R);
            const float Hit = dot(N, L) > 0.0 ? BlockerDistance(Globals, Origin, Way, 200.0, SceneRayMask) : 1e-6;
            SunOpen += (Hit > 0.0 ? 0.0 : 1.0) / float(RAYS);
            SunPenumbraM = max(SunPenumbraM, Hit * 2.0 * Globals.SunHalfAngleTangent);
            }
        }
        if (TRACEPANELS && Globals.FirstRectLight < Globals.LocalLightCount) {
            // One panel stands for all: it is picked by the share of the light it would bring without shadows.
            PanelsOpen = 0.0;
            for (int Ray = 0; Ray < RAYS; ++Ray) {
            const float2 Pick = frac(QuadNoise(Pixel, 131.0) + float(Ray) * 0.61803399);
            const float2 Point = frac(QuadNoise(Pixel, 57.0) + float(Ray) * float2(0.75487767, 0.56984029)) * 2.0 - 1.0;
            float Sum = 0.0;
            float Rest = Pick.x;
            uint Picked = InvalidBindlessIndex;
            for (uint Index = Globals.FirstRectLight; Index < Globals.LocalLightCount; ++Index) {
                const GpuLocalLight Light = LoadLocalLight(Globals, Index);
                const float Window = EvaluateRangeWindow(Light, P);
                if (Window <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, N)) {
                    continue;
                }
                const float3 Way = Light.PositionAndRange.xyz - P;
                const float Area = 4.0 * Light.RectSizeAndSource.x * Light.RectSizeAndSource.y;
                const float SquaredM = max(dot(Way, Way), Area);
                const float Weight = Window * dot(Light.RadianceAndType.rgb, float3(0.2126, 0.7152, 0.0722)) * Area *
                                     (abs(dot(Way, Light.DirectionAndCosOuter.xyz)) + 0.05) * (saturate(dot(Way, N) / sqrt(SquaredM)) + 0.05) / SquaredM;
                Sum += Weight;
                const float Share = Weight / max(Sum, 1e-20);
                if (Rest < Share) {
                    Picked = Index;
                    Rest /= Share;
                } else {
                    Rest = (Rest - Share) / max(1.0 - Share, 1e-6);
                }
            }
            if (Picked != InvalidBindlessIndex) {
                const GpuLocalLight Light = LoadLocalLight(Globals, Picked);
                const float2 Size = Light.RectSizeAndSource.xy;
                const float3 Right = Light.CookieRightAndTexture.xyz;
                const float3 Up = cross(Right, Light.DirectionAndCosOuter.xyz);
                const uint Mask = HasSourceMesh(Light) ? SceneRayMask & ~RayMaskLightSource : SceneRayMask;
                const float3 Way = Light.PositionAndRange.xyz + Right * (Point.x * Size.x) + Up * (Point.y * Size.y) - Origin;
                const float Distance = length(Way);
                const bool CastsShadows = SelectLocalShadowTile(Light, P, Globals.LocalShadowCount) != 0xFFFFFFFFu;
                const float Hit = CastsShadows ? BlockerDistance(Globals, Origin, Way / Distance, Distance - 0.01, Mask) : 0.0;
                PanelsOpen += (Hit > 0.0 ? 0.0 : 1.0) / float(RAYS);
                PanelPenumbraM = max(PanelPenumbraM, 2.0 * max(Size.x, Size.y) * Hit / max(Distance - Hit, 0.01));
            } else {
                PanelsOpen += 1.0 / float(RAYS);
            }
            }
        }
    }
    const float QuadM = 4.0 * Push.HalfSlopeY * ViewP.z * Push.OutputInverseResolution.y;
    const float2 Penumbra = float2(SunPenumbraM, PanelPenumbraM) * (4.0 / (max(QuadM, 1e-6) * PenumbraPixelsMax));
    return float4(ShareInQuad(SunOpen, SunPenumbraM, QuadM), ShareInQuad(PanelsOpen, PanelPenumbraM, QuadM), saturate(Penumbra));
}

// The samples lie on the surface, so that a slanted one is filtered as wide as its penumbra looks there.
float FilterVisibility(float Center, float3 P, float3 N, float Turn, float RadiusM, int Taps, uint Channel) {
    const float3 Side = normalize(cross(N, abs(N.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    const float3 Up = cross(N, Side);
    float Sum = Center;
    float Weights = 1.0;
    for (int I = 0; I < Taps; ++I) {
        const float R = sqrt((float(I) + 0.5) / float(Taps)) * RadiusM;
        const float T = Turn + float(I) * 2.39996323;
        const float2 Uv = UvFromViewPosition(P + (Side * cos(T) + Up * sin(T)) * R);
        const float2 At = (floor(Uv / Push.OutputInverseResolution) + 0.5) * Push.OutputInverseResolution;
        const float Tap = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(At, 0.0)[Channel];
        const float3 Q = ViewPositionFromUv(At, ViewDepthFromDevice(SampleDeviceDepth(At)));
        const float Weight = saturate(1.0 - abs(dot(Q - P, N)) / (0.01 + 0.003 * P.z));
        Sum += Tap * Weight;
        Weights += Weight;
    }
    return Sum / Weights;
}

// Spreads the rays of the neighbours over the width of the penumbra.
[shader("fragment")]
float4 FilterLightVisibilityMain(FullscreenOutput Input) : SV_Target0 {
    static const bool FILTER = true;
    static const float SHARE = 0.3;
    static const int TAPS = 8;
    static const float MAXPX = 12.0;
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.OutputInverseResolution;
    const float4 Center = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0);
    if (!FILTER) {
        return Center;
    }
    const float Turn = QuadNoise(Pixel, 211.0).x * 6.2831853;
    float4 Low = Center;
    float4 High = Center;
    float2 WidthSum = Center.zw;
    float2 WidthCount = select(Center.zw > 0.0, float2(1.0), float2(0.0));
    for (int I = 0; I < 6; ++I) {
        const float T = Turn + float(I) * 1.04719755;
        const float4 Tap = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)]
                               .SampleLevel(Uv + float2(cos(T), sin(T)) * (((I & 1) != 0 ? 6.0 : 2.5) * Push.OutputInverseResolution), 0.0);
        Low = min(Low, Tap);
        High = max(High, Tap);
        WidthSum += Tap.zw;
        WidthCount += select(Tap.zw > 0.0, float2(1.0), float2(0.0));
    }
    float2 Open = Center.xy;
    const bool2 Mixed = High.xy > Low.xy;
    if (any(Mixed)) {
        const float DeviceDepth = SampleDeviceDepth(Uv);
        if (DeviceDepth < 1.0) {
            const float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
            const float3 N = FaceNormal(Uv, P);
            const float PixelM = 2.0 * Push.HalfSlopeY * P.z * Push.OutputInverseResolution.y;
            const float2 Radius = min(WidthSum / max(WidthCount, 1.0) * (PenumbraPixelsMax * SHARE), MAXPX);
            if (Mixed.x && Radius.x > 0.5) {
                Open.x = FilterVisibility(Center.x, P, N, Turn, Radius.x * PixelM, TAPS, 0u);
            }
            if (Mixed.y && Radius.y > 0.5) {
                Open.y = FilterVisibility(Center.y, P, N, Turn, Radius.y * PixelM, TAPS, 1u);
            }
        }
    }
    return float4(Open, 0.0, 1.0);
}
