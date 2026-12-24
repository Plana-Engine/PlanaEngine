def ed(p,*rs):
    s=open(p,encoding="utf8",newline="").read(); nl="\r\n" if "\r\n" in s else "\n"; s=s.replace("\r\n","\n")
    for r in rs:
        a,b=r[:2]; c=r[2] if len(r)>2 else 1
        assert s.count(a)==c,(p,a,s.count(a)); s=s.replace(a,b)
    open(p,"w",encoding="utf8",newline="").write(s.replace("\n",nl))
S="engine/render/shaders/"; R="engine/render/"
ed(S+"GpuTypes.slang",("    u32 DeformedVertexBase = 0;\n    Vec4 FaceCenter","    u32 DeformedVertexBase = 0;\n    Vec3 EmissionScale = {1.0f, 1.0f, 1.0f};\n    Vec4 FaceCenter"),
 ("    Vec4 RectSize = {0.0f, 0.0f, 0.0f, 0.0f}; // half width, half height, number of lit sides","    // Half width, half height and number of lit sides of a rectangle, and whether a mesh in the scene is the source.\n    Vec4 RectSizeAndSource = {0.0f, 0.0f, 0.0f, 0.0f};"),
 ("static const u32 RayMaskDeformed = 2u;","static const u32 RayMaskDeformed = 2u;\nstatic const u32 RayMaskLightSource = 4u;"))
ed(S+"AreaLights.slang",("RectSize.","RectSizeAndSource.",3))
ed(S+"PbrCommon.slang",("public static const uint InstanceFlagToon = 262144u;","public static const uint InstanceFlagToon = 262144u;\npublic static const uint InstanceFlagLightSource = 524288u;"),
 ("public bool IsRectLocalLight(","// The light comes out of a mesh in the scene, so the mesh neither blocks it nor lights surfaces a second time.\npublic bool HasSourceMesh(GpuLocalLight Light) {\n    return Light.RectSizeAndSource.w > 0.5;\n}\n\npublic bool IsRectLocalLight("),
 ("    public float ClearcoatNdotV;\n};","    public float ClearcoatNdotV;\n    // The part of the base and the coat highlight that reflections do not already show.\n    public float HighlightShare;\n    public float ClearcoatHighlightShare;\n};"),
 ("D * Visibility * F * Surface.EnergyCompensation) * NdotL","D * Visibility * F * Surface.EnergyCompensation * Surface.HighlightShare) * NdotL"),
 ("CoatD * CoatVisibility * Fc * CoatNdotL)","CoatD * CoatVisibility * Fc * CoatNdotL * Surface.ClearcoatHighlightShare)"))
ed(S+"AreaLights.slang",("                      Surface.EnergyCompensation;","                      (Surface.EnergyCompensation * Surface.HighlightShare);"),("               Coat * Surface.ClearcoatFactor;","               Coat * (Surface.ClearcoatFactor * Surface.ClearcoatHighlightShare);"))
ed(S+"LocalLighting.slang",("                              PbrSurface Surface) {\n","                              PbrSurface BaseSurface, float ReflectedShare) {\n"),
 ("        float3 L;\n        float3 Radiance;\n        if (!EvaluateLocalLight(Light, P, L, Radiance)) {\n            continue;\n        }\n        if (IsRect","        float3 L;\n        float3 Radiance;\n        if (!EvaluateLocalLight(Light, P, L, Radiance)) {\n            continue;\n        }\n        PbrSurface Surface = BaseSurface;\n        if (HasSourceMesh(Light)) {\n            const bool CoatReflects = Surface.ClearcoatFactor > 0.0;\n            Surface.HighlightShare = CoatReflects ? 1.0 : 1.0 - ReflectedShare;\n            Surface.ClearcoatHighlightShare = 1.0 - ReflectedShare;\n        }\n        if (IsRect"))
ed(S+"PbrLit.slang",("EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface);","EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface,\n                                       ScreenReflection.a);"),
 ("        Surface.ClearcoatNdotV = max(dot(GeomN, V), 1e-4);\n","        Surface.ClearcoatNdotV = max(dot(GeomN, V), 1e-4);\n        Surface.HighlightShare = 1.0;\n        Surface.ClearcoatHighlightShare = 1.0;\n"),
 ("        Material.EmissiveNitsAndNormalScale.xyz;\n","        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale;\n"),
 ("        Material.EmissiveNitsAndNormalScale.xyz * Globals.CameraExposure;","        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale * Globals.CameraExposure;"))
