#include "plana/cooker/CookSidecar.h"

#include <utility>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Types.h"

namespace plana::cooker {

namespace {

// One cook.json material rule: matching keys, texture keys, and the look fields (applied per material).
void ReadCookSidecarRule(core::JsonObjectReader& Reader, CookSidecarMaterialRule& Rule) {
    Reader.Read("name", Rule.Name);
    Reader.Read("match", Rule.Match);
    if (Rule.Name.has_value() && Reader.Has("match")) {
        Reader.Fail("match", "cannot be used together with name");
    }
    Reader.Read("face_sdf", Rule.FaceSdf);
    Reader.Read("ramp", Rule.Ramp);
    Reader.Read("matcap", Rule.MatCap);
    Reader.Read("detail_normal", Rule.DetailNormal);
    for (const std::string& Key : Reader.Keys()) {
        if (asset::IsMaterialRuleField(Key)) {
            Reader.ReadRaw(Key, Rule.LookFields[Key]);
        }
    }
}

}  // namespace

core::Result<CookSidecar> ParseCookSidecar(std::string_view Text) {
    const std::optional<core::Json> Root = core::Json::Parse(Text);
    if (!Root.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, "not valid JSON");
    }
    core::JsonObjectReader Reader(*Root, "cook sidecar");
    CookSidecar Parsed;
    Reader.Read("outline_normals", Parsed.OutlineNormals);
    // Table sizes convert_pmx_to_gltf.py writes for people; the cooker reads the rig from the glTF itself.
    (void)Reader.Find("mmd");
    Reader.ReadArray(
        "materials",
        Parsed.Materials,
        [](core::JsonObjectReader& RuleReader, CookSidecarMaterialRule& Rule) {
            ReadCookSidecarRule(RuleReader, Rule);
        }
    );
    std::string Error;
    if (!Reader.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    asset::MaterialBinaryDescription Scratch{};
    for (usize Index = 0; Index < Parsed.Materials.size(); ++Index) {
        core::Result<asset::MaterialBinaryDescription> Checked = asset::ApplyMaterialRuleFields(
            Parsed.Materials[Index].LookFields,
            Scratch,
            Reader.ElementPath("materials", Index)
        );
        if (!Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    return Parsed;
}

}  // namespace plana::cooker
