import SurfaceMaterial;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

float4 SampleMaterialTexture(uint Bindless, float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Bindless)].Sample(Uv);
}

// Pool and stream surface. uv0: meters on the ground plane; uv1: (meters from the foot of the fall, free).
// Vertex color: rg flow in m/s (0.5 is still, 1 is 1 m/s), b foam and turbulence.
// ShaderParams: x wave height, y foam amount, z caustic strength, w murkiness.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    float2 Slope(SurfaceEvaluationInput Input, float2 Uv) {
        const float3 Texel = SampleMaterialTexture(Input.Material.NormalBindlessIndex, Uv).xyz * 2.0 - 1.0;
        return Texel.xy;
    }

    float4 Foam(SurfaceEvaluationInput Input, float2 Uv) {
        return SampleMaterialTexture(Input.Material.AlbedoBindlessIndex, Uv);
    }

    float2 FlowSlope(SurfaceEvaluationInput Input, float2 P, float2 Velocity, float Phase, float Fine) {
        const float Period = 1.6;
        const float2 Drift = Velocity * (Phase - 0.5) * Period;
        const float2 Big = Slope(Input, (P - Drift) * 0.37 + float2(0.019, 0.013) * Input.TimeSec);
        const float2 Small = Slope(Input, (P - Drift) * 0.95 - float2(0.031, 0.047) * Input.TimeSec + 0.37);
        return Big * 0.75 + Small * lerp(0.10, 0.36, Fine);
    }

    // x: height of the boiling water, yz: its slope.
    float3 Boil(SurfaceEvaluationInput Input, float2 Uv, float Step) {
        const float Here = Foam(Input, Uv).b;
        return float3(Here, Foam(Input, Uv + float2(Step, 0.0)).b - Here, Foam(Input, Uv + float2(0.0, Step)).b - Here) *
               float3(1.0, 5.0, 5.0);
    }

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float2 P = Input.Uv0;
        const float2 Velocity = (Input.VertexColor.rg - 0.5) * 2.0;
        const float Churn = Input.VertexColor.b;
        const float Distance = Input.Uv1.x;
        const float Time = Input.TimeSec;

        // Two copies of the pattern drift with the flow and swap before they stretch.
        const float Offset = SampleMaterialTexture(Input.Material.AlbedoBindlessIndex, P * 0.09).b;
        // The copies swap at another moment every few steps, so the whole water does not pulse as one.
        const float Stagger = Offset * 0.5 + dot(P, float2(0.21, 0.29));
        const float PhaseA = frac(Time / 1.6 + Stagger);
        const float PhaseB = frac(PhaseA + 0.5);
        const float WeightB = abs(PhaseA * 2.0 - 1.0);
        // Quiet water keeps only its long, smooth waves, so the stones under it stay readable.
        const float Fine = saturate(Churn * 2.2 + length(Velocity) * 0.22);
        float2 S = lerp(FlowSlope(Input, P, Velocity, PhaseA, Fine), FlowSlope(Input, P + 0.53, Velocity, PhaseB, Fine), WeightB);
        S *= lerp(0.075, 0.85, saturate(Churn * 1.1 + length(Velocity) * 0.34)) * Input.ShaderParams.x;

        // Rings that run out from where the fall lands.
        const float Wobble = (Offset - 0.5) * 1.6;
        const float2 Outward = normalize(Velocity + float2(1e-3, 1e-3));
        const float Ring = cos(Distance * 21.0 - Time * 11.0 + Wobble * 6.0) * 0.6 +
                           cos(Distance * 34.0 - Time * 15.0 - Wobble * 9.0) * 0.4;
        S += Slope(Input, P * 0.13 + float2(0.017, -0.011) * Time) * 0.045 * (1.0 - Fine) * Input.ShaderParams.x;
        const float2 RingSlope = Outward * Ring * (0.13 * exp(-Distance * 0.95) + 0.075 * exp(-Distance * 0.33)) * Input.ShaderParams.x;
        S += RingSlope;
        // Close to the fall the water is choppy: short, steep waves hurry outward.
        const float Near = exp(-Distance * 0.75);
        // It moves in the same two swapped copies as the flow: a shift that grows with time would shear it into hair.
        const float2 Hurry = Outward * 0.55 * 1.6;
        const float2 ChopA = Slope(Input, (P - Hurry * (PhaseA - 0.5)) * 0.60);
        const float2 ChopB = Slope(Input, (P - Hurry * (PhaseB - 0.5)) * 0.60 + 0.47);
        S += lerp(ChopA, ChopB, WeightB) * 0.95 * Near * Input.ShaderParams.x;
        const float2 Wake = Input.Ripples.Slope(Input.CameraRelativePosition.xz);
        // A big smooth wave carries the small ones on its back, calmer than before.
        S = S * lerp(1.0, 0.35, smoothstep(0.02, 0.22, length(Wake))) + Wake;
        const float3 N = normalize(Input.GeomNormal + float3(-S.x, 0.0, -S.y));

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        const float3 V = Input.ViewDirection;
        const float3 Surface = Input.CameraRelativePosition;

        float3 Behind = float3(0.0, 0.0, 0.0);
        float3 Transmittance = float3(0.0, 0.0, 0.0);
        float Depth = 1.0;
        if (Input.Behind.Exists()) {
            const float2 Straight = Input.FragmentUv;
            const float3 Bottom = Input.Behind.Position(Straight);
            Depth = max(Surface.y - Bottom.y, 0.0);
            // Bend the view ray at the surface and look at where it would leave the water. Only what the waves change
            // is used: the steady part would push the lower rows past the border of the picture.
            const float Eta = 1.0 / 1.33;
            const float3 Bent = refract(-V, normalize(float3(N.x * 0.40, N.y, N.z * 0.40)), Eta);
            const float3 Calm = refract(-V, float3(0.0, 1.0, 0.0), Eta);
            const float Reach = min(Depth / max(-Calm.y, 0.2), 1.2);
            float2 Uv = Straight + Input.Behind.ScreenUv(Surface + Bent * Reach) - Input.Behind.ScreenUv(Surface + Calm * Reach);
            Uv = 1.0 - abs(1.0 - abs(Uv));
            float3 Seen = Input.Behind.Position(Uv);
            if (Seen.y > Surface.y - 0.004) {
                Uv = Straight;
                Seen = Bottom;
            }
            const float Path = length(Seen - Surface);
            const float3 Absorb = float3(0.44, 0.19, 0.25) * Input.ShaderParams.w;
            Transmittance = exp(-Absorb * Path);
            Behind = Input.Behind.ColorNits(Uv);
            // Light gathered by the waves on the bottom.
            const float2 Ground = P + (Seen - Surface).xz;
            const float C1 = Foam(Input, Ground * 0.62 + float2(0.105, 0.052) * Time + S * 0.05).a;
            const float C2 = Foam(Input, Ground * 0.71 - float2(0.066, 0.118) * Time + 0.31).a;
            // Two moving webs overlap into the bright, thin net that sunlight draws; it needs a lit bottom.
            const float Caustic = pow(saturate(min(C1, C2) * 1.35), 1.6);
            // Waves gather light only some way below them, and fast water keeps breaking the net.
            const float Gathered = smoothstep(0.03, 0.32, Depth) * lerp(1.0, 0.3, smoothstep(0.3, 1.0, length(Velocity)));
            const float Sunlit = smoothstep(0.10, 0.45, dot(Behind, float3(0.3, 0.6, 0.1)) * Input.Behind.CameraExposure);
            Behind *= 1.0 + (Caustic * 7.5 - 0.30) * lerp(0.6, 1.0, Sunlit) * Input.ShaderParams.z * exp(-Path * 0.9) * Gathered;
        }

        // Foam: dense where the fall churns, lace that drifts away, and a thin line along the shore.
        const float2 FoamP = P + S * 0.03;
        // Foam changes over sooner than the waves, before the flow can draw its bubbles out into streaks.
        const float FoamPhaseA = frac(Time / 0.6 + Stagger);
        const float FoamPhaseB = frac(FoamPhaseA + 0.5);
        const float4 LaceA = Foam(Input, (FoamP - Velocity * (FoamPhaseA - 0.5) * 0.6) * 0.72);
        const float4 LaceB = Foam(Input, (FoamP - Velocity * (FoamPhaseB - 0.5) * 0.6) * 0.72 + 0.41);
        // Halfway between two patterns their mix is flatter than either; kept as uneven as they are, or all foam pulses.
        const float LaceWeight = abs(FoamPhaseA * 2.0 - 1.0);
        const float LaceContrast = rsqrt(LaceWeight * LaceWeight + (1.0 - LaceWeight) * (1.0 - LaceWeight));
        const float4 LaceMean = float4(0.37, 0.69, 0.50, 0.36);
        const float4 Lace = saturate(LaceMean + (lerp(LaceA, LaceB, LaceWeight) - LaceMean) * LaceContrast);
        // Water boils up where the fall lands: domes rise, slide outward and sink, with dark water between them.
        const float2 Rush = Velocity * 1.6 + Outward * Churn * 0.45;
        const float BoilPhaseA = frac(Time / 0.9 + Stagger);
        const float BoilPhaseB = frac(BoilPhaseA + 0.5);
        const float2 BoilUvA = (P - Rush * (BoilPhaseA - 0.5) * 0.9) * 0.80;
        const float2 BoilUvB = (P - Rush * (BoilPhaseB - 0.5) * 0.9) * 0.80 + 0.57;
        const float BoilWeight = abs(BoilPhaseA * 2.0 - 1.0);
        const float BoilStep = 0.022;
        const float3 BoilHere = lerp(Boil(Input, BoilUvA, BoilStep), Boil(Input, BoilUvB, BoilStep), BoilWeight);
        const float Dome = saturate((BoilHere.x - 0.28) * 2.1);

        // Foam lives where water churns; it breaks into lace and single bubbles as it drifts away.
        const float Shore = (1.0 - smoothstep(0.0, 0.06, Depth)) * (0.16 + 0.30 * saturate(Churn * 3.0));
        const float Patches = lerp(0.48, 1.40, Dome);
        const float Amount = saturate((Churn * Patches + Shore + exp(-Distance * 7.0) * lerp(0.45, 0.95, Dome) + smoothstep(0.35, 1.1, length(Wake)) * 0.75) * Input.ShaderParams.y);
        const float Web = smoothstep(1.0 - Amount * 0.92, 1.22 - Amount * 0.55, Lace.r * 0.70 + Lace.b * 0.36);
        const float Dense = smoothstep(0.66, 1.20, Amount + (Lace.r - 0.45) * 0.55);
        const float FoamCover = saturate(max(Web, Dense * 0.94));
        // The hollows between the domes are shaded by them.
        const float FoamShade = lerp(0.22, 1.0, saturate(Lace.r * 0.55 + Lace.g * 0.45 - 0.10)) *
                                lerp(1.0, lerp(0.42, 1.05, Dome), saturate(Churn * 1.6));
        const float2 FoamSlope = BoilHere.yz * saturate(Churn * 1.5) * 1.5;
        // Bubbles carried under the surface make the water around the fall pale and cloudy.
        const float Bubbles = saturate(max(Churn * 1.25 - 0.12, exp(-Distance * 1.15) - 0.10)) * lerp(0.55, 1.0, Dome);
        Transmittance *= 1.0 - Bubbles * 0.75;

        // Seen from low down, a small tilt already flips what is mirrored: distant and quiet water uses its long waves.
        const float Tilt = max(lerp(0.16, 0.50, Fine) * lerp(0.45, 1.0, saturate(V.y * 2.5)), Near * 0.62);
        const float3 MirrorN = normalize(lerp(float3(0.0, 1.0, 0.0), N, Tilt) - float3(RingSlope.x * 0.45 + Wake.x, 0.0, RingSlope.y * 0.45 + Wake.y));
        const float MirrorFresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(MirrorN, V)), 5.0);

        const float Clear = 1.0 - FoamCover;
        Out.ShadingNormal = normalize(lerp(MirrorN, normalize(N + float3(0.45 - Lace.g, 0.0, 0.45 - Lace.r) * 0.7 - float3(FoamSlope.x, 0.0, FoamSlope.y)), FoamCover));
        Out.Reactive = saturate(0.25 + Churn);
        Out.Metallic = 0.0;
        Out.Roughness = lerp(0.085, 0.62, FoamCover);
        Out.Ao = 1.0;
        Out.DielectricF0 = float3(0.02, 0.02, 0.02);
        const float3 Scatter = lerp(float3(0.010, 0.034, 0.027), float3(0.20, 0.27, 0.25), Bubbles);
        Out.BaseColor.rgb = lerp(Scatter * (1.0 - Transmittance), float3(0.60, 0.64, 0.65) * FoamShade, FoamCover);
        Out.EmissiveNits = Behind * Transmittance * (1.0 - MirrorFresnel) * Clear;
        Out.BaseColor.a = 1.0;
        return Out;
    }
};