ed(S+"RayHitShading.slang",("inout RayQuery<Flags> Query) {\n    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, SceneRayMask, Ray);","uint Mask, inout RayQuery<Flags> Query) {\n    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, Mask, Ray);"),
 ("float3 Direction, float Distance) {","float3 Direction, float Distance, uint Mask) {"),("    TraceScene(Globals, Ray, Query);","    TraceScene(Globals, Ray, Mask, Query);"),
 ("SunL, GiMissDistance)","SunL, GiMissDistance, SceneRayMask)"),
 ("        if (!IsOccluded(Globals, Origin, L, max(LightDistance - ShadowRayBias, 0.0))) {","        uint Mask = HasSourceMesh(Light) ? SceneRayMask & ~RayMaskLightSource : SceneRayMask;\n        if (!IsOccluded(Globals, Origin, L, max(LightDistance - ShadowRayBias, 0.0), Mask)) {"),
 ("                      Material.EmissiveNitsAndNormalScale.xyz * Globals.CameraExposure;","                      Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale * Globals.CameraExposure;\n    if (!SeesLightSources && (Instance.Flags & InstanceFlagLightSource) != 0u) {\n        Emissive = float3(0.0, 0.0, 0.0);\n    }"),
 ("The including file sets SceneRayMask to the\n// meshes its rays can hit.","The including file sets SceneRayMask to the\n// meshes its rays can hit, and SeesLightSources to whether its rays may find the glow of a mesh that already lights the\n// scene as a light."))
ed(S+"ProbeGiTrace.slang",("static const uint SceneRayMask = RayMaskStatic;","static const uint SceneRayMask = RayMaskStatic | RayMaskLightSource;\nstatic const bool SeesLightSources = false;"),("TraceScene(Globals, Ray, Query)","TraceScene(Globals, Ray, SceneRayMask, Query)"))
ed(S+"ScreenReflectionRays.slang",("RayMaskStatic | RayMaskDeformed;","RayMaskStatic | RayMaskDeformed | RayMaskLightSource;\nstatic const bool SeesLightSources = true;"),("TraceScene(Globals, Ray, Query)","TraceScene(Globals, Ray, SceneRayMask, Query)"))
ed(S+"CullInstances.slang",("static const uint CullFilterWithoutToon = 128u;","static const uint CullFilterWithoutToon = 128u;\nstatic const uint CullFilterWithoutLightSources = 256u;"),("    if (Push.CullingEnabled != 0u &&","    if ((Push.FilterFlags & CullFilterWithoutLightSources) != 0u && (Instance.Flags & InstanceFlagLightSource) != 0u) {\n        return;\n    }\n\n    if (Push.CullingEnabled != 0u &&"))
ed(R+"include/plana/render/ShaderInterop.h",("inline constexpr u32 InstanceFlagToon = 262144u;","inline constexpr u32 InstanceFlagToon = 262144u;\ninline constexpr u32 InstanceFlagLightSource = 524288u;"),("inline constexpr u32 CullFilterWithoutToon = 128u;","inline constexpr u32 CullFilterWithoutToon = 128u;\ninline constexpr u32 CullFilterWithoutLightSources = 256u;"))
ed(R+"src/RendererGpuTypes.h",("sizeof(GpuInstanceData) == 260, \"GpuInstanceData must be 260","sizeof(GpuInstanceData) == 272, \"GpuInstanceData must be 272"))
ed("tests/render/TestGpuStructLayout.cpp",("            PLANA_CPP_FIELD(GpuInstanceData, DeformedVertexBase),\n","            PLANA_CPP_FIELD(GpuInstanceData, DeformedVertexBase),\n            PLANA_CPP_FIELD(GpuInstanceData, EmissionScale),\n"),("GpuLocalLight, RectSize)","GpuLocalLight, RectSizeAndSource)"))
ed(R+"include/plana/render/RenderScene.h",("    core::Vec4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};\n    core::Vec2 UvScale{1.0f, 1.0f};\n    bool UseBind","    core::Vec4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};\n    core::Vec2 UvScale{1.0f, 1.0f};\n    // Set for the mesh a light shines from: the materials' nits times this give the light its lumens.\n    std::optional<core::Vec3> LightSourceEmissionScale;\n    bool UseBind"),("    bool RectTwoSided = false;\n","    bool RectTwoSided = false;\n    bool HasSourceMesh = false;\n"))
ed(R+"src/RendererScene.cpp",(".RectSize = core::Vec4{Light.RectHalfSizeM, Light.RectTwoSided ? 2.0f : 1.0f, 0.0f},",".RectSizeAndSource = core::Vec4{\n                    Light.RectHalfSizeM,\n                    Light.RectTwoSided ? 2.0f : 1.0f,\n                    Light.HasSourceMesh ? 1.0f : 0.0f,\n                },"),
 ("        Instance.UvScale = Object.UvScale;\n","        Instance.UvScale = Object.UvScale;\n        if (Object.LightSourceEmissionScale) {\n            Instance.EmissionScale = *Object.LightSourceEmissionScale;\n            InstanceFlags |= interop::InstanceFlagLightSource;\n        }\n"))
