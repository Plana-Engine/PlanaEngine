#include "plana/particles/ParticleEffectPatch.h"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "ParticleSections.h"
#include "plana/core/EngineAssets.h"
#include "plana/core/EnumNames.h"
#include "plana/particles/ParticleEffect.h"

namespace plana::particles {

namespace {

using core::Json;

struct ModuleList {
    std::string_view Key;
    ParticleSectionKind Kind;
};

constexpr std::array ModuleLists{
    ModuleList{.Key = "Init", .Kind = ParticleSectionKind::Init},
    ModuleList{.Key = "Update", .Kind = ParticleSectionKind::Update},
};

// In the patch of a new emitter: the name of the one it starts as a copy of.
constexpr std::string_view CopyOfKey = "CopyOf";

// What a section holds when it is added: its required values, and those its example sets apart from the defaults.
[[nodiscard]] Json StartingValues(ParticleSectionKind Kind, std::string_view Name) {
    const ParticleSection* const Section = FindParticleSection(Kind, Name);
    Json Values = Json::MakeObject();
    if (Section == nullptr) {
        return Values;
    }
    const ParticleEmitterDescription Defaults{};
    for (const core::FieldDescriptor& Field : Section->Fields.Fields) {
        Json Example = Section->ReadField(Field, Section->Example);
        if (core::HasFieldFlag(Field.Flags, core::FieldFlags::Required) ||
            !(Example == Section->ReadField(Field, Defaults))) {
            Values[Field.Name] = std::move(Example);
        }
    }
    return Values;
}

[[nodiscard]] usize FindNamed(const Json& List, std::string_view Key, std::string_view Name) {
    const std::span<const Json> Elements = List.Elements();
    const auto Found = std::ranges::find_if(Elements, [Key, Name](const Json& Element) {
        return Element.StringOr(Key) == Name;
    });
    return static_cast<usize>(Found - Elements.begin());
}

[[nodiscard]] core::Result<void> CheckObject(const Json& Patch, std::string_view What) {
    if (Patch.IsObject()) {
        return {};
    }
    return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be an object", What));
}

void PatchValues(Json& Target, const Json& Patch) {
    for (const auto& [Key, Value] : Patch.Members()) {
        if (Value.IsNull()) {
            Target.Erase(Key);
        } else {
            Target[Key] = Value;
        }
    }
}

[[nodiscard]] core::Result<void> PatchModules(Json& Emitter, const ModuleList& List, const Json& Patch) {
    if (core::Result<void> Object = CheckObject(Patch, std::format("'{}' (modules by type)", List.Key)); !Object) {
        return Object;
    }
    Json Modules = Emitter[List.Key].IsArray() ? Emitter[List.Key] : Json::MakeArray();
    for (const auto& [Type, Change] : Patch.Members()) {
        const usize Index = FindNamed(Modules, "Type", Type);
        const bool Exists = Index < Modules.Size();
        if (Change.IsNull()) {
            if (!Exists) {
                return core::Fail(core::ErrorCode::NotFound, std::format("no '{}' module in '{}'", Type, List.Key));
            }
            Modules.EraseElement(Index);
            continue;
        }
        if (core::Result<void> Object = CheckObject(Change, std::format("module '{}'", Type)); !Object) {
            return Object;
        }
        if (!Exists) {
            Json Added = StartingValues(List.Kind, Type);
            Added["Type"] = Type;
            Modules.PushBack(std::move(Added));
        }
        PatchValues(Modules[Index], Change);
    }
    if (Modules.IsEmpty()) {
        Emitter.Erase(List.Key);
    } else {
        Emitter[List.Key] = std::move(Modules);
    }
    return {};
}

// Takes away what the new renderer cannot have, so changing only the type is enough.
void SwitchRenderer(Json& Emitter, ParticleRendererType Renderer) {
    Json& Render = Emitter["Render"];
    Json Kept = StartingValues(ParticleSectionKind::Render, core::EnumName(Renderer));
    for (const auto& [Key, Value] : Render.Members()) {
        if (std::ranges::contains(ListRenderersWithKey(Key), Renderer)) {
            Kept[Key] = Value;
        }
    }
    Kept["Type"] = std::string(core::EnumName(Renderer));
    Render = std::move(Kept);
    for (const ModuleList& List : ModuleLists) {
        Json* const Modules = Emitter.Find(List.Key);
        for (usize Index = Modules != nullptr ? Modules->Size() : 0u; Index > 0u; --Index) {
            const ParticleSection* const Section =
                FindParticleSection(List.Kind, (*Modules)[Index - 1u].StringOr("Type"));
            if (Section != nullptr && !Section->AppliesTo(Renderer)) {
                Modules->EraseElement(Index - 1u);
            }
        }
    }
}

[[nodiscard]] core::Result<void> PatchRender(Json& Emitter, const Json& Patch) {
    if (core::Result<void> Object = CheckObject(Patch, "'Render'"); !Object) {
        return Object;
    }
    const std::string Type = Patch.StringOr("Type");
    const std::optional<ParticleRendererType> Renderer = core::EnumFromName<ParticleRendererType>(Type);
    if (Renderer.has_value() && Emitter["Render"].StringOr("Type") != Type) {
        SwitchRenderer(Emitter, *Renderer);
    }
    Json& Render = Emitter["Render"];
    for (const auto& [Key, Value] : Patch.Members()) {
        if (Value.IsObject() && FindParticleSection(ParticleSectionKind::RenderOption, Key) != nullptr) {
            if (!Render.Contains(Key)) {
                Render[Key] = StartingValues(ParticleSectionKind::RenderOption, Key);
            }
            PatchValues(Render[Key], Value);
        } else if (Value.IsNull()) {
            Render.Erase(Key);
        } else {
            Render[Key] = Value;
        }
    }
    return {};
}

[[nodiscard]] Json MakeEmitter(std::string_view Name, bool Glows) {
    Json Emitter{
        {"Name", Name},
        {"MaxParticles", 256},
        {"Spawn", Json{{"RatePerSec", 30.0}}},
        {"Init", Json::MakeArray()},
        {"Render", Json{{"Type", "Sprite"}, {"Texture", core::DefaultParticleTexture}}},
    };
    for (const std::string_view Type : {"Lifetime", "ConeVelocity", "Size"}) {
        Json Module = StartingValues(ParticleSectionKind::Init, Type);
        Module["Type"] = Type;
        Emitter["Init"].PushBack(std::move(Module));
    }
    if (Glows) {
        constexpr f64 SeenAtNightNits = 1000.0;
        Emitter["Render"]["EmissiveNits"] = SeenAtNightNits;
    }
    return Emitter;
}

[[nodiscard]] core::Result<void> PatchEmitter(Json& Emitter, const Json& Patch) {
    if (const Json* const Render = Patch.Find("Render"); Render != nullptr) {
        if (core::Result<void> Patched = PatchRender(Emitter, *Render); !Patched) {
            return Patched;
        }
    }
    for (const ModuleList& List : ModuleLists) {
        if (const Json* const Modules = Patch.Find(List.Key); Modules != nullptr) {
            if (core::Result<void> Patched = PatchModules(Emitter, List, *Modules); !Patched) {
                return Patched;
            }
        }
    }
    for (const auto& [Key, Value] : Patch.Members()) {
        if (Key == "Render" || Key == "Init" || Key == "Update" || Key == CopyOfKey) {
            continue;
        }
        if (Key == "Spawn" && Value.IsObject()) {
            PatchValues(Emitter["Spawn"], Value);
        } else if (Value.IsNull()) {
            Emitter.Erase(Key);
        } else {
            Emitter[Key] = Value;
        }
    }
    return {};
}

[[nodiscard]] core::Result<Json> StartEmitter(const Json& Root, std::string_view Name, const Json& Patch) {
    const std::string Copied = Patch.StringOr(CopyOfKey);
    if (Copied.empty()) {
        const core::Result<ParticleEffectDescription> Effect = ParseParticleEffect(Root, {});
        return MakeEmitter(Name, Effect && GivesLight(*Effect));
    }
    const Json& Emitters = Root["Emitters"];
    const usize Index = FindNamed(Emitters, "Name", Copied);
    if (Index == Emitters.Size()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no emitter '{}' to copy", Copied));
    }
    Json Copy = Emitters[Index];
    Copy["Name"] = Name;
    return Copy;
}

[[nodiscard]] core::Result<void> PatchEmitters(Json& Root, const Json& Patch) {
    if (core::Result<void> Object = CheckObject(Patch, "'Emitters' (emitters by name)"); !Object) {
        return Object;
    }
    Json& Emitters = Root["Emitters"];
    for (const auto& [Name, Change] : Patch.Members()) {
        const usize Index = FindNamed(Emitters, "Name", Name);
        const bool Exists = Index < Emitters.Size();
        if (Change.IsNull()) {
            if (!Exists) {
                return core::Fail(core::ErrorCode::NotFound, std::format("no emitter '{}'", Name));
            }
            Emitters.EraseElement(Index);
            continue;
        }
        if (core::Result<void> Object = CheckObject(Change, std::format("emitter '{}'", Name)); !Object) {
            return Object;
        }
        if (!Exists) {
            core::Result<Json> Started = StartEmitter(Root, Name, Change);
            if (!Started) {
                return core::Fail(std::move(Started).error());
            }
            Emitters.PushBack(*std::move(Started));
        }
        if (core::Result<void> Patched = PatchEmitter(Emitters[Index], Change); !Patched) {
            return core::Fail(std::move(Patched).error().WithContext(std::format("emitter '{}'", Name)));
        }
    }
    return {};
}

// An emitter's name or a module's type; empty for anything else in a list, such as a curve's key.
[[nodiscard]] std::string NameInList(const Json& Element) {
    return Element.StringOr("Name", Element.StringOr("Type"));
}

[[nodiscard]] bool IsNamedList(const Json& List) {
    return List.IsNull() || (List.IsArray() && std::ranges::none_of(List.Elements(), [](const Json& Element) {
                                 return NameInList(Element).empty();
                             }));
}

[[nodiscard]] Json FindInList(const Json& List, std::string_view Name) {
    for (const Json& Element : List.Elements()) {
        if (NameInList(Element) == Name) {
            return Element;
        }
    }
    return {};
}

[[nodiscard]] Json DescribeSection(const ParticleSection& Section) {
    Json Described = Section.Fields.BuildJsonSchema();
    const ParticleEmitterDescription Defaults{};
    for (const core::FieldDescriptor& Field : Section.Fields.Fields) {
        Described["properties"][Field.Name]["default"] = Section.ReadField(Field, Defaults);
    }
    Json Renderers = Json::MakeArray();
    for (const ParticleRendererType Renderer : Section.Renderers) {
        Renderers.PushBack(std::string(core::EnumName(Renderer)));
    }
    Described["Renderers"] = std::move(Renderers);
    Described["StartsWith"] = StartingValues(Section.Kind, Section.Name);
    return Described;
}

}  // namespace

Json ToKeyedParticleEffect(const Json& Root) {
    Json Keyed = Root;
    Keyed.Erase("SchemaVersion");
    Json Emitters = Json::MakeObject();
    Json Names = Json::MakeArray();
    for (const Json& Emitter : Root["Emitters"].Elements()) {
        const std::string Name = Emitter.StringOr("Name");
        Json Entry = Emitter;
        Entry.Erase("Name");
        for (const ModuleList& List : ModuleLists) {
            Json Modules = Json::MakeObject();
            for (const Json& Module : Emitter[List.Key].Elements()) {
                Json& Values = Modules[Module.StringOr("Type")];
                Values = Module;
                Values.Erase("Type");
            }
            if (!Modules.IsEmpty()) {
                Entry[List.Key] = std::move(Modules);
            }
        }
        Emitters[Name] = std::move(Entry);
        Names.PushBack(Name);
    }
    Keyed["Emitters"] = std::move(Emitters);
    Keyed["EmitterOrder"] = std::move(Names);
    return Keyed;
}

core::Result<Json> PatchParticleEffect(const Json& Root, const Json& Patch) {
    if (core::Result<void> Object = CheckObject(Patch, "the patch"); !Object) {
        return core::Fail(std::move(Object).error());
    }
    Json Patched = Root;
    for (const auto& [Key, Value] : Patch.Members()) {
        if (Key == "Emitters") {
            if (core::Result<void> Applied = PatchEmitters(Patched, Value); !Applied) {
                return core::Fail(std::move(Applied).error());
            }
        } else if (Value.IsNull()) {
            Patched.Erase(Key);
        } else {
            Patched[Key] = Value;
        }
    }
    return Patched;
}

Json RevertParticleEffectEdit(const Json& Before, const Json& After, const Json& Now) {
    if (After == Now) {
        return Before;
    }
    if (Before == After) {
        return Now;
    }
    if (Before.IsObject() && After.IsObject() && Now.IsObject()) {
        Json Reverted = Json::MakeObject();
        for (const Json* const Side : {&Before, &Now}) {
            for (const auto& [Key, Value] : Side->Members()) {
                Json Kept = RevertParticleEffectEdit(Before[Key], After[Key], Now[Key]);
                if (!Kept.IsNull()) {
                    Reverted[Key] = std::move(Kept);
                }
            }
        }
        return Reverted;
    }
    if (IsNamedList(Before) && IsNamedList(After) && IsNamedList(Now)) {
        Json Reverted = Json::MakeArray();
        for (const Json* const Side : {&Before, &Now}) {
            for (const Json& Element : Side->Elements()) {
                const std::string Name = NameInList(Element);
                if (!FindInList(Reverted, Name).IsNull()) {
                    continue;
                }
                Json Kept =
                    RevertParticleEffectEdit(FindInList(Before, Name), FindInList(After, Name), FindInList(Now, Name));
                if (!Kept.IsNull()) {
                    Reverted.PushBack(std::move(Kept));
                }
            }
        }
        return Reverted.IsEmpty() ? Json() : Reverted;
    }
    return Before;
}

Json BuildParticleEffectSchema() {
    Json Schema = Json::MakeObject();
    for (const ParticleSection& Section : ListParticleSections()) {
        switch (Section.Kind) {
            case ParticleSectionKind::Emitter:
                Schema["Emitter"] = DescribeSection(Section);
                break;
            case ParticleSectionKind::Spawn:
                Schema["Spawn"] = DescribeSection(Section);
                break;
            case ParticleSectionKind::Init:
                Schema["Init"][Section.Name] = DescribeSection(Section);
                break;
            case ParticleSectionKind::Update:
                Schema["Update"][Section.Name] = DescribeSection(Section);
                break;
            case ParticleSectionKind::Render:
                Schema["Render"][Section.Name] = DescribeSection(Section);
                break;
            case ParticleSectionKind::RenderOption:
                Schema["RenderOptions"][Section.Name] = DescribeSection(Section);
                break;
        }
    }
    return Schema;
}

}  // namespace plana::particles
