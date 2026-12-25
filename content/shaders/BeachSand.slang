import SurfaceMaterial;

// Ground that the waves of the sea make wet: dark at once, shining until the water has sunk in.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        const float SinceWetSec = Input.Sea.BeachAt(Input.CameraRelativePosition.xz).SinceWetSec;
        const float Damp = exp(-SinceWetSec / 9.0);
        const float Film = exp(-SinceWetSec / 2.6);
        Out.BaseColor.rgb = lerp(Out.BaseColor.rgb, pow(Out.BaseColor.rgb, 1.18) * 0.58, 0.95 * Damp);
        Out.Roughness = lerp(lerp(Out.Roughness, 0.45, Damp), 0.08, Film);
        Out.ShadingNormal = normalize(lerp(Out.ShadingNormal, Input.GeomNormal, 0.85 * Damp));
        return Out;
    }
};
