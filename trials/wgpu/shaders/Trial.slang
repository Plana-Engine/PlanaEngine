// One light-weight renderer without ray tracing, for the wgpu trial. Two builds of the same source:
//   BINDLESS     textures picked from one unsized array, one draw command per visible instance (the engine's way)
//   without it   texture arrays, one instanced draw per mesh (what a browser can do)
// WGSL_TARGET only covers the built-in values that Slang names differently per target.

struct Frame {
    column_major float4x4 ViewClip;
    column_major float4x4 LightClip;
    column_major float4x4 ClipToView;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraForward; // w: ambient occlusion on
    float4 CameraPosition;
    float4 SunDirection;
    float4 SunLight; // w: exposure
    float4 Harmonics[9];
    float4 CameraPlanes[6];
    float4 LightPlanes[6];
    float4 Size; // width, height, tan half fov x, tan half fov y
    float4 Counts; // instance count, mesh count, shadow size, environment mips
};
struct Instance {
    float4 Row0;
    float4 Row1;
    float4 Row2;
    uint Mesh;
    uint Material;
    float Tint;
    float Metallic;
};
struct Mesh {
    float4 Sphere;
    uint FirstIndex;
    uint IndexCount;
    int BaseVertex;
    uint FirstVisible;
};
struct DrawCommand {
    uint IndexCount;
    uint InstanceCount;
    uint FirstIndex;
    int BaseVertex;
    uint FirstInstance;
};

#ifdef WGSL_TARGET
#define INSTANCE_INDEX SV_InstanceID
#else
#define INSTANCE_INDEX SV_VulkanInstanceID
#endif

// ---- culling, set 0 of the compute pipelines ----
[[vk::binding(0, 0)]] ConstantBuffer<Frame> CullFrame;
[[vk::binding(1, 0)]] StructuredBuffer<Instance> CullInstances;
[[vk::binding(2, 0)]] StructuredBuffer<Mesh> Meshes;
#ifdef BINDLESS
[[vk::binding(3, 0)]] RWStructuredBuffer<DrawCommand> OutDraws;
#else
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> OutVisible;
#endif
[[vk::binding(4, 0)]] RWStructuredBuffer<Atomic<uint>> OutCounts;

bool IsSeen(float4 Planes[6], float3 Center, float Radius) {
    for (uint Plane = 0; Plane < 6; ++Plane) {
        if (dot(Planes[Plane].xyz, Center) + Planes[Plane].w < -Radius) {
            return false;
        }
    }
    return true;
}

