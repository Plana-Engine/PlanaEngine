module WaterSurface;

import SurfaceMaterial;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

public float4 SampleWaterTexture(uint Bindless, float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Bindless)].Sample(Uv);
}

// Where the water of a place came from, twice.
public struct WaterDrift {
    public float2 PlaceA;
    public float2 PlaceB;
    public float WeightB;
};

// What makes one water different from another. How all of them look is WaterSurface.Shade.
public struct WaterSurface {
    public float2 GroundM; // where the water is, for its textures
    public float2 FlowMps;
    public float2 Slope; // all waves together, along x and z of the world
    public float HiddenSlope; // mean square of the slopes too small to see
    public float Foam; // 0 to 1
    public float3 AbsorptionPerM;
    public float3 ScatterColor; // of water too deep to see through
    public float CausticStrength;

    public __init() {
        GroundM = float2(0.0, 0.0);
        FlowMps = float2(0.0, 0.0);
        Slope = float2(0.0, 0.0);
        HiddenSlope = 0.0;
        Foam = 0.0;
        AbsorptionPerM = float3(0.30, 0.11, 0.15);
        ScatterColor = float3(0.010, 0.034, 0.027);
        CausticStrength = 1.0;
    }

    // Two copies of a pattern drift with the water and take turns, so neither is drawn out into streaks.
    public WaterDrift FindDrift(SurfaceEvaluationInput Input) {
        const float PeriodSec = 1.2;
        const float Stagger = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, GroundM * 0.09).b * 0.5;
        const float PhaseA = frac(Input.TimeSec / PeriodSec + Stagger);
        const float PhaseB = frac(PhaseA + 0.5);
        WaterDrift Out;
        Out.PlaceA = GroundM - FlowMps * (PhaseA - 0.5) * PeriodSec;
        Out.PlaceB = GroundM - FlowMps * (PhaseB - 0.5) * PeriodSec;
        Out.WeightB = dot(FlowMps, FlowMps) > 0.0 ? abs(PhaseA * 2.0 - 1.0) : 0.0;
        return Out;
    }

    // r: web of bubbles, g: their shade, b: slow noise, a: net of light on the bottom.
    float4 DriftingFoam(SurfaceEvaluationInput Input, WaterDrift Drift, float MetersPerTile) {
        const float4 A = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, Drift.PlaceA / MetersPerTile);
        const float4 B = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, Drift.PlaceB / MetersPerTile + 0.41);
        return lerp(A, B, Drift.WeightB);
    }

    struct SeenThrough {
        float3 Nits;
        float3 Transmittance;
        float DepthM;
    };

    // The bottom, bent by the waves and lit by the net of light they throw on it.
    SeenThrough LookThrough(SurfaceEvaluationInput Input, float3 Normal) {
        SeenThrough Out;
        Out.Nits = float3(0.0, 0.0, 0.0);
        Out.Transmittance = float3(0.0, 0.0, 0.0);
        Out.DepthM = 1000.0;
        if (!Input.Behind.Exists()) {
            return Out;
        }
        const float3 Surface = Input.CameraRelativePosition;
        const float3 Bottom = Input.Behind.Position(Input.FragmentUv);
        Out.DepthM = max(Surface.y - Bottom.y, 0.0);
        const float Eta = 1.0 / 1.33;
        // Only what the waves change: the steady part of the bend would push the lower rows out of the picture.
        const float3 Flatter = normalize(float3(Normal.x * 0.4, Normal.y, Normal.z * 0.4));
        const float3 Bent = refract(-Input.ViewDirection, Flatter, Eta);
        const float3 Calm = refract(-Input.ViewDirection, float3(0.0, 1.0, 0.0), Eta);
        const float ReachM = min(Out.DepthM / max(-Calm.y, 0.2), 1.2);
        float2 Uv = Input.FragmentUv + Input.Behind.ScreenUv(Surface + Bent * ReachM) -
            Input.Behind.ScreenUv(Surface + Calm * ReachM);
        Uv = 1.0 - abs(1.0 - abs(Uv));
        float3 Seen = Input.Behind.Position(Uv);
        if (Seen.y > Surface.y - 0.004) {
            Uv = Input.FragmentUv;
            Seen = Bottom;
        }
        const float PathM = length(Seen - Surface);
        Out.Transmittance = exp(-AbsorptionPerM * PathM);

        Sampler2D Pattern = BindlessTextures[NonUniformResourceIndex(Input.Material.AlbedoBindlessIndex)];
        const float2 GroundSeen = GroundM + (Seen - Surface).xz;
        const float NetA = Pattern.Sample(GroundSeen * 0.62 + float2(0.105, 0.052) * Input.TimeSec + Slope * 0.05).a;
        const float NetB = Pattern.Sample(GroundSeen.yx * 0.71 - float2(0.066, 0.118) * Input.TimeSec + 0.31).a;
        const float Net = min(81.0 * NetA * NetA * NetB * NetB, 9.0);
        // Waves gather light only some way below them, and fast water keeps breaking the net.
        const float SeenDepthM = max(Surface.y - Seen.y, 0.0);
        const float Gathered = smoothstep(0.05, 0.5, SeenDepthM) * exp(-SeenDepthM * 0.5) *
            lerp(1.0, 0.3, smoothstep(0.3, 1.0, length(FlowMps)));
        // The light has come down through the water before it goes up to the eye.
        const float3 LightLeft = exp(-AbsorptionPerM * SeenDepthM);
        Out.Nits = Input.Behind.ColorNits(Uv) * LightLeft * lerp(1.0, Net, CausticStrength * Gathered);
        return Out;
    }

    // The share of the light around it that water of this roughness mirrors, close to what PbrLit takes from its table
    // (Karis 2014, "Physically Based Shading on Mobile"). The rest comes from below.
    static float MirroredShare(float Roughness, float Facing) {
        const float4 Fit = Roughness * float4(-1.0, -0.0275, -0.572, 0.022) + float4(1.0, 0.0425, 1.04, -0.04);
        const float Grazing = min(Fit.x * Fit.x, exp2(-9.28 * Facing)) * Fit.x + Fit.y;
        const float2 Share = float2(-1.04, 1.04) * Grazing + Fit.zw;
        return saturate(0.02 * Share.x + Share.y);
    }

    public SurfaceEvaluationOutput Shade(SurfaceEvaluationInput Input) {
        const float3 View = Input.ViewDirection;
        const float2 Wake = Input.Ripples.Slope(Input.CameraRelativePosition.xz);
        const float2 AllSlopes = Slope + Wake;
        float3 Normal = normalize(float3(-AllSlopes.x, 1.0, -AllSlopes.y));
        // The far side of a wave cannot be seen; what is left of it at this distance leans toward the eye.
        const float Facing = dot(Normal, View);
        if (Facing < 0.03) {
            Normal = normalize(Normal + View * (0.03 - Facing));
        }

        const SeenThrough Below = LookThrough(Input, Normal);
        const WaterDrift Drift = FindDrift(Input);
        const float4 Near = DriftingFoam(Input, Drift, 1.4);
        const float4 Wide = DriftingFoam(Input, Drift, 5.3);
        const float ShoreLine = 1.0 - smoothstep(0.0, 0.06, Below.DepthM);
        const float Churn = saturate((Foam + ShoreLine * 0.2 + smoothstep(0.35, 1.1, length(Wake)) * 0.75) *
                                     lerp(0.55, 1.35, Wide.b));
        // Fresh foam is dense; as it thins, holes open until only a web is left.
        const float Bubbles = Near.r * 0.5 + Wide.r * 0.3 + Wide.b * 0.2;
        const float Web =
            smoothstep(0.98 - Churn * 0.75, 1.25 - Churn * 0.55, Bubbles + 0.12) * smoothstep(0.0, 0.5, Churn);
        const float Dense = smoothstep(0.75, 1.3, Churn + (Bubbles - 0.45) * 0.8);
        const float FoamCover = saturate(max(Web, Dense * 0.94)) * smoothstep(0.0, 0.05, Churn);

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        const float3 FoamNormal = normalize(Normal + float3(0.45 - Near.g, 0.0, 0.45 - Near.r) * 0.7);
        Out.ShadingNormal = normalize(lerp(Normal, FoamNormal, FoamCover));
        const float WaterRoughness = clamp(sqrt(sqrt(HiddenSlope * 0.5 + 0.0001)), 0.06, 0.6);
        Out.Roughness = lerp(WaterRoughness, 0.62, FoamCover);
        Out.Metallic = 0.0;
        Out.Ao = 1.0;
        Out.DielectricF0 = float3(0.02, 0.02, 0.02);
        const float3 FoamColor = float3(0.78, 0.81, 0.82) * lerp(0.45, 1.0, Near.r * 0.55 + Near.g * 0.45);
        Out.BaseColor.rgb = lerp(ScatterColor * (1.0 - Below.Transmittance), FoamColor, FoamCover);
        Out.BaseColor.a = 1.0;
        Out.EmissiveNits = Below.Nits * Below.Transmittance *
            (1.0 - MirroredShare(WaterRoughness, saturate(dot(Normal, View)))) * (1.0 - FoamCover);
        Out.Reactive = saturate(0.25 + Churn);
        return Out;
    }
};
