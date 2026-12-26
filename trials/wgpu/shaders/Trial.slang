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

[shader("fragment")]
float4 SurfaceFragment(Surface In) : SV_Target0 {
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

    float3 Color = float3(0.0);
    if (NoL > 0.0 && dot(Geometric, L) > 0.0) {
        const float Shape = NoH * NoH * (A2 - 1.0) + 1.0;
        const float D = A2 / (3.14159265 * Shape * Shape);
        const float G = 0.5 / max(lerp(2.0 * NoL * NoV, NoL + NoV, A), 1e-4);
        const float3 F = F0 + (1.0 - F0) * pow(1.0 - saturate(dot(V, H)), 5.0);
        const float Lit = SunVisibility(In.World, Geometric, In.Position.xy);
        Color += (Diffuse * (1.0 - F) / 3.14159265 + D * G * F) * Scene.SunLight.rgb * NoL * Lit;
    }

    const float2 ScreenUv = In.Position.xy / Scene.Size.xy;
    float Ao = 1.0;
    if (Scene.CameraForward.w > 0.5) {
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
    Color += SkyIrradiance(N) * Diffuse / 3.14159265 * 3.14159265 * Ao;
    Color += Mirror * (F0 * Scale.x + Scale.y) * Ao * Horizon * Horizon;
    return float4(Color, 1.0);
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
