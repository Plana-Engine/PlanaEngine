module SurfaceMaterial;

import PbrCommon;
import SceneBindings;
import SeaShore;

// The waves that bodies make on water around the camera, in camera-relative meters.
public struct WaterRipples {
    public bool Exist;
    public float2 Corner;

    public float Height(float2 PositionXz) {
        const float2 Uv = (PositionXz - Corner) / (WaterRippleCells * WaterRippleCellM);
        if (!Exist || any(Uv < 0.0) || any(Uv > 1.0)) {
            return 0.0;
        }
        return Lighting.WaterRipple.SampleLevel(Lighting.LinearClamp, Uv, 0.0).r;
    }

    // How much the surface climbs along x and z.
    public float2 Slope(float2 PositionXz) {
        const float2 Step = float2(WaterRippleCellM, 0.0);
        return float2(
            Height(PositionXz + Step.xy) - Height(PositionXz - Step.xy),
            Height(PositionXz + Step.yx) - Height(PositionXz - Step.yx)
        ) / (2.0 * WaterRippleCellM);
    }
};

public struct SeaSurfacePoint {
    public float2 Slope; // how much the surface climbs along x and z of the world
    // Mean square of the slopes too small to see at this distance.
    public float HiddenSlope;
    public float Foam;
    public float2 FlowMps; // of the water that runs up a beach and back, along x and z of the sea
    public bool IsWater; // false on the beach where the water does not reach now
};

// The waves of the sea in the scene.
public struct SeaWaves {
    public bool HasWaves;
    public float3 PatchSizesM;
    public float LevelY; // of the still water, camera-relative
    public float2 AxisX;
    public float2 Origin; // camera-relative
    public SeaShore Shore;

    float2 TurnToWorld(float2 OnSea) {
        return OnSea.x * AxisX + OnSea.y * float2(-AxisX.y, AxisX.x);
    }

    float4 PatchWaves(uint Patch, float2 RestM) {
        return Lighting.SeaWaves.Sample(Lighting.MaterialSampler, float3(RestM / PatchSizesM[Patch], float(Patch)));
    }

    // RestM: Uv0 of the sea surface.
    public SeaSurfacePoint At(float2 RestM, float TimeSec) {
        SeaSurfacePoint Out;
        Out.Slope = float2(0.0, 0.0);
        Out.HiddenSlope = 0.0;
        Out.Foam = 0.0;
        Out.FlowMps = float2(0.0, 0.0);
        Out.IsWater = true;
        if (!HasWaves) {
            return Out;
        }
        // Ripples too short to be worked out: the finest patch again, smaller, and pushed on because its waves would
        // run too slowly at that size.
        const ShoreWater Beach = Shore.At(RestM, 0.0);
        const float3 PatchesLeft = SeaShore.WindWavesLeft(Beach.DepthM);
        const float2 Ripples = PatchWaves(SeaPatchCount - 1u, RestM * 5.3 + float2(0.0, 1.6) * TimeSec).xy;
        float2 Slope = 0.6 * smoothstep(-0.05, 0.3, Beach.DepthM) * Ripples;
        for (uint Patch = 0u; Patch < SeaPatchCount; ++Patch) {
            const float4 Waves = PatchWaves(Patch, RestM);
            const float Left = PatchesLeft[Patch];
            Slope += Left * Waves.xy;
            Out.HiddenSlope += Left * Left * max(Waves.w - dot(Waves.xy, Waves.xy), 0.0);
            Out.Foam += Left * Waves.z;
        }
        if (Beach.DepthM < 1000.0) {
            const float StepM = max(0.06, 0.5 * length(fwidth(RestM)));
            const float Here = ShoreSurfaceHeightM(Beach, 0.0);
            const float2 Around = float2(
                ShoreSurfaceHeightM(Shore.At(RestM + float2(StepM, 0.0), 0.0), 0.0),
                ShoreSurfaceHeightM(Shore.At(RestM + float2(0.0, StepM), 0.0), 0.0)
            );
            Slope += clamp((Around - Here) / StepM, -1.4, 1.4);
            const float Broken =
                (max(Out.Foam, Beach.Foam) + 0.5 * Beach.Roller) * smoothstep(-0.02, 0.06, Beach.DepthM);
            Out.Foam = max(Broken, Beach.SheetFoam * (1.0 - smoothstep(0.05, 0.35, Beach.DepthM)));
            Out.FlowMps = Beach.SheetVelocityMps * (1.0 - smoothstep(0.02, 0.3, Beach.DepthM));
            Out.IsWater = Beach.DepthM > 0.0 || Beach.BehindEdgeM > 0.0;
        }
        Out.Slope = TurnToWorld(Slope);
        Out.Foam = saturate(Out.Foam);
        return Out;
    }
};

