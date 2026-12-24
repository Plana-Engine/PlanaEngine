exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
ed("tools/cooker/src/GltfMeshCooker.cpp",("u32 PackRgba8Color(const core::Vec4& Color) noexcept {",'''core::Vec3 SrgbTexelToLinear(const DecodedImageRgba& Image, core::Vec2 Uv) {
    const auto Wrap = [](f32 Coordinate, u32 Size) {
        const f32 Fraction = Coordinate - std::floor(Coordinate);
        return std::min(static_cast<u32>(Fraction * static_cast<f32>(Size)), Size - 1u);
    };
    const usize Texel = (static_cast<usize>(Wrap(Uv.y, Image.Height)) * Image.Width + Wrap(Uv.x, Image.Width)) * 4u;
    core::Vec3 Linear{0.0f};
    for (i32 Channel = 0; Channel < 3; ++Channel) {
        const f32 Value = static_cast<f32>(Image.PixelsRgba8[Texel + static_cast<usize>(Channel)]) / 255.0f;
        Linear[Channel] = Value <= 0.04045f ? Value / 12.92f : std::pow((Value + 0.055f) / 1.055f, 2.4f);
    }
    return Linear;
}

// The mean color of an sRGB image inside a triangle, sampled about once per texel.
core::Vec3 AverageOverTriangle(const DecodedImageRgba& Image, core::Vec2 A, core::Vec2 B, core::Vec2 C) {
    if (Image.PixelsRgba8.empty()) {
        return core::Vec3{1.0f};
    }
    constexpr f32 MaxSteps = 512.0f;
    const core::Vec2 Size{static_cast<f32>(Image.Width), static_cast<f32>(Image.Height)};
    const f32 LongestEdge = std::max({glm::length((B - A) * Size), glm::length((C - A) * Size), 1.0f});
    const u32 Steps = static_cast<u32>(std::ceil(std::min(LongestEdge, MaxSteps)));
    core::Vec3 Sum{0.0f};
    u32 Count = 0;
    for (u32 Row = 0; Row < Steps; ++Row) {
        for (u32 Column = 0; Column < Steps - Row; ++Column) {
            const f32 WeightB = (static_cast<f32>(Row) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            const f32 WeightC = (static_cast<f32>(Column) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            Sum += SrgbTexelToLinear(Image, A + (B - A) * WeightB + (C - A) * WeightC);
            ++Count;
        }
    }
    return Sum / static_cast<f32>(Count);
}

u32 PackRgba8Color(const core::Vec4& Color) noexcept {'''))
W="engine/world/"
s=open(W+"include/plana/world/Components.h",encoding="utf8").read()
for n in("PointLightComponent","RectLightComponent","SpotLightComponent"):
    i=s.index("struct "+n+" {"); j=s.index("    [[nodiscard]] static",i)
    s=s[:j].rstrip("\n")+"\n    EntityRef SourceMesh{};\n\n"+s[j:]
