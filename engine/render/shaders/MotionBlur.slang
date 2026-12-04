// Per-pixel camera and object motion blur from the TAA velocity buffer (reconstruction filter after McGuire et al.
// 2012, "A Reconstruction Filter for Plausible Motion Blur"). The blur direction is the longest velocity found in a
// small neighborhood (a cheap stand-in for the paper's tile-max pass), so a moving object also smears over the static
// background around it. Samples are weighted by depth order and by whether each sample's own motion reaches the
// center pixel, which keeps sharp static foreground edges from bleeding into moving backgrounds and vice versa.

struct MotionBlurPushConstants {
    uint HdrTextureBindless;
    uint VelocityBindless;
    uint DepthTextureBindless;
    uint SampleCount;
    float2 Resolution;
    float2 InverseResolution;
    float NearPlane;
    float FarPlane;
    // Fraction of the frame interval the shutter stays open (shutter angle / 360 degrees).
    float ShutterFraction;
    float MaxBlurRadiusPixels;
    uint FrameIndex;
    float Reserved0;
    float Reserved1;
    float Reserved2;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<MotionBlurPushConstants> Push;

struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

// Depth band (meters) over which one sample counts as partly in front of another.
static const float SoftDepthExtentM = 0.15;

float SampleViewDepth(float2 Uv) {
    float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    return (Push.NearPlane * Push.FarPlane) /
           max(Push.FarPlane - DeviceDepth * (Push.FarPlane - Push.NearPlane), 1e-6);
}

// Shutter-scaled screen motion in pixels, clamped to MaxBlurRadiusPixels. The velocity buffer stores the UV delta
// since the previous frame, with (2, 2) where no motion is known (sky without history, cleared pixels).
float2 SampleBlurVectorPixels(float2 Uv) {
    float2 VelocityUv = BindlessTextures[NonUniformResourceIndex(Push.VelocityBindless)].SampleLevel(Uv, 0.0).xy;
    if (any(abs(VelocityUv) > 1.0)) {
        return float2(0.0, 0.0);
    }
    float2 Pixels = VelocityUv * Push.Resolution * Push.ShutterFraction;
    float Length = length(Pixels);
    if (Length > Push.MaxBlurRadiusPixels) {
        Pixels *= Push.MaxBlurRadiusPixels / Length;
    }
    return Pixels;
}

float Cone(float DistancePixels, float BlurLengthPixels) {
    return saturate(1.0 - DistancePixels / max(BlurLengthPixels, 1e-3));
}

float Cylinder(float DistancePixels, float BlurLengthPixels) {
    return 1.0 - smoothstep(0.95 * BlurLengthPixels, 1.05 * BlurLengthPixels + 1e-3, DistancePixels);
}

// 1 when depth A is in front of depth B by more than the soft band, 0 when behind.
float SoftDepthCompare(float DepthA, float DepthB) {
    return saturate(1.0 - (DepthA - DepthB) / SoftDepthExtentM);
}

// Interleaved gradient noise (Jimenez 2014): per-pixel sample offset that TAA-free frames still read as fine grain.
float InterleavedGradientNoise(float2 PixelPosition, uint FrameIndex) {
    float2 P = PixelPosition + float(FrameIndex % 64u) * 5.588238;
    return frac(52.9829189 * frac(dot(P, float2(0.06711056, 0.00583715))));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float2 Uv = Input.Uv;
    float4 Center = BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Uv, 0.0);

    // Dominant motion: the longest blur vector at the center and on two rings around it.
    float2 CenterBlur = SampleBlurVectorPixels(Uv);
    float2 DominantBlur = CenterBlur;
    float DominantLength = length(CenterBlur);
    static const float2 RingDirections[8] = {
        float2(1.0, 0.0), float2(0.7071, 0.7071), float2(0.0, 1.0), float2(-0.7071, 0.7071),
        float2(-1.0, 0.0), float2(-0.7071, -0.7071), float2(0.0, -1.0), float2(0.7071, -0.7071),
    };
    for (int Ring = 1; Ring <= 2; ++Ring) {
        float RadiusPixels = Push.MaxBlurRadiusPixels * 0.5 * float(Ring);
        for (int Direction = 0; Direction < 8; ++Direction) {
            float2 NeighborUv = Uv + RingDirections[Direction] * RadiusPixels * Push.InverseResolution;
            float2 NeighborBlur = SampleBlurVectorPixels(NeighborUv);
            float NeighborLength = length(NeighborBlur);
            if (NeighborLength > DominantLength) {
                DominantLength = NeighborLength;
                DominantBlur = NeighborBlur;
            }
        }
    }
    if (DominantLength < 0.5) {
        return Center;
    }

    float CenterLength = max(length(CenterBlur), 0.5);
    float CenterDepth = SampleViewDepth(Uv);
    float Weight = 1.0 / CenterLength;
    float3 Accumulated = Center.rgb * Weight;

    uint SampleCount = clamp(Push.SampleCount, 2u, 32u);
    float Jitter = InterleavedGradientNoise(Input.Position.xy, Push.FrameIndex) - 0.5;
    for (uint SampleIndex = 0u; SampleIndex < SampleCount; ++SampleIndex) {
        // Samples spread over [-0.5, 0.5] of the dominant blur vector (the shutter is centered on the frame).
        float T = lerp(-0.5, 0.5, (float(SampleIndex) + 0.5 + Jitter) / float(SampleCount));
        if (abs(T) < 1e-4) {
            continue;
        }
        float2 OffsetPixels = DominantBlur * T;
        float2 SampleUv = Uv + OffsetPixels * Push.InverseResolution;
        float DistancePixels = length(OffsetPixels);
        float SampleDepth = SampleViewDepth(SampleUv);
        float SampleLength = length(SampleBlurVectorPixels(SampleUv));

        float SampleInFront = SoftDepthCompare(SampleDepth, CenterDepth);
        float SampleBehind = SoftDepthCompare(CenterDepth, SampleDepth);
        float SampleWeight = SampleInFront * Cone(DistancePixels, SampleLength) +
                             SampleBehind * Cone(DistancePixels, CenterLength) +
                             Cylinder(DistancePixels, SampleLength) * Cylinder(DistancePixels, CenterLength) * 2.0;

        float3 SampleColor =
            BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(SampleUv, 0.0).rgb;
        Accumulated += SampleColor * SampleWeight;
        Weight += SampleWeight;
    }

    return float4(Accumulated / max(Weight, 1e-4), Center.a);
}
