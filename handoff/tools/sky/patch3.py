exec(open('../rays/scratch/sky/patch1.py').read().split("R='engine/render/'")[0])
R='engine/render/'; S=R+'shaders/'
ed(S+'GpuTypes.slang',('static const f32 AirTableReachKm = 32.0f;\n','''static const f32 AirTableReachKm = 32.0f;
// The cloud layer is flat: a repeating pattern on a shell around the planet.
static const f32 CloudHeightKm = 5.0f;
static const f32 CloudTileKm = 36.0f;
static const u32 CloudNoiseDimension = 512u;
static const u32 CloudNoiseMips = 6u;
'''),
('struct SkyAtmospherePushConstants {','''struct GpuCloudLayer {
    // The sunlight that reaches the layer, per unit of light above the atmosphere.
    Vec3 SunShare = {0.0f, 0.0f, 0.0f};
    f32 Coverage = 0.0f;
    // Where the camera is in the pattern, from 0 to 1.
    Vec2 PatternOffset = {0.0f, 0.0f};
    u32 NoiseBindless = InvalidBindlessIndex;
};

struct SkyAtmospherePushConstants {'''),
('    u32 MultiScatteringBindless = InvalidBindlessIndex;\n};','''    u32 MultiScatteringBindless = InvalidBindlessIndex;
    u32 SkyTableBindless = InvalidBindlessIndex;
    u32 AirTableBindless = InvalidBindlessIndex;
    u32 FaceIndex = 0;
    u32 NoiseOctaves = 0;
    GpuCloudLayer Clouds;
};'''),
('    f32 CameraRadiusKm = GroundRadiusKm;\n};\n\nstruct GpuCloud','    f32 CameraRadiusKm = GroundRadiusKm;\n};\n\nstruct GpuCloud') if False else ('    u32 AirTableBindless = InvalidBindlessIndex;\n    f32 CameraRadiusKm = GroundRadiusKm;\n','    u32 AirTableBindless = InvalidBindlessIndex;\n    f32 CameraRadiusKm = GroundRadiusKm;\n    GpuCloudLayer Clouds;\n'))
s=open(S+'GpuTypes.slang').read()
# the layer must stand before its first user
i=s.index('struct GpuCloudLayer {'); j=s.index('};\n\n',i)+4; b=s[i:j]; s=s[:i]+s[j:]; k=s.index('struct GpuSceneGlobals {'); s=s[:k]+b+s[k:]
# IblBake no longer draws the atmosphere itself
s=s.replace('    u32 SkyTableBindless = InvalidBindlessIndex;\n    f32 CameraRadiusKm = GroundRadiusKm;\n};\n','    u32 SkyTableBindless = InvalidBindlessIndex;\n};\n',1)
open(S+'GpuTypes.slang','w',newline='\n').write(s)
ed(R+'src/RendererGpuTypes.h',('== 104, "IblBakePushConstants must be 104','== 100, "IblBakePushConstants must be 100'),('sizeof(SkyAtmospherePushConstants) == 48, "SkyAtmospherePushConstants must be 48','sizeof(SkyAtmospherePushConstants) == 92, "SkyAtmospherePushConstants must be 92'),('sizeof(GpuSceneGlobals) == 1356, "GpuSceneGlobals must be 1356','sizeof(GpuSceneGlobals) == 1384, "GpuSceneGlobals must be 1384'))
ed(S+'IblBake.slang',('''            const float3 TapDirection = CubeFaceUvToDirection(Push.FaceIndex, TapUv);
            if (Push.SkyTableBindless != 0xFFFFFFFFu) {
                Sky += SampleSkyTable(Push.SkyTableBindless, Push.CameraRadiusKm, TapDirection,
                                      Push.SunDirectionAndRoughness.xyz);
                continue;
            }
            Sky += EvaluateAnalyticalSky(TapDirection,
''','''            Sky += EvaluateAnalyticalSky(CubeFaceUvToDirection(Push.FaceIndex, TapUv),
'''),('#include "SkyAtmosphere.slang"\n\n',''))
open(S+'SkyClouds.slang','w',newline='\n').write('''// Needs SkyAtmosphere.slang.

// Coarser clouds from the pattern itself and the wisps at their edges from a smaller copy of it.
float CloudDepthAt(GpuCloudLayer Clouds, float2 Place, float Lod) {
    const uint Noise = NonUniformResourceIndex(Clouds.NoiseBindless);
    const float Shape = BindlessTextures[Noise].SampleLevel(Place, Lod).r;
    const float Wisps = BindlessTextures[Noise].SampleLevel(Place * 5.0 + 0.37, Lod + 2.32).r;
    const float Density = saturate((lerp(Shape, Wisps, 0.3) - lerp(0.72, 0.3, Clouds.Coverage)) * 4.0);
    return 10.0 * Density * Density;
}

// Light added by the clouds and the share of the sky behind them that is left. PixelAngle is the width of what is drawn.
float4 CloudsBefore(GpuCloudLayer Clouds, uint SkyTable, uint AirTable, float RadiusKm, float3 Direction,
                    float3 LightDirection, float PixelAngle) {
    if (Clouds.Coverage <= 0.0 || Direction.y <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float ShellKm = GroundRadiusKm + CloudHeightKm;
    const float DistanceKm = DistanceToSphereKm(RadiusKm, Direction.y, ShellKm);
    const float CosView = max((RadiusKm * Direction.y + DistanceKm) / ShellKm, 0.05);
    const float2 Place = Direction.xz * DistanceKm / CloudTileKm + Clouds.PatternOffset;
    const float TexelKm = CloudTileKm / float(CloudNoiseDimension);
    const float Lod = log2(max(DistanceKm * PixelAngle / (CosView * TexelKm), 1.0));
    const float Depth = CloudDepthAt(Clouds, Place, Lod);
    if (Depth <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    // The cloud between this place and the sun: about as far aside as the layer is thick.
    const float2 TowardLight = LightDirection.xz * 0.5 / CloudTileKm;
    const float LightDepth = 0.5 * (Depth + CloudDepthAt(Clouds, Place + TowardLight, Lod));
    const float CosToLight = dot(Direction, LightDirection);
    // Light that scatters more often passes more cloud and forgets where it came from.
    float SunLight = 0.0;
    float Share = 1.0;
    for (uint Bounce = 0u; Bounce < 3u; ++Bounce) {
        SunLight += Share * exp(-LightDepth * Share) * lerp(1.0 / (4.0 * Pi), MiePhase(CosToLight), Share * Share);
        Share *= 0.5;
    }
    const float3 SkyLight = 0.5 * (SampleSkyTable(SkyTable, RadiusKm, float3(0.0, 1.0, 0.0), LightDirection) +
                                   SampleSkyTable(SkyTable, RadiusKm, normalize(float3(-LightDirection.z, 0.4, LightDirection.x)),
                                                  LightDirection));
    const float Left = exp(-Depth / CosView);
    const float3 Light = (Clouds.SunShare * SkyTableLight * SunLight + SkyLight) * (1.0 - Left);
    // The air in front of the clouds. The table of the sky already holds that of the open parts.
    const float4 Air = SampleAirTable(AirTable, RadiusKm, Direction, LightDirection, DistanceKm);
    return float4(Light * Air.a + Air.rgb * (1.0 - Left), Left);
}
''')
ed(S+'Skybox.slang',('#include "SkyAtmosphere.slang"\n','#include "SkyAtmosphere.slang"\n#include "SkyClouds.slang"\n'),
('''        SkyColor = SampleSkyTable(Globals.SkyTableBindless, Globals.CameraRadiusKm, RayDirection,
                                  normalize(Globals.SunDirectionAndIntensity.xyz));
''','''        const float3 LightDirection = normalize(Globals.SunDirectionAndIntensity.xyz);
        const float PixelAngle = 2.0 * Globals.CameraParams.z * Globals.ViewportSizeAndInverse.w;
        const float4 Clouds = CloudsBefore(Globals.Clouds, Globals.SkyTableBindless, Globals.AirTableBindless,
                                           Globals.CameraRadiusKm, RayDirection, LightDirection, PixelAngle);
        CloudOpening = Clouds.a;
        SkyColor = SampleSkyTable(Globals.SkyTableBindless, Globals.CameraRadiusKm, RayDirection, LightDirection) *
                       Clouds.a +
                   Clouds.rgb;
'''),('Out.Color.rgb += SunDisc(Globals, RayDirection);','Out.Color.rgb += SunDisc(Globals, RayDirection) * CloudOpening;'))
s=open(S+'SkyAtmosphereTables.slang').read().replace('#include "SkyAtmosphere.slang"\n','#include "SkyAtmosphere.slang"\n#include "SkyClouds.slang"\n')+'''
[shader("fragment")]
float4 SkyCubeMain(FullscreenOutput Input) : SV_Target0 {
    const float3 Direction = CubeFaceUvToDirection(Push.FaceIndex, Input.Uv);
    const float PixelAngle = 2.0 * ddx(Input.Uv.x);
    const float4 Clouds = CloudsBefore(Push.Clouds, Push.SkyTableBindless, Push.AirTableBindless, Push.CameraRadiusKm,
                                       Direction, Push.LightDirection.xyz, PixelAngle);
    const float3 Sky =
        SampleSkyTable(Push.SkyTableBindless, Push.CameraRadiusKm, Direction, Push.LightDirection.xyz);
    return float4(Sky * Clouds.a + Clouds.rgb, 1.0);
}

float2 RandomSlope(uint2 Cell, uint Seed) {
    uint Hash = Cell.x * 0x9E3779B1u ^ Cell.y * 0x85EBCA77u ^ Seed * 0xC2B2AE3Du;
    Hash = (Hash ^ (Hash >> 15u)) * 0x2C1B3C6Du;
    Hash = (Hash ^ (Hash >> 12u)) * 0x297A2D39u;
    Hash ^= Hash >> 15u;
    const float Angle = float(Hash & 0xFFFFu) / 65536.0 * 2.0 * Pi;
    return float2(cos(Angle), sin(Angle));
}

// Gradient noise that repeats after Cells.
float RepeatingNoise(float2 Uv, uint Cells, uint Seed) {
    const float2 Place = Uv * float(Cells);
    const uint2 Cell = uint2(Place);
    const float2 Inside = Place - float2(Cell);
    const float2 Blend = Inside * Inside * Inside * (Inside * (Inside * 6.0 - 15.0) + 10.0);
    float Sum = 0.0;
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        const uint2 Step = uint2(Corner & 1u, Corner >> 1u);
        const float2 Weight = lerp(1.0 - Blend, Blend, float2(Step));
        Sum += Weight.x * Weight.y * dot(RandomSlope((Cell + Step) % Cells, Seed), Inside - float2(Step));
    }
    return Sum;
}

// A smaller mip leaves out the octaves that it cannot show.
[shader("fragment")]
float4 CloudNoiseMain(FullscreenOutput Input) : SV_Target0 {
    const float2 Bend = float2(RepeatingNoise(Input.Uv, 4u, 90u), RepeatingNoise(Input.Uv, 4u, 91u)) * 0.08;
    float Noise = 0.5;
    float Amplitude = 0.42;
    for (uint Octave = 0u; Octave < Push.NoiseOctaves; ++Octave) {
        Noise += Amplitude * RepeatingNoise(frac(Input.Uv + Bend), 6u << Octave, Octave);
        Amplitude *= 0.55;
    }
    return float4(Noise, 0.0, 0.0, 1.0);
}
'''
open(S+'SkyAtmosphereTables.slang','w',newline='\n').write(s)
ed(S+'SkyClouds.slang',('    const float Left = exp(-Depth / CosView);\n','''    // The table of the air ends before the farthest clouds do. They fade into the sky from there on.
    const float Seen = exp(-max(DistanceKm - AirTableReachKm, 0.0) / AirTableReachKm);
    const float Left = 1.0 - Seen * (1.0 - exp(-Depth / CosView));
'''),
('''    const float3 SkyLight = 0.5 * (SampleSkyTable(SkyTable, RadiusKm, float3(0.0, 1.0, 0.0), LightDirection) +
                                   SampleSkyTable(SkyTable, RadiusKm, normalize(float3(-LightDirection.z, 0.4, LightDirection.x)),
                                                  LightDirection));
''','''    const float3 Aside = normalize(float3(-LightDirection.z, 0.4, LightDirection.x));
    const float3 SkyLight = 0.5 * (SampleSkyTable(SkyTable, RadiusKm, float3(0.0, 1.0, 0.0), LightDirection) +
                                   SampleSkyTable(SkyTable, RadiusKm, Aside, LightDirection));
'''))
ed(S+'Skybox.slang',('    float3 SkyColor;\n','    float3 SkyColor;\n    float CloudOpening = 1.0;\n'))
ed(R+'include/plana/render/RenderSettings.h',('    f32 GroundHeightM = 0.0f;\n','    f32 GroundHeightM = 0.0f;\n    f32 CloudCoverage = 0.0f;\n    core::Vec2 CloudWindMps{0.0f, 0.0f};\n'))
X='engine/render_extract/'
ed(X+'include/plana/render_extract/RenderLookTuning.h',('    f32 GroundHeightM = 0.0f;\n','    f32 GroundHeightM = 0.0f;\n    f32 CloudCoverage = 0.0f;\n    core::Vec2 CloudWindMps{8.0f, 3.0f};\n'))
s=open(X+'src/RenderExtract.cpp',encoding='utf8').read(); import re
s,n=re.subn(r'(\.GroundHeightM = Atmosphere->GroundHeightM,\n)',r'\1            .CloudCoverage = Atmosphere->CloudCoverage,\n            .CloudWindMps = Atmosphere->CloudWindMps,\n',s); assert n==1; open(X+'src/RenderExtract.cpp','w',newline='',encoding='utf8').write(s)
ed(X+'src/RenderLookTuning.cpp',('            .Describe("Height of the world\'s y = 0 above the sea")\n','''            .Describe("Height of the world's y = 0 above the sea")
            .Field("CloudCoverage", &Self::CloudCoverage)
            .Range(0.0, 1.0)
            .Describe(
                "How much of the sky a thin, flat layer of clouds covers: 0 = none, 0.5 = broken clouds. The clouds "
                "do not shade the ground."
            )
            .Field("CloudWindMps", &Self::CloudWindMps)
            .Describe("How fast the clouds move toward +X and +Z, in meters per second")
'''))
ed(R+'src/RendererPipelines.h',('    rhi::ShaderHandle AirTableFs{};\n','    rhi::ShaderHandle AirTableFs{};\n    rhi::ShaderHandle SkyCubeFs{};\n    rhi::ShaderHandle CloudNoiseFs{};\n'),('    rhi::GraphicsPipelineHandle AirTablePipeline{};\n','    rhi::GraphicsPipelineHandle AirTablePipeline{};\n    rhi::GraphicsPipelineHandle SkyCubePipeline{};\n    rhi::GraphicsPipelineHandle CloudNoisePipeline{};\n'))
p=R+'src/RendererPipelinesScene.cpp'; s=open(p,encoding='utf8').read()
i=s.index('        Stage(\n            "SkyAtmosphereTables",\n            "SkyAtmosphereTables.slang",\n            "AirTableMain"'); j=s.index('        ),\n',i)+len('        ),\n'); s=s[:j]+s[i:j].replace('AirTable','SkyCube')+s[i:j].replace('AirTable','CloudNoise')+s[j:]
i=s.index('    Out.push_back(Graphics("AirTablePipeline"'); j=s.index('    }));\n',i)+len('    }));\n'); s=s[:j]+s[i:j].replace('AirTable','SkyCube')+s[i:j].replace('AirTable','CloudNoise')+s[j:]
open(p,'w',newline='',encoding='utf8').write(s)
ed(R+'src/RendererStateTypes.h',('    f32 CameraRadiusKm = 0.0f;\n','    f32 CameraRadiusKm = 0.0f;\n    GpuCloudLayer Clouds;\n'),('    SampledTexture AirTable;\n','    SampledTexture AirTable;\n    // Exists from the first scene with clouds on.\n    SampledTexture CloudNoise;\n'))
ed(R+'src/RendererState.h',('    void BakeSkyTables(','    [[nodiscard]] GpuCloudLayer MakeCloudLayer(const RenderSkyAtmosphereSettings& Atmosphere, const core::Vec3& SunDirection) const;\n    void BakeCloudNoiseIfNeeded(rhi::CommandList& Command);\n    void BakeSkyTables('))
ed(R+'src/RendererScene.cpp',('        Globals.SunColorAndIblIntensity.w /= SkyTableLight;\n','''        Globals.SunColorAndIblIntensity.w /= SkyTableLight;
        if (Environment.SkyAtmosphere) {
            Globals.Clouds = MakeCloudLayer(*Environment.SkyAtmosphere, F.SafeSun);
        }
'''))
ed('tests/render/TestGpuStructLayout.cpp',('            PLANA_CPP_FIELD(GpuSceneGlobals, CameraRadiusKm),\n','            PLANA_CPP_FIELD(GpuSceneGlobals, CameraRadiusKm),\n            PLANA_CPP_FIELD(GpuSceneGlobals, Clouds),\n'))
g=R+'src/RendererIbl.cpp'
s=open(g,encoding='utf8').read()
def rep(a,b,c=1):
  global s
  assert s.count(a)==c,(s.count(a),a[:90]); s=s.replace(a,b)