void Cull(uint Index, uint View) {
    if (Index >= uint(CullFrame.Counts.x)) {
        return;
    }
    const Instance It = CullInstances[Index];
    const Mesh Shape = Meshes[It.Mesh];
    const float4 Center = float4(Shape.Sphere.xyz, 1.0);
    const float3 World = float3(dot(It.Row0, Center), dot(It.Row1, Center), dot(It.Row2, Center));
    const float Scale = length(float3(It.Row0.x, It.Row1.x, It.Row2.x));
    const bool Seen = View == 0 ? IsSeen(CullFrame.CameraPlanes, World, Shape.Sphere.w * Scale)
                                : IsSeen(CullFrame.LightPlanes, World, Shape.Sphere.w * Scale);
    if (!Seen) {
        return;
    }
#ifdef BINDLESS
    const uint Slot = OutCounts[0].add(1u);
    DrawCommand Draw;
    Draw.IndexCount = Shape.IndexCount;
    Draw.InstanceCount = 1u;
    Draw.FirstIndex = Shape.FirstIndex;
    Draw.BaseVertex = Shape.BaseVertex;
    Draw.FirstInstance = Index;
    OutDraws[Slot] = Draw;
#else
    // OutCounts is an array of draw commands, five words each; the instance count is the second word.
    const uint Slot = OutCounts[It.Mesh * 5u + 1u].add(1u);
    OutVisible[Shape.FirstVisible + Slot] = Index;
#endif
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullCameraMain(uint3 Id : SV_DispatchThreadID) {
    Cull(Id.x, 0u);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullLightMain(uint3 Id : SV_DispatchThreadID) {
    Cull(Id.x, 1u);
}

// ---- drawing ----
[[vk::binding(0, 0)]] ConstantBuffer<Frame> Scene;
[[vk::binding(1, 0)]] StructuredBuffer<Instance> Instances;
[[vk::binding(2, 0)]] StructuredBuffer<uint> Visible;
[[vk::binding(3, 0)]] SamplerState SurfaceSampler;
[[vk::binding(4, 0)]] SamplerState ClampSampler;
[[vk::binding(5, 0)]] Texture2D<float4> Environment;
#ifdef BINDLESS
[[vk::binding(0, 2)]] Texture2D<float4> Textures[];
#else
[[vk::binding(6, 0)]] Texture2DArray<float4> BaseColors;
[[vk::binding(7, 0)]] Texture2DArray<float4> Normals;
[[vk::binding(8, 0)]] Texture2DArray<float4> Surfaces;
#endif

[[vk::binding(0, 1)]] DepthTexture2D ShadowMap;
[[vk::binding(1, 1)]] SamplerComparisonState ShadowSampler;
[[vk::binding(2, 1)]] Texture2D<float> Occlusion;
[[vk::binding(2, 1)]] Texture2D<float4> TracedLight;

struct Vertex {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL;
    [[vk::location(2)]] float2 Uv : TEXCOORD0;
};
struct Surface {
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 World : TEXCOORD0;
    [[vk::location(1)]] float3 Normal : TEXCOORD1;
    [[vk::location(2)]] float2 Uv : TEXCOORD2;
    [[vk::location(3)]] nointerpolation uint Material : TEXCOORD3;
    [[vk::location(4)]] nointerpolation float2 TintAndMetallic : TEXCOORD4;
};

Instance GetInstance(uint Index) {
#ifdef BINDLESS
    return Instances[Index];
#else
    return Instances[Visible[Index]];
#endif
}
float3 ToWorld(Instance It, float3 Position) {
    const float4 P = float4(Position, 1.0);
    return float3(dot(It.Row0, P), dot(It.Row1, P), dot(It.Row2, P));
}

[shader("vertex")]
float4 ShadowVertex([[vk::location(0)]] float3 Position : POSITION, uint Index : INSTANCE_INDEX) : SV_Position {
    return mul(Scene.LightClip, float4(ToWorld(GetInstance(Index), Position), 1.0));
}

[shader("vertex")]
float4 DepthVertex([[vk::location(0)]] float3 Position : POSITION, uint Index : INSTANCE_INDEX) : SV_Position {
    return mul(Scene.ViewClip, float4(ToWorld(GetInstance(Index), Position), 1.0));
}

[shader("vertex")]
Surface SurfaceVertex(Vertex In, uint Index : INSTANCE_INDEX) {
    const Instance It = GetInstance(Index);
    Surface Out;
    Out.World = ToWorld(It, In.Position);
    Out.Position = mul(Scene.ViewClip, float4(Out.World, 1.0));
    Out.Normal = float3(dot(It.Row0.xyz, In.Normal), dot(It.Row1.xyz, In.Normal), dot(It.Row2.xyz, In.Normal));
    Out.Uv = In.Uv;
    Out.Material = It.Material;
    Out.TintAndMetallic = float2(It.Tint, It.Metallic);
    return Out;
}

float4 SampleSurface(uint Material, uint Kind, float2 Uv) {
#ifdef BINDLESS
    return Textures[NonUniformResourceIndex(Material * 3u + Kind)].Sample(SurfaceSampler, Uv);
#else
    if (Kind == 0u) {
        return BaseColors.Sample(SurfaceSampler, float3(Uv, Material));
    }
    if (Kind == 1u) {
        return Normals.Sample(SurfaceSampler, float3(Uv, Material));
    }
    return Surfaces.Sample(SurfaceSampler, float3(Uv, Material));
#endif
}

float2 EnvironmentUv(float3 D) {
    return float2(atan2(D.x, -D.z) * 0.15915494 + 0.5, acos(clamp(D.y, -1.0, 1.0)) * 0.31830989);
}

float SunVisibility(float3 World, float3 Normal, float2 Pixel) {
    const float4 Clip = mul(Scene.LightClip, float4(World + Normal * 0.05, 1.0));
    const float2 Uv = Clip.xy * float2(0.5, -0.5) + 0.5;
    const float Texel = 1.0 / Scene.Counts.z;
    const float Angle = 6.2831853 * frac(52.9829189 * frac(dot(Pixel, float2(0.06711056, 0.00583715))));
    float Lit = 0.0;
    for (uint Tap = 0u; Tap < 12u; ++Tap) {
        const float Turn = Angle + float(Tap) * 2.3999632;
        const float2 Offset = float2(cos(Turn), sin(Turn)) * sqrt((float(Tap) + 0.5) / 12.0) * 2.5 * Texel;
        Lit += ShadowMap.SampleCmpLevelZero(ShadowSampler, Uv + Offset, Clip.z);
    }
    return Lit / 12.0;
}

float3 SkyIrradiance(float3 N) {
    float3 Sum = Scene.Harmonics[0].rgb * 0.282095;
    Sum += Scene.Harmonics[1].rgb * 0.488603 * N.y + Scene.Harmonics[2].rgb * 0.488603 * N.z;
    Sum += Scene.Harmonics[3].rgb * 0.488603 * N.x + Scene.Harmonics[4].rgb * 1.092548 * N.x * N.y;
    Sum += Scene.Harmonics[5].rgb * 1.092548 * N.y * N.z + Scene.Harmonics[6].rgb * 0.315392 * (3.0 * N.z * N.z - 1.0);
    Sum += Scene.Harmonics[7].rgb * 1.092548 * N.x * N.z;
    Sum += Scene.Harmonics[8].rgb * 0.546274 * (N.x * N.x - N.y * N.y);
    return max(Sum, 0.0);
}

float4 ShadeSurface<let Rays : bool>(Surface In) {
    const float3 BaseColor = SampleSurface(In.Material, 0u, In.Uv).rgb * In.TintAndMetallic.x;
    const float3 Mapped = SampleSurface(In.Material, 1u, In.Uv).xyz * 2.0 - 1.0;
    const float3 Packed = SampleSurface(In.Material, 2u, In.Uv).xyz;
    const float Roughness = clamp(Packed.y, 0.08, 1.0);
    const float Metallic = Packed.z * In.TintAndMetallic.y;

    // The tangent frame comes from the screen derivatives, so no mesh needs stored tangents.
    const float3 Geometric = normalize(In.Normal);
    const float3 DxWorld = ddx(In.World);
    const float3 DyWorld = -ddy(In.World);
    const float2 DxUv = ddx(In.Uv);
    const float2 DyUv = -ddy(In.Uv);
    const float3 DyPerp = cross(DyWorld, Geometric);
    const float3 DxPerp = cross(Geometric, DxWorld);
    const float3 T = DyPerp * DxUv.x + DxPerp * DyUv.x;
    const float3 B = DyPerp * DxUv.y + DxPerp * DyUv.y;
    const float Longest = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-20));
    const float3 N = normalize(T * Longest * Mapped.x - B * Longest * Mapped.y + Geometric * Mapped.z);

    const float3 V = normalize(Scene.CameraPosition.xyz - In.World);
    const float3 L = Scene.SunDirection.xyz;
    const float3 H = normalize(V + L);
    const float NoV = max(abs(dot(N, V)), 1e-3);
    const float NoL = saturate(dot(N, L));
    const float NoH = saturate(dot(N, H));
    const float A = Roughness * Roughness;
    const float A2 = A * A;
    const float3 F0 = lerp(float3(0.04), BaseColor, Metallic);
    const float3 Diffuse = BaseColor * (1.0 - Metallic);

    float4 Light = float4(0.0);
    if (Rays) {
        const float2 Step = 1.0 / Scene.Size.xy;
        for (uint Tap = 0u; Tap < 4u; ++Tap) {
            const float2 Offset = float2(float(Tap & 1u), float(Tap >> 1u)) * 2.0 - 1.5;
            Light += 0.25 * TracedLight.SampleLevel(ClampSampler, (In.Position.xy + Offset) * Step, 0.0);
        }
    }
    float3 Color = float3(0.0);
    if (NoL > 0.0 && dot(Geometric, L) > 0.0) {
        const float Shape = NoH * NoH * (A2 - 1.0) + 1.0;
        const float D = A2 / (3.14159265 * Shape * Shape);
        const float G = 0.5 / max(lerp(2.0 * NoL * NoV, NoL + NoV, A), 1e-4);
        const float3 F = F0 + (1.0 - F0) * pow(1.0 - saturate(dot(V, H)), 5.0);
        const float Lit = Rays ? Light.a : SunVisibility(In.World, Geometric, In.Position.xy);
        Color += (Diffuse * (1.0 - F) / 3.14159265 + D * G * F) * Scene.SunLight.rgb * NoL * Lit;
    }

    const float2 ScreenUv = In.Position.xy / Scene.Size.xy;
    float Ao = 1.0;
    if (!Rays && Scene.CameraForward.w > 0.5) {
        const float2 Step = 1.0 / Scene.Size.xy;
        Ao = 0.25 * (Occlusion.SampleLevel(ClampSampler, ScreenUv + Step * float2(-1.0, -1.0), 0.0).r +
                     Occlusion.SampleLevel(ClampSampler, ScreenUv + Step * float2(1.0, -1.0), 0.0).r +
                     Occlusion.SampleLevel(ClampSampler, ScreenUv + Step * float2(-1.0, 1.0), 0.0).r +
                     Occlusion.SampleLevel(ClampSampler, ScreenUv + Step * float2(1.0, 1.0), 0.0).r);
    }
    const float3 R = reflect(-V, N);
    const float4 C = Roughness * float4(-1.0, -0.0275, -0.572, 0.022) + float4(1.0, 0.0425, 1.04, -0.04);
    const float Fit = min(C.x * C.x, exp2(-9.28 * NoV)) * C.x + C.y;
    const float2 Scale = float2(-1.04, 1.04) * Fit + C.zw;
    const float3 Mirror =
        Environment.SampleLevel(ClampSampler, EnvironmentUv(R), Roughness * (Scene.Counts.w - 1.0)).rgb;
    const float Horizon = saturate(1.0 + dot(R, Geometric));
    Color += (Rays ? Light.rgb : SkyIrradiance(N) * Ao) * Diffuse;
    Color += Mirror * (F0 * Scale.x + Scale.y) * Ao * Horizon * Horizon;
    return float4(Color, 1.0);
}