open(W+"include/plana/world/Components.h","w",encoding="utf8",newline="\n").write(s)
s=open(W+"src/Components.cpp",encoding="utf8").read()
for n in("PointLightComponent","RectLightComponent","SpotLightComponent"):
    i=s.index("const core::TypeDescriptor& "+n+"::"); j=s.index("            .Build();",i)
    s=s[:j]+f'''            .Field("SourceMesh", &{n}::SourceMesh)
            .Describe(
                "Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the "
                "color, and the light is counted once"
            )
'''+s[j:]
open(W+"src/Components.cpp","w",encoding="utf8",newline="\n").write(s)
X="engine/render_extract/"
ed(X+"include/plana/render_extract/RenderExtract.h",("    std::unordered_set<std::string> ReportedUnskinnedModels;\n","    std::unordered_set<std::string> ReportedUnskinnedModels;\n    std::unordered_set<u64> ReportedLightSources;\n    std::unordered_map<std::string, asset::MeshLease> LightSourceMeshes;\n"))
ed(X+"src/RenderExtract.cpp",("    std::unordered_set<std::string>& ReportedUnskinnedModels;\n};\n",'''    std::unordered_set<std::string>& ReportedUnskinnedModels;
    std::unordered_set<u64>& ReportedLightSources;
    std::unordered_map<std::string, asset::MeshLease>& LightSourceMeshes;
    // This frame's source meshes and what their materials' nits are multiplied by.
    std::unordered_map<u64, core::Vec3> LightSourceEmissionScales;
};
'''),
("        .ReportedUnskinnedModels = Extractor.ReportedUnskinnedModels,\n","        .ReportedUnskinnedModels = Extractor.ReportedUnskinnedModels,\n        .ReportedLightSources = Extractor.ReportedLightSources,\n        .LightSourceMeshes = Extractor.LightSourceMeshes,\n"),
("void ExtractLights(RenderExtractContext& Context, f32 Exposure) {",'''[[nodiscard]] core::Result<core::Vec3> ReadSourceMeshEmission(
    RenderExtractContext& Context,
    world::EntityId Source,
    f32& OutScale
) {
    const auto Refuse = [](const char* Reason) { return core::Fail(core::ErrorCode::InvalidData, Reason); };
    const auto* Mesh = Context.ActiveWorld.TryGet<world::MeshComponent>(Source);
    const auto* Transform = Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(Source);
    if (Mesh == nullptr || Transform == nullptr) {
        return Refuse("the source has no Mesh");
    }
    if (FindMaterialOverride(Context.ActiveWorld, Source).MaterialAssetPath.IsSet()) {
        return Refuse("the source replaces its material, so its cooked emission is not what it shows");
    }
    const core::Vec3 Scale = glm::abs(Transform->Scale);
    OutScale = Scale.x;
    if (std::max({Scale.x, Scale.y, Scale.z}) > std::min({Scale.x, Scale.y, Scale.z}) * 1.001f) {
        return Refuse("the source is scaled differently along its axes");
    }
    const std::string& Path = Mesh->MeshAssetPath.GetPath();
    asset::MeshLease& Lease = Context.LightSourceMeshes[Path];
    if (!Lease.IsValid()) {
        Lease = Context.WaitForAssets ? Context.Assets.LoadMeshSync(Path) : Context.Assets.LoadMeshAsync(Path);
    }
    if (Context.Assets.GetMeshState(Lease.Get()) == asset::AssetLoadState::Loading) {
        return core::Vec3{0.0f};
    }
    const asset::MeshAssetPtr Loaded = Context.Assets.GetMesh(Lease.Get());
    if (Loaded == nullptr || Loaded->EmissionNitsM2 == core::Vec3{0.0f}) {
        return Refuse("the source mesh does not glow, or was cooked before meshes stored their emission");
    }
    return Loaded->EmissionNitsM2;
}

// Ties a light to the mesh it shines from: scales the mesh's emission to the light's lumens and returns the color of
// that emission at luminance 1. None while the mesh is loading, without a source, or after an error in the scene.
[[nodiscard]] std::optional<core::Vec3> LinkSourceMesh(
    RenderExtractContext& Context,
    world::EntityId Light,
    const world::EntityRef& SourceMesh,
    const core::Vec3& Color,
    f32 IntensityLm
) {
    if (!SourceMesh.IsSet()) {
        return std::nullopt;
    }
    const world::EntityId Source = Context.ActiveWorld.Resolve(SourceMesh);
    f32 Scale = 1.0f;
    core::Result<core::Vec3> Emission = ReadSourceMeshEmission(Context, Source, Scale);
    if (Emission && Context.LightSourceEmissionScales.contains(Source.Pack64())) {
        Emission = core::Fail(core::ErrorCode::InvalidData, "another light already has this source");
    }
    if (!Emission) {
        if (Context.ReportedLightSources.insert(Light.Pack64()).second) {
            const auto* Name = Context.ActiveWorld.TryGet<world::NameComponent>(Light);
            PLANA_LOG_ERROR(
                "Light '{}' ignores its source_mesh: {}",
                (Name != nullptr) ? Name->Name : std::string{},
                Emission.error().Message
            );
        }
        return std::nullopt;
    }
    const f32 LuminanceM2 = glm::dot(*Emission, core::Vec3{0.2126f, 0.7152f, 0.0722f});
    if (!(LuminanceM2 > 0.0f)) {
        return std::nullopt;
    }
    Context.LightSourceEmissionScales.emplace(
        Source.Pack64(),
        Color * world::light_units::NitsFromLumens(IntensityLm, LuminanceM2 * Scale * Scale)
    );
    return *Emission / LuminanceM2;
}

void ExtractLights(RenderExtractContext& Context, f32 Exposure) {'''),
("            Object.CastShadows = Mesh.CastShadows;\n            Object.ShadingOverride","            Object.CastShadows = Mesh.CastShadows;\n            if (const auto Found = Context.LightSourceEmissionScales.find(Object.EntityId);\n                Found != Context.LightSourceEmissionScales.end()) {\n                Object.LightSourceEmissionScale = Found->second;\n            }\n            Object.ShadingOverride"))
s=open(X+"src/RenderExtract.cpp",encoding="utf8").read()
i=s.index("void ExtractLights("); e=s.index("    Scene.DecalSettings.MaxDecals",i); b=s[i:e]
assert b.count("            Scene.LocalLights.push_back(\n")==3
b=b.replace("            Scene.LocalLights.push_back(\n","            const std::optional<core::Vec3> SourceColor =\n                LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, Light.IntensityLm);\n            Scene.LocalLights.push_back(\n").replace(".Color = Light.Color,",".Color = Light.Color * SourceColor.value_or(core::Vec3{1.0f}),\n                    .HasSourceMesh = SourceColor.has_value(),")
s=s[:i]+b+s[e:]; open(X+"src/RenderExtract.cpp","w",encoding="utf8",newline="\n").write(s)
