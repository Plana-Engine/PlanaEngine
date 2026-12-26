import SurfaceMaterial;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

// Falling water played back from a simulation: 64 moments of a loop in an 8 x 8 atlas.
// Albedo: r torn (0 clear body, 1 loose drops), g thickness (1 = 0.25 m), b coverage.
// Normal: the water's own normal, in the sheet's front view. uv1: the mean flow in m/s, right and up.
// ShaderParams: x foam, y seconds to start later, z opacity.
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    static const float Columns = 8.0;
    static const float Moments = 64.0;
    static const float MomentSec = 0.034;
    static const float2 SheetMeters = float2(2.70, 2.60);

    float4 Moment(uint Bindless, float Index, float2 Uv) {
        const float Cell = fmod(Index, Moments);
        const float2 Corner = float2(fmod(Cell, Columns), floor(Cell / Columns));
        const float2 Inside = clamp(Uv, 0.004, 0.996);
        return BindlessTextures[NonUniformResourceIndex(Bindless)].SampleGrad(
            (Corner + Inside) / Columns, ddx(Uv) / Columns, ddy(Uv) / Columns);
    }

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float Now = (Input.TimeSec + Input.ShaderParams.y) / MomentSec;
        const float First = floor(Now);
        const float Between = Now - First;
        // Both moments are carried along the flow to now, so the water moves instead of fading from one to the other.
        const float2 PerMoment = float2(Input.Uv1.x, -Input.Uv1.y) * MomentSec / SheetMeters;
        const float2 UvA = Input.Uv0 - PerMoment * Between;
        const float2 UvB = Input.Uv0 + PerMoment * (1.0 - Between);
        const float4 A = Moment(Input.Material.AlbedoBindlessIndex, First, UvA);
        const float4 B = Moment(Input.Material.AlbedoBindlessIndex, First + 1.0, UvB);
        // At the foot the later moment has already left the sheet, at the lip the earlier one has not entered it.
        const float ShareOfB = UvB.y > 0.985 ? 0.0 : (UvA.y < 0.015 ? 1.0 : Between);
        const float WeightA = A.b * (1.0 - ShareOfB);
        const float WeightB = B.b * ShareOfB;
        const float Coverage = WeightA + WeightB;
        const float ShareB = WeightB / max(Coverage, 0.001);
        const float4 Water = lerp(A, B, ShareB);
        const float2 Bend = lerp(
            Moment(Input.Material.NormalBindlessIndex, First, UvA).rg,
            Moment(Input.Material.NormalBindlessIndex, First + 1.0, UvB).rg, ShareB) * 2.0 - 1.0;
        // The level's space is the simulation's turned by half a turn.
        const float3 N = normalize(float3(-Bend.x, Bend.y, -sqrt(saturate(1.0 - dot(Bend, Bend))) - 0.05));

        const float Torn = Water.r;
        const float Thickness = Water.g * 0.25;
        const float Foam = saturate((0.03 + Torn * 0.80 + smoothstep(0.08, 0.50, Input.Uv0.y) * 0.50) * Input.ShaderParams.x);

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        // Torn water scatters light through itself: it is lit from above as much as from the front.
        Out.ShadingNormal = normalize(N + float3(0.0, 0.45, 0.0) * Foam);
        Out.Metallic = 0.0;
        Out.Ao = 1.0;
        // Where there is no water, nothing shines.
        const float Wet = saturate(Coverage * 2.0);
        Out.Roughness = lerp(1.0, lerp(0.10, 0.45, Foam), Wet);
        Out.DielectricF0 = float3(0.02, 0.02, 0.02) * Wet;
        Out.EmissiveNits = float3(0.0, 0.0, 0.0);
        Out.Reactive = 0.85;
        Out.BaseColor.rgb = float3(0.74, 0.78, 0.79) * lerp(0.45, 1.0, saturate(Thickness * 14.0)) * Foam;
        if (Input.Behind.Exists()) {
            const float Facing = saturate(dot(N, Input.ViewDirection));
            const float Fresnel = 0.02 + 0.98 * pow(1.0 - Facing, 5.0);
            const float3 Through = Input.Behind.ColorNits(Input.FragmentUv + float2(-Bend.x, -Bend.y) * 0.035);
            Out.EmissiveNits = Through * exp(-Thickness * float3(1.6, 0.5, 0.6)) * (1.0 - Foam) * (1.0 - Fresnel);
        }
        Out.BaseColor.a = Coverage * lerp(0.80, 1.0, saturate(Thickness * 30.0)) * Input.ShaderParams.z;
        return Out;
    }
};
