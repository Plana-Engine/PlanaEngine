import SurfaceMaterial;
import WaterSurface;

// The surface mesh of a baked river (<key>/surface): uv0 is its place in meters, uv1 its velocity in m/s and the blue of
// the vertex color its foam. The custom texture holds the slopes of its ripples. Custom params: x height of the
// ripples, y amount of foam, z strength of the net of light on the bottom.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    // The baked surface leans where the river drops and around stones.
    float2 SurfaceSlope(SurfaceEvaluationInput Input) {
        return -Input.GeomNormal.xz / max(Input.GeomNormal.y, 0.2);
    }

    float2 RippleSlope(SurfaceEvaluationInput Input, float2 PlaceM) {
        const float2 Large = SampleWaterTexture(Input.Material.CustomBindlessIndex, PlaceM / 5.1).xy;
        const float2 Small = SampleWaterTexture(Input.Material.CustomBindlessIndex, PlaceM.yx / 1.9 + 0.37).yx;
        return (Large - 0.5) * 6.0 + (Small - 0.5) * 3.0;
    }

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float SpeedMps = length(Input.Uv1);
        const float Rough = saturate(0.1 + 0.45 * SpeedMps + 1.1 * Input.VertexColor.b);
        WaterSurface Water;
        Water.GroundM = Input.Uv0;
        Water.FlowMps = Input.Uv1;
        const WaterDrift Drift = Water.FindDrift(Input);
        const float RippleHeight = 0.3 * Rough * Input.Material.CustomParams.x;
        Water.Slope = SurfaceSlope(Input) + RippleHeight *
            lerp(RippleSlope(Input, Drift.PlaceA), RippleSlope(Input, Drift.PlaceB + 0.53), Drift.WeightB);
        // Ripples that a distant pixel averages away still spread the light of the sun.
        const float RippleMeanSquare = 1.4; // of what RippleSlope returns
        const float Averaged = smoothstep(0.02, 0.4, length(fwidth(Input.Uv0)));
        Water.HiddenSlope = 0.002 * Rough + Averaged * RippleMeanSquare * RippleHeight * RippleHeight;
        Water.Foam = saturate(Input.VertexColor.b * Input.Material.CustomParams.y);
        Water.ScatterColor = Input.Material.BaseColorFactor.rgb;
        Water.CausticStrength = Input.Material.CustomParams.z;
        return Water.Shade(Input);
    }
};
