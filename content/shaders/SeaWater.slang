import SurfaceMaterial;
import WaterSurface;

// The sea of a SeaComponent. The base color of the material is the color of deep water.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const SeaSurfacePoint Sea = Input.Sea.At(Input.Uv0, Input.TimeSec);
        if (!Sea.IsWater) {
            discard;
        }
        WaterSurface Water;
        Water.GroundM = Input.Uv0;
        Water.FlowMps = Sea.FlowMps;
        Water.Slope = Sea.Slope;
        Water.HiddenSlope = Sea.HiddenSlope;
        Water.Foam = Sea.Foam;
        Water.AbsorptionPerM = float3(0.42, 0.085, 0.075);
        // Light shines through the thin tops of the waves.
        const float ThinTop = saturate(Input.CameraRelativePosition.y - Input.Sea.LevelY) * 1.6;
        Water.ScatterColor = Input.Material.BaseColorFactor.rgb * (1.0 + 1.5 * ThinTop);
        Water.CausticStrength = 0.6;
        return Water.Shade(Input);
    }
};