rep('A.SkyAtmosphere == B.SkyAtmosphere &&','A.SkyAtmosphere == B.SkyAtmosphere && AreCloudsClose(A.Clouds, B.Clouds) &&')
rep('bool GiveTheSameSky(','''// The light of the sky follows the clouds in steps of half a kilometer.
bool AreCloudsClose(const GpuCloudLayer& A, const GpuCloudLayer& B) {
    constexpr f32 StepKm = 0.5f;
    const core::Vec2 Apart = A.PatternOffset - B.PatternOffset;
    const core::Vec2 Shortest = Apart - glm::round(Apart);
    return B.Coverage <= 0.0f || glm::length(Shortest) * CloudTileKm <= StepKm;
}

bool GiveTheSameSky(''')
i=s.index('void DrawBakeOnCubeFaces('); s=s[:i]+'template <typename PushType>\n'+s[i:]; i=s.index('void DrawBakeOnCubeFaces('); s=s[:i]+s[i:].replace('    IblBakePushConstants Push\n','    PushType Push\n',1)
i=s.index('void DrawBake('); s=s[:i]+'template <typename PushType>\n'+s[i:].replace('    const IblBakePushConstants& Push\n','    const PushType& Push\n',1)
rep('        Inputs.CameraRadiusKm = RadiusKmAt(*Environment.SkyAtmosphere, ActiveScene.Camera.WorldOrigin.Y);\n','        Inputs.CameraRadiusKm = RadiusKmAt(*Environment.SkyAtmosphere, ActiveScene.Camera.WorldOrigin.Y);\n        Inputs.Clouds = MakeCloudLayer(*Environment.SkyAtmosphere, SafeSunDirection);\n')
i=s.index('void Renderer::ImplState::BakeSkyTables('); j=s.index('    const auto Draw =',i)
s=s[:i]+'''GpuCloudLayer Renderer::ImplState::MakeCloudLayer(
    const RenderSkyAtmosphereSettings& Atmosphere,
    const core::Vec3& SunDirection
) const {
    const core::WorldPosition64& Camera = ActiveScene.Camera.WorldOrigin;
    // The pattern moves with the wind, so the camera moves against it.
    const auto PlaceInPattern = [&](f64 CameraM, f32 WindMps) {
        const f64 Tiles = (CameraM - static_cast<f64>(WindMps) * static_cast<f64>(ActiveScene.ElapsedSec)) /
            (static_cast<f64>(CloudTileKm) * 1000.0);
        return static_cast<f32>(Tiles - std::floor(Tiles));
    };
    return GpuCloudLayer{
        .SunShare = LightThroughAtmosphere(Atmosphere.HazeScale, GroundRadiusKm + CloudHeightKm, SunDirection.y),
        .Coverage = Atmosphere.CloudCoverage,
        .PatternOffset =
            {PlaceInPattern(Camera.X, Atmosphere.CloudWindMps.x), PlaceInPattern(Camera.Z, Atmosphere.CloudWindMps.y)},
        .NoiseBindless = Ibl.CloudNoise.BindlessIndex,
    };
}

void Renderer::ImplState::BakeCloudNoiseIfNeeded(rhi::CommandList& Command) {
    if (Ibl.CloudNoise.IsValid()) {
        return;
    }
    const core::Result<SampledTexture> Created = CreateSampledTexture(
        RhiDevice,
        EnsureMaterialSampler(1),
        rhi::TextureDescription{
            .Width = CloudNoiseDimension,
            .Height = CloudNoiseDimension,
            .MipLevels = CloudNoiseMips,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "CloudNoise",
        },
        {}
    );
    if (!Created) {
        PLANA_LOG_ERROR("CloudNoise: {}", Created.error().Message);
        return;
    }
    Ibl.CloudNoise = *Created;
    const rhi::TextureHandle Noise = Ibl.CloudNoise.Texture;
    Command.TextureTransition(Noise, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    for (u32 Mip = 0; Mip < CloudNoiseMips; ++Mip) {
        const SkyAtmospherePushConstants Push{.NoiseOctaves = CloudNoiseMips - Mip};
        const rhi::RenderAttachment Target{
            .Texture = Noise,
            .LoadClear = false,
            .UseSubresource = true,
            .MipLevel = Mip,
        };
        DrawBake(Command, Pipelines.CloudNoisePipeline, Target, CloudNoiseDimension >> Mip, Push);
    }
    Command.TextureTransition(Noise, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

void Renderer::ImplState::BakeSkyTables(rhi::CommandList& Command, const IblBakeInputs& Inputs) {
    const SkyAtmospherePushConstants Push = MakeSkyPush(Ibl, Inputs);
'''+s[j:]
rep('IblBakePushConstants\nMakeSkyLightPush(' if 'IblBakePushConstants\nMakeSkyLightPush(' in s else 'IblBakePushConstants MakeSkyLightPush(','''SkyAtmospherePushConstants MakeSkyPush(const IblState& Ibl, const IblBakeInputs& Inputs) {
    SkyAtmospherePushConstants Push{
        .LightDirection = core::Vec4{Inputs.SunDirection, 0.0f},
        .GroundColor = core::Vec4{Inputs.GroundColor, 1.0f},
        .HazeScale = Inputs.SkyAtmosphere->HazeScale,
        .CameraRadiusKm = Inputs.CameraRadiusKm,
        .TransmittanceBindless = Ibl.SkyTransmittance.BindlessIndex,
        .MultiScatteringBindless = Ibl.SkyMultiScattering.BindlessIndex,
        .SkyTableBindless = Ibl.SkyTable.BindlessIndex,
        .AirTableBindless = Ibl.AirTable.BindlessIndex,
        .Clouds = Inputs.Clouds,
    };
    // The texture can be newer than the inputs.
    Push.Clouds.NoiseBindless = Ibl.CloudNoise.BindlessIndex;
    return Push;
}

IblBakePushConstants MakeSkyLightPush(''')
rep('''        BakeSkyCube(Command, Cubes, Inputs);
''','''        if (Inputs.Clouds.Coverage > 0.0f) {
            BakeCloudNoiseIfNeeded(Command);
        }
        BakeSkyCube(Command, Cubes, Inputs);
''')
rep('''    if (Inputs.SkyAtmosphere) {
        Push.SkyTableBindless = Ibl.SkyTable.BindlessIndex;
        Push.CameraRadiusKm = Inputs.CameraRadiusKm;
    }

''','\n')
rep('        DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Cube, Mip, MipDimension, Push);\n    }\n    Command.TextureTransition(Cube,','''        if (Inputs.SkyAtmosphere) {
            DrawBakeOnCubeFaces(Command, Pipelines.SkyCubePipeline, Cube, Mip, MipDimension, MakeSkyPush(Ibl, Inputs));
        } else {
            DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Cube, Mip, MipDimension, Push);
        }
    }
    Command.TextureTransition(Cube,''')
open(g,'w',newline='',encoding='utf8').write(s)
