import SurfaceMaterial;
import WaterSurface;

// The pool below the fall and the stream that leaves it. uv0: place in meters; uv1.x: meters from the foot of the fall.
// Vertex color: rg flow in m/s (0.5 is still, 1 is 1 m/s), b foam. The custom texture holds the slopes of the ripples.
// shader_params: x wave height, y amount of foam, z strength of the net of light on the bottom, w murkiness.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    float2 RippleSlope(SurfaceEvaluationInput Input, float2 PlaceM, float Fine) {
        const float2 Large = SampleWaterTexture(Input.Material.CustomBindlessIndex, PlaceM / 2.7).xy;
        const float2 Small = SampleWaterTexture(Input.Material.CustomBindlessIndex, PlaceM.yx / 1.05 + 0.37).yx;
        return (Large - 0.5) * 6.0 + (Small - 0.5) * 6.0 * lerp(0.1, 0.5, Fine);
    }

    // Domes of water that rise where the fall lands, slide outward and sink.
    float DomeHeight(SurfaceEvaluationInput Input, WaterDrift Drift) {
        const float A = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, Drift.PlaceA * 0.8).b;
        const float B = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, Drift.PlaceB * 0.8 + 0.57).b;
        return saturate((lerp(A, B, Drift.WeightB) - 0.28) * 2.1);
    }

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float FromFallM = Input.Uv1.x;
        const float Churn = Input.VertexColor.b;
        const float2 FlowMps = (Input.VertexColor.rg - 0.5) * 2.0;
        const float2 Outward = normalize(FlowMps + float2(1e-3, 1e-3));
        const float Near = exp(-FromFallM * 0.75);

        WaterSurface Water;
        Water.GroundM = Input.Uv0;
        Water.FlowMps = FlowMps + Outward * 0.5 * Near;
        const WaterDrift Drift = Water.FindDrift(Input);

        // Quiet water keeps only its long waves, so the stones under it stay readable.
        const float Fine = saturate(Churn * 2.2 + length(FlowMps) * 0.22);
        const float WaveHeight = Input.ShaderParams.x *
            (lerp(0.02, 0.2, saturate(Churn * 1.1 + length(FlowMps) * 0.34)) + 0.12 * Near);
        Water.Slope = WaveHeight *
            lerp(RippleSlope(Input, Drift.PlaceA, Fine), RippleSlope(Input, Drift.PlaceB + 0.53, Fine), Drift.WeightB);
        // Rings run out from where the fall lands.
        const float Uneven = SampleWaterTexture(Input.Material.AlbedoBindlessIndex, Input.Uv0 * 0.09).b * 1.6;
        const float Ring = cos(FromFallM * 21.0 - Input.TimeSec * 11.0 + Uneven * 6.0) * 0.6 +
            cos(FromFallM * 34.0 - Input.TimeSec * 15.0 - Uneven * 9.0) * 0.4;
        Water.Slope += Outward * Ring * Input.ShaderParams.x *
            (0.09 * exp(-FromFallM * 0.95) + 0.05 * exp(-FromFallM * 0.33));
        Water.HiddenSlope = 0.002 * Fine;

        const float Dome = DomeHeight(Input, Drift);
        const float Landing = exp(-FromFallM * 7.0) * lerp(0.45, 0.95, Dome);
        Water.Foam = saturate((Churn * lerp(0.35, 1.15, Dome) + Landing) * Input.ShaderParams.y);
        // Bubbles carried under the surface make the water around the fall pale and cloudy.
        const float Bubbles = saturate(max(Churn * 1.25 - 0.12, exp(-FromFallM * 1.6) - 0.1)) * lerp(0.55, 1.0, Dome);
        Water.AbsorptionPerM = float3(0.44, 0.19, 0.25) * Input.ShaderParams.w + Bubbles * 1.2;
        Water.ScatterColor = lerp(Input.Material.BaseColorFactor.rgb, float3(0.12, 0.16, 0.15), Bubbles);
        Water.CausticStrength = Input.ShaderParams.z;
        return Water.Shade(Input);
    }
};