// The opaque scene behind a transparent surface, in camera-relative meters. An opaque surface has none.
public struct SceneBehind {
    public bool IsSeen;
    public float CameraExposure;
    public float4x4 ViewProj;
    public float4x4 InverseViewProj;

    public bool Exists() {
        return IsSeen;
    }

    public float2 ScreenUv(float3 Position) {
        float4 Clip = mul(ViewProj, float4(Position, 1.0));
        return float2(Clip.x / Clip.w * 0.5 + 0.5, 0.5 - Clip.y / Clip.w * 0.5);
    }

    public float3 ColorNits(float2 Uv) {
        return Lighting.SceneBehindColor.SampleLevel(Lighting.LinearClamp, saturate(Uv), 0.0).rgb / CameraExposure;
    }

    public float3 Position(float2 Uv) {
        float Depth = Lighting.PrepassDepth.SampleLevel(Lighting.NearestClamp, saturate(Uv), 0.0).r;
        float4 World = mul(InverseViewProj, float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, min(Depth, 0.999999), 1.0));
        return World.xyz / World.w;
    }
};

public struct SurfaceEvaluationInput {
    public WaterRipples Ripples;
    public SeaWaves Sea;
    public SceneBehind Behind;
    public float2 FragmentUv;
    public float3 CameraRelativePosition;
    public float3 WrappedWorldPosition;
    public float3 GeomNormal;
    public float3 ShadingNormal;
    public float3 ViewDirection;
    public float2 Uv0;
    public float2 Uv1;
    public float4 VertexColor;
    public float4 ShaderParams;
    public float4 BaseColor;
    public float3 EmissiveNits;
    public float Metallic;
    public float Roughness;
    public float Ao;
    // Reflectance seen head-on where the surface is not metal.
    public float3 DielectricF0;
    public float TimeSec;
    public GpuMaterialData Material;
};

public struct SurfaceEvaluationOutput {
    public float4 BaseColor;
    public float3 EmissiveNits;
    public float3 ShadingNormal;
    public float Metallic;
    public float Roughness;
    public float Ao;
    public float3 DielectricF0;
    // How little the temporal anti-aliasing may reuse of earlier frames where this surface is transparent: 0 for
    // still glass, 1 for a pattern that runs across the surface.
    public float Reactive;
    // How well snow lies on it, from 0 to 1.
    public float SnowHold;
};

// One of the materials that the surface's own material mixes.
public GpuMaterialData LoadLayerMaterial(SurfaceEvaluationInput Input, uint Layer) {
    return Scene.Materials[Input.Material.LayerMaterials[Layer]];
}

public interface ISurfaceMaterial {
    SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input);
};

public struct DefaultSurfaceMaterial : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out;
        Out.BaseColor = Input.BaseColor;
        Out.EmissiveNits = Input.EmissiveNits;
        Out.ShadingNormal = Input.ShadingNormal;
        Out.Metallic = Input.Metallic;
        Out.Roughness = Input.Roughness;
        Out.Ao = Input.Ao;
        Out.DielectricF0 = Input.DielectricF0;
        Out.Reactive = 0.0;
        Out.SnowHold = 1.0;
        return Out;
    }
};

// The normal of a surface that rises by HeightM. Strength 0 leaves it flat.
// M. Mikkelsen, "Bump mapping unparametrized surfaces on the GPU" (2010).
public float3 BumpNormal(float3 N, float3 P, float HeightM, float Strength = 1.0) {
    const float3 Dx = ddx(P);
    const float3 Dy = ddy(P);
    const float3 AcrossX = cross(Dy, N);
    const float3 AcrossY = cross(N, Dx);
    const float Area = dot(Dx, AcrossX);
    const float3 Slope = sign(Area) * (ddx(HeightM) * AcrossX + ddy(HeightM) * AcrossY);
    return normalize(max(abs(Area), 1e-12) * N - Slope * Strength);
}