[shader("fragment")]
float4 SurfaceFragment(Surface In) : SV_Target0 {
    return ShadeSurface<false>(In);
}

struct Screen {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
Screen ScreenVertex(uint Id : SV_VertexID) {
    Screen Out;
    Out.Uv = float2(float((Id << 1u) & 2u), float(Id & 2u));
    Out.Position = float4(Out.Uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return Out;
}

[shader("fragment")]
float4 SkyFragment(Screen In) : SV_Target0 {
    const float2 Ndc = In.Uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float3 D = normalize(Scene.CameraForward.xyz + Scene.CameraRight.xyz * Ndc.x * Scene.Size.z +
                               Scene.CameraUp.xyz * Ndc.y * Scene.Size.w);
    const float Disc = smoothstep(0.99996, 0.99998, dot(D, Scene.SunDirection.xyz));
    return float4(Environment.SampleLevel(ClampSampler, EnvironmentUv(D), 0.0).rgb + Disc * 200.0, 1.0);
}

// ---- ambient occlusion and output, one input texture each ----
[[vk::binding(0, 1)]] Texture2D<float> Depth;
[[vk::binding(0, 1)]] Texture2D<float4> Hdr;

float3 ViewPosition(float2 Uv, float Raw) {
    const float2 Ndc = Uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float Distance = Scene.CameraPosition.w / max(Raw, 1e-7);
    return float3(Ndc.x * Scene.Size.z * Distance, Ndc.y * Scene.Size.w * Distance, Distance);
}

[shader("fragment")]
float4 OcclusionFragment(Screen In) : SV_Target0 {
    const int2 Pixel = int2(In.Position.xy);
    const int2 Last = int2(Scene.Size.xy) - 1;
    const float Raw = Depth.Load(int3(Pixel, 0));
    if (Raw <= 0.0) {
        return float4(1.0);
    }
    const float2 Texel = 1.0 / Scene.Size.xy;
    const float3 P = ViewPosition(In.Uv, Raw);
    const float3 Right = ViewPosition(In.Uv + float2(Texel.x, 0.0), Depth.Load(int3(min(Pixel + int2(1, 0), Last), 0))) - P;
    const float3 Left = P - ViewPosition(In.Uv - float2(Texel.x, 0.0), Depth.Load(int3(max(Pixel - int2(1, 0), 0), 0)));
    const float3 Down = ViewPosition(In.Uv + float2(0.0, Texel.y), Depth.Load(int3(min(Pixel + int2(0, 1), Last), 0))) - P;
    const float3 Up = P - ViewPosition(In.Uv - float2(0.0, Texel.y), Depth.Load(int3(max(Pixel - int2(0, 1), 0), 0)));
    const float3 Dx = abs(Right.z) < abs(Left.z) ? Right : Left;
    const float3 Dy = abs(Down.z) < abs(Up.z) ? Down : Up;
    const float3 N = normalize(cross(Dx, Dy)); // points at the camera: x right, y up, z away
    const float RadiusM = 0.8;
    const float RadiusUv = RadiusM / (P.z * Scene.Size.w) * 0.5;
    const float Noise = float((Pixel.x & 3) * 4 + (Pixel.y & 3)) / 16.0;
    float Sum = 0.0;
    for (uint Tap = 0u; Tap < 16u; ++Tap) {
        const float Turn = (float(Tap) + Noise) * 2.3999632;
        const float Reach = (float(Tap) + 0.5 + Noise) / 16.5;
        const float2 Uv = In.Uv + float2(cos(Turn) * Scene.Size.y / Scene.Size.x, sin(Turn)) * Reach * RadiusUv;
        const int2 At = clamp(int2(Uv * Scene.Size.xy), 0, Last);
        const float3 To = ViewPosition((float2(At) + 0.5) * Texel, Depth.Load(int3(At, 0))) - P;
        const float Far = dot(To, To);
        const float Above = max(dot(To, N) - 0.01 * P.z * 0.1 - 0.01, 0.0);
        Sum += Above / sqrt(Far + 1e-4) * saturate(1.0 - Far / (RadiusM * RadiusM));
    }
    return float4(saturate(1.0 - Sum / 16.0 * 2.2));
}

float3 ToDisplay(float3 Color) {
    const float3 X = Color * Scene.SunLight.w;
    const float3 Mapped = saturate((X * (2.51 * X + 0.03)) / (X * (2.43 * X + 0.59) + 0.14));
    return pow(Mapped, float3(1.0 / 2.2));
}
float3 HdrAt(float2 Uv) {
    return ToDisplay(Hdr.SampleLevel(ClampSampler, Uv, 0.0).rgb);
}

[shader("fragment")]
float4 OutputFragment(Screen In) : SV_Target0 {
    const float2 Texel = 1.0 / Scene.Size.xy;
    const float3 Weights = float3(0.299, 0.587, 0.114);
    const float3 Middle = HdrAt(In.Uv);
    const float LumaNw = dot(HdrAt(In.Uv + float2(-0.5, -0.5) * Texel), Weights);
    const float LumaNe = dot(HdrAt(In.Uv + float2(0.5, -0.5) * Texel), Weights);
    const float LumaSw = dot(HdrAt(In.Uv + float2(-0.5, 0.5) * Texel), Weights);
    const float LumaSe = dot(HdrAt(In.Uv + float2(0.5, 0.5) * Texel), Weights);
    const float LumaM = dot(Middle, Weights);
    const float Low = min(LumaM, min(min(LumaNw, LumaNe), min(LumaSw, LumaSe)));
    const float High = max(LumaM, max(max(LumaNw, LumaNe), max(LumaSw, LumaSe)));
    if (High - Low < max(0.04, High * 0.08)) {
        return float4(Middle, 1.0);
    }
    const float2 Edge = float2((LumaSw + LumaSe) - (LumaNw + LumaNe), (LumaNw + LumaSw) - (LumaNe + LumaSe));
    const float Reduce = max((LumaNw + LumaNe + LumaSw + LumaSe) * 0.03, 0.0078);
    const float2 Along = clamp(Edge / (min(abs(Edge.x), abs(Edge.y)) + Reduce), -8.0, 8.0) * Texel;
    const float3 Near = 0.5 * (HdrAt(In.Uv - Along / 6.0) + HdrAt(In.Uv + Along / 6.0));
    const float3 Wide = Near * 0.5 + 0.25 * (HdrAt(In.Uv - Along * 0.5) + HdrAt(In.Uv + Along * 0.5));
    const float LumaWide = dot(Wide, Weights);
    return float4(LumaWide < Low || LumaWide > High ? Near : Wide, 1.0);
}

#ifdef BINDLESS
// ---- ray tracing, in place of the shadow map and the ambient occlusion ----
[[vk::binding(0, 3)]] RaytracingAccelerationStructure World;
[[vk::binding(1, 3)]] StructuredBuffer<float> RayVertices;
[[vk::binding(2, 3)]] StructuredBuffer<uint> RayIndices;
[[vk::binding(3, 3)]] StructuredBuffer<Mesh> RayMeshes;

[shader("fragment")]
float4 SurfaceWithRaysFragment(Surface In) : SV_Target0 {
    return ShadeSurface<true>(In);
}

RayDesc MakeRay(float3 Origin, float3 Direction) {
    RayDesc Ray;
    Ray.Origin = Origin;
    Ray.Direction = Direction;
    Ray.TMin = 0.0;
    Ray.TMax = 1000.0;
    return Ray;
}

float SunArrives(float3 Origin, float2 Noise) {
    const float3 L = Scene.SunDirection.xyz;
    const float3 Side = normalize(cross(L, float3(0.0, 0.0, 1.0)));
    const float Angle = Noise.y * 6.2831853;
    const float3 Spread = (Side * cos(Angle) + cross(L, Side) * sin(Angle)) * sqrt(Noise.x) * 0.004625;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> Query;
    Query.TraceRayInline(World, RAY_FLAG_NONE, 0xFFu, MakeRay(Origin, normalize(L + Spread)));
    Query.Proceed();
    return Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
}

float3 RayNormal(uint Vertex) {
    return float3(RayVertices[Vertex * 12u + 3u], RayVertices[Vertex * 12u + 4u], RayVertices[Vertex * 12u + 5u]);
}
float2 RayUv(uint Vertex) {
    return float2(RayVertices[Vertex * 12u + 10u], RayVertices[Vertex * 12u + 11u]);
}

// Per pixel: one ray to the sun, one into the hemisphere, and one from where that hits to the sun.
[shader("fragment")]
float4 LightWithRaysFragment(Screen In) : SV_Target0 {
    const int2 Pixel = int2(In.Position.xy);
    const int2 Last = int2(Scene.Size.xy) - 1;
    const float Raw = Depth.Load(int3(Pixel, 0));
    if (Raw <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float2 Texel = 1.0 / Scene.Size.xy;
    const float3 P = ViewPosition(In.Uv, Raw);
    const float3 Right = ViewPosition(In.Uv + float2(Texel.x, 0.0), Depth.Load(int3(min(Pixel + int2(1, 0), Last), 0))) - P;
    const float3 Left = P - ViewPosition(In.Uv - float2(Texel.x, 0.0), Depth.Load(int3(max(Pixel - int2(1, 0), 0), 0)));
    const float3 Down = ViewPosition(In.Uv + float2(0.0, Texel.y), Depth.Load(int3(min(Pixel + int2(0, 1), Last), 0))) - P;
    const float3 Up = P - ViewPosition(In.Uv - float2(0.0, Texel.y), Depth.Load(int3(max(Pixel - int2(0, 1), 0), 0)));
    const float3 Dx = abs(Right.z) < abs(Left.z) ? Right : Left;
    const float3 Dy = abs(Down.z) < abs(Up.z) ? Down : Up;
    const float3 ViewN = normalize(cross(Dx, Dy));
    const float3x3 ToWorldAxes = float3x3(Scene.CameraRight.xyz, Scene.CameraUp.xyz, Scene.CameraForward.xyz);
    const float3 N = mul(ViewN, ToWorldAxes);
    const float3 Origin = Scene.CameraPosition.xyz + mul(P, ToWorldAxes) + N * (0.005 + 0.001 * P.z);

    const float Cell = float((Pixel.x & 3) * 4 + (Pixel.y & 3)) / 16.0;
    const float Dither = frac(52.9829189 * frac(dot(float2(Pixel >> 2), float2(0.06711056, 0.00583715))));
    const float2 Noise = float2(frac(Cell + Dither), frac(Cell * 6.18033989 + Dither * 3.0));
    const float Sun = dot(N, Scene.SunDirection.xyz) > 0.0 ? SunArrives(Origin, Noise) : 0.0;

    const float3 Side = normalize(cross(N, abs(N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float Angle = Noise.y * 6.2831853;
    const float Radius = sqrt(Noise.x);
    const float3 D = (Side * cos(Angle) + cross(N, Side) * sin(Angle)) * Radius + N * sqrt(1.0 - Noise.x);
    RayQuery<RAY_FLAG_FORCE_OPAQUE> Query;
    Query.TraceRayInline(World, RAY_FLAG_NONE, 0xFFu, MakeRay(Origin, D));
    Query.Proceed();
    if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return float4(Environment.SampleLevel(ClampSampler, EnvironmentUv(D), 3.0).rgb, Sun);
    }
    const Instance It = Instances[Query.CommittedInstanceID()];
    const Mesh Shape = RayMeshes[It.Mesh];
    const uint First = Shape.FirstIndex + Query.CommittedPrimitiveIndex() * 3u;
    const uint A = uint(Shape.BaseVertex) + RayIndices[First];
    const uint B = uint(Shape.BaseVertex) + RayIndices[First + 1u];
    const uint C = uint(Shape.BaseVertex) + RayIndices[First + 2u];
    const float2 Share = Query.CommittedTriangleBarycentrics();
    const float3 Local = RayNormal(A) * (1.0 - Share.x - Share.y) + RayNormal(B) * Share.x + RayNormal(C) * Share.y;
    const float2 Uv = RayUv(A) * (1.0 - Share.x - Share.y) + RayUv(B) * Share.x + RayUv(C) * Share.y;
    float3 HitN = normalize(float3(dot(It.Row0.xyz, Local), dot(It.Row1.xyz, Local), dot(It.Row2.xyz, Local)));
    HitN = dot(HitN, D) > 0.0 ? -HitN : HitN;
    const float3 BaseColor =
        Textures[NonUniformResourceIndex(It.Material * 3u)].SampleLevel(SurfaceSampler, Uv, 3.0).rgb * It.Tint;
    const float3 At = Origin + D * Query.CommittedRayT() + HitN * 0.01;
    const float Facing = dot(HitN, Scene.SunDirection.xyz);
    const float3 Direct = Facing > 0.0 ? Scene.SunLight.rgb * Facing / 3.14159265 * SunArrives(At, Noise) : float3(0.0);
    return float4(BaseColor * (Direct + SkyIrradiance(HitN) * 0.3), Sun);
}

// ---- particles made of meshes, set 0 of their pipeline, after MeshUpdateMain in the engine's ParticleSimulate.slang ----
struct ParticleSetup {
    float3 Source;
    float DeltaSec;
    uint Count;
    uint FirstInstance;
};
struct Particle {
    float3 Position;
    float AgeSec; // below zero while it waits
    float3 Velocity;
    float LifetimeSec;
    float Size;
    float Angle;
    float TurnRate;
    uint Lives;
};
[[vk::binding(0, 0)]] ConstantBuffer<ParticleSetup> Setup;
[[vk::binding(1, 0)]] RWStructuredBuffer<Particle> Particles;
[[vk::binding(2, 0)]] RWStructuredBuffer<Instance> MovedInstances;
// The list that the structure of all objects is built from, 16 words each; the first 12 are the transform.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> RayInstances;

uint HashUint(uint Value) {
    const uint State = Value * 747796405u + 2891336453u;
    const uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    return (Word >> 22u) ^ Word;
}
float NextRandom01(inout uint State) {
    State = HashUint(State);
    return float(State >> 8u) * (1.0 / 16777216.0);
}
float3x3 AxisAngleRotation(float3 Axis, float Angle) {
    const float Cos = cos(Angle);
    const float Sin = sin(Angle);
    const float3 Scaled = Axis * (1.0 - Cos);
    return float3x3(
        float3(Scaled.x * Axis.x + Cos, Scaled.x * Axis.y - Sin * Axis.z, Scaled.x * Axis.z + Sin * Axis.y),
        float3(Scaled.y * Axis.x + Sin * Axis.z, Scaled.y * Axis.y + Cos, Scaled.y * Axis.z - Sin * Axis.x),
        float3(Scaled.z * Axis.x - Sin * Axis.y, Scaled.z * Axis.y + Sin * Axis.x, Scaled.z * Axis.z + Cos));
}

Particle Spawned(uint Index, uint Lives) {
    uint Random = HashUint(Index ^ HashUint(Lives));
    const float Around = NextRandom01(Random) * 6.2831853;
    const float Outward = NextRandom01(Random) * 2.2;
    Particle It;
    It.Position = Setup.Source;
    It.Velocity = float3(cos(Around) * Outward, 4.0 + 3.0 * NextRandom01(Random), sin(Around) * Outward);
    It.LifetimeSec = 1.5 + 1.5 * NextRandom01(Random);
    It.AgeSec = -NextRandom01(Random) * (Lives == 0u ? 2.0 : 0.5);
    It.Size = 0.4 + 0.8 * NextRandom01(Random);
    It.Angle = NextRandom01(Random) * 6.2831853;
    It.TurnRate = NextRandom01(Random) * 12.0 - 6.0;
    It.Lives = Lives + 1u;
    return It;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ParticleMain(uint3 Id : SV_DispatchThreadID) {
    const uint Index = Id.x;
    if (Index >= Setup.Count) {
        return;
    }
    Particle It = Particles[Index];
    if (It.AgeSec >= It.LifetimeSec) {
        It = Spawned(Index, It.Lives);
    }
    It.AgeSec += Setup.DeltaSec;
    const bool Alive = It.AgeSec >= 0.0 && It.AgeSec < It.LifetimeSec;
    if (Alive) {
        It.Velocity.y -= 9.8 * Setup.DeltaSec;
        It.Position += It.Velocity * Setup.DeltaSec;
        It.Angle += It.TurnRate * Setup.DeltaSec;
        const float Resting = 0.05 * It.Size;
        if (It.Position.y < Resting && It.Velocity.y < 0.0) {
            It.Position.y = Resting;
            It.Velocity *= float3(0.6, -0.35, 0.6);
        }
    }
    Particles[Index] = It;

    const uint Place = Setup.FirstInstance + Index;
    if (!Alive) {
        // Nothing is drawn, and the list keeps the transform that no ray meets.
        MovedInstances[Place].Row0 = float4(0.0);
        MovedInstances[Place].Row1 = float4(0.0);
        MovedInstances[Place].Row2 = float4(0.0);
        return;
    }
    uint AxisRandom = HashUint(Index);
    const float Height = NextRandom01(AxisRandom) * 2.0 - 1.0;
    const float Around = NextRandom01(AxisRandom) * 6.2831853;
    const float Flat = sqrt(1.0 - Height * Height);
    const float3x3 Turned = AxisAngleRotation(float3(cos(Around) * Flat, Height, sin(Around) * Flat), It.Angle);
    const float4 Rows[3] = { float4(Turned[0] * It.Size, It.Position.x), float4(Turned[1] * It.Size, It.Position.y),
                             float4(Turned[2] * It.Size, It.Position.z) };
    MovedInstances[Place].Row0 = Rows[0];
    MovedInstances[Place].Row1 = Rows[1];
    MovedInstances[Place].Row2 = Rows[2];
    for (uint Word = 0u; Word < 12u; ++Word) {
        RayInstances[Place * 16u + Word] = asuint(Rows[Word / 4u][Word % 4u]);
    }
}
#endif