ed(R+"src/RendererStateTypes.h",("    u32 X = 0;\n    u32 Y = 0;\n    u32 Size = 0;\n};\n\nstruct ParticleSlotRange","    u32 X = 0;\n    u32 Y = 0;\n    u32 Size = 0;\n    bool SkipLightSources = false;\n};\n\nstruct ParticleSlotRange"))
ed(R+"src/RendererShadowsAndProbes.cpp",("            LocalShadowView{.ViewProj = ViewProj, .X = Tile.X, .Y = Tile.Y, .Size = Tile.Size}","            LocalShadowView{\n                .ViewProj = ViewProj,\n                .X = Tile.X,\n                .Y = Tile.Y,\n                .Size = Tile.Size,\n                .SkipLightSources = Lights[Tile.LightIndex].HasSourceMesh,\n            }"))
s=open(R+"src/RendererCulling.cpp",encoding="utf8").read(); i=s.index("FrameLocalShadowViews[TileIndex].ViewProj"); j=s.index("Push.FilterFlags = interop::CullFilterShadowCasters;",i)
s=s[:j]+"Push.FilterFlags = interop::CullFilterShadowCasters |\n                    (FrameLocalShadowViews[TileIndex].SkipLightSources ? interop::CullFilterWithoutLightSources : 0u);"+s[j+len("Push.FilterFlags = interop::CullFilterShadowCasters;"):]
open(R+"src/RendererCulling.cpp","w",encoding="utf8",newline="\n").write(s)
ed(R+"src/RendererRayScene.cpp",(".Mask = static_cast<u8>(Deformed ? RayMaskDeformed : RayMaskStatic),",".Mask = static_cast<u8>(RayMaskOf(Instance.Flags)),"),("}  // namespace\n","[[nodiscard]] u32 RayMaskOf(u32 InstanceFlags) {\n    if ((InstanceFlags & interop::InstanceFlagDeformed) != 0u) {\n        return RayMaskDeformed;\n    }\n    return (InstanceFlags & interop::InstanceFlagLightSource) != 0u ? RayMaskLightSource : RayMaskStatic;\n}\n\n}  // namespace\n"))
# asset
ed("engine/asset/include/plana/asset/AssetFormat.h",("inline constexpr u32 ChunkIndexU32 = MakeFourCC('I', 'D', 'X', '0');","inline constexpr u32 ChunkIndexU32 = MakeFourCC('I', 'D', 'X', '0');\ninline constexpr u32 ChunkMeshEmission = MakeFourCC('E', 'M', 'I', 'T');"))
ed("engine/asset/include/plana/asset/AssetTypes.h",("    std::vector<u32> Indices;\n\n    [[nodiscard]] bool HasExtra","    std::vector<u32> Indices;\n    // The nits of the whole surface added up over its area in square meters; zero when nothing glows.\n    core::Vec3 EmissionNitsM2{0.0f, 0.0f, 0.0f};\n\n    [[nodiscard]] bool HasExtra"))
ed("engine/asset/src/AssetManager.cpp",("    const std::span<const u8> MaterialJsonBytes = Reader.OptionalBytes(ChunkMaterialRefTable);\n    Reader.Check(AllFinite(Mesh","    if (const std::span<const u8> Emission = Reader.OptionalBytes(ChunkMeshEmission); !Emission.empty()) {\n        Reader.Check(Emission.size() == sizeof(core::Vec3), \"the mesh emission is not three numbers\");\n        std::memcpy(&Mesh.EmissionNitsM2, Emission.data(), std::min(Emission.size(), sizeof(core::Vec3)));\n    }\n    const std::span<const u8> MaterialJsonBytes = Reader.OptionalBytes(ChunkMaterialRefTable);\n    Reader.Check(AllFinite(Mesh"))
C="tools/cooker/"
ed(C+"include/plana/cooker/GltfCooker.h",("    std::vector<std::string> MaterialSlotPaths;\n};","    std::vector<std::string> MaterialSlotPaths;\n    core::Vec3 EmissionNitsM2{0.0f, 0.0f, 0.0f};\n};"))
ed(C+"src/MeshCooker.cpp",("    Add(asset::ChunkIndexU32, core::BytesOfArray(Merged.Indices));\n","    Add(asset::ChunkIndexU32, core::BytesOfArray(Merged.Indices));\n    if (EmissionNitsM2 != core::Vec3{0.0f}) {\n        Add(asset::ChunkMeshEmission, core::BytesOf(EmissionNitsM2));\n    }\n"),("    const std::string& MaterialJsonString\n) {","    const core::Vec3& EmissionNitsM2,\n    const std::string& MaterialJsonString\n) {"),("Layout, Morphs, MaterialJsonString);","Layout, Morphs, Input.EmissionNitsM2, MaterialJsonString);"))
ed(C+"src/GltfCookJob.h",("    void ReadPrimitiveAttributes(\n","    // The nits of the primitive's material added up over its triangles.\n    [[nodiscard]] core::Vec3 SumEmission(\n        const fastgltf::Primitive& Primitive,\n        std::span<const asset::PbrStaticVertex> Vertices,\n        std::span<const u32> Indices\n    );\n    void ReadPrimitiveAttributes(\n"))
ed(C+"src/GltfMeshCooker.cpp",("    const auto BaseVertexOffset = static_cast<u32>(MeshIn.Vertices.size());\n","    MeshIn.EmissionNitsM2 += SumEmission(Primitive, PrimitiveVertices, PrimitiveIndices);\n\n    const auto BaseVertexOffset = static_cast<u32>(MeshIn.Vertices.size());\n"),
("void GltfCookJob::ReadPrimitiveAttributes(\n",'''core::Vec3 GltfCookJob::SumEmission(
    const fastgltf::Primitive& Primitive,
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices
) {
    if (!Primitive.materialIndex.has_value()) {
        return core::Vec3{0.0f};
    }
    const fastgltf::Material& Material = Gltf.materials[*Primitive.materialIndex];
    const core::Vec3 Nits =
        core::Vec3{Material.emissiveFactor[0], Material.emissiveFactor[1], Material.emissiveFactor[2]} *
        static_cast<f32>(Material.emissiveStrength);
    if (Nits == core::Vec3{0.0f}) {
        return core::Vec3{0.0f};
    }
    const DecodedImageRgba* Image = Material.emissiveTexture.has_value()
        ? TryGetDecodedGltfTextureImage(Material.emissiveTexture->textureIndex)
        : nullptr;
    core::Vec3 Sum{0.0f};
    for (usize First = 0; First + 2 < Indices.size(); First += 3) {
        const asset::PbrStaticVertex& A = Vertices[Indices[First]];
        const asset::PbrStaticVertex& B = Vertices[Indices[First + 1]];
        const asset::PbrStaticVertex& C = Vertices[Indices[First + 2]];
        const core::Vec3 Origin = glm::make_vec3(A.Position.data());
        const f32 AreaM2 = 0.5f *
            glm::length(glm::cross(
                glm::make_vec3(B.Position.data()) - Origin,
                glm::make_vec3(C.Position.data()) - Origin
            ));
        const core::Vec3 Pattern = Image == nullptr
            ? core::Vec3{1.0f}
            : AverageOverTriangle(
                  *Image,
                  glm::make_vec2(A.Uv0.data()),
                  glm::make_vec2(B.Uv0.data()),
                  glm::make_vec2(C.Uv0.data())
              );
        Sum += Pattern * AreaM2;
    }
    return Sum * Nits * (Material.doubleSided ? 2.0f : 1.0f);
}

void GltfCookJob::ReadPrimitiveAttributes(
'''))
