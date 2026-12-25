#include "PrefabVariant.h"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include "ChangedFields.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/PathText.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr std::string_view BasePrefabKey = "base_prefab";
constexpr std::string_view RemovedEntitiesKey = "removed_entities";
constexpr std::string_view RemovedComponentsKey = "removed_components";

struct VariantEntity {
    std::string Uuid;
    std::string Name;
    core::Json Components = core::Json::MakeObject();
    std::vector<std::string> RemovedComponents;
};

struct VariantFile {
    i32 SchemaVersion = 0;
    core::PrefabPath Base;
    std::string SceneName;
    std::string RequiredGameModule;
    std::vector<VariantEntity> Entities;
    std::vector<std::string> RemovedEntities;
};

[[nodiscard]] core::Result<VariantFile> ReadVariantFile(const core::Json& FileJson) {
    VariantFile File;
    core::JsonObjectReader Root(FileJson, "prefab");
    Root.ReadRequired("schema_version", File.SchemaVersion);
    Root.ReadRequired(BasePrefabKey, File.Base);
    Root.Read("scene_name", File.SceneName);
    Root.Read("required_game_module", File.RequiredGameModule);
    Root.ReadRequiredArray("entities", File.Entities, [](core::JsonObjectReader& Entry, VariantEntity& Out) {
        Entry.Read("uuid", Out.Uuid);
        Entry.Read("name", Out.Name);
        Entry.Read("components", Out.Components);
        Entry.Read(RemovedComponentsKey, Out.RemovedComponents);
        if (!Entry.HasError() && !Out.Components.IsObject()) {
            Entry.Fail("components", "must be an object");
        }
        if (!Entry.HasError() && Out.Uuid.empty() && Out.Name.empty()) {
            Entry.Fail("name", "is missing: an entry names the entity of the base prefab that it changes");
        }
    });
    Root.Read(RemovedEntitiesKey, File.RemovedEntities);
    if (core::Result<void> Read = Root.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return File;
}

[[nodiscard]] core::Uuid UuidOf(const core::Json& Entry) {
    return core::Uuid::Parse(Entry.StringOr("uuid")).value_or(core::Uuid{});
}

[[nodiscard]] core::Uuid ParentOf(const core::Json& Entry) {
    const core::Json* const Components = Entry.Find("components");
    const core::Json* const ChildOf = Components != nullptr ? Components->Find("ChildOf") : nullptr;
    return ChildOf != nullptr ? core::Uuid::Parse(ChildOf->StringOr("parent")).value_or(core::Uuid{}) : core::Uuid{};
}

// The entities of a whole prefab, found by uuid or by a name that only one of them has.
class EntityLookup {
public:
    explicit EntityLookup(const core::Json& Entities) {
        for (const core::Json& Entry : Entities.Elements()) {
            const core::Uuid Id = UuidOf(Entry);
            ById.emplace(Id, &Entry);
            const std::string Name = Entry.StringOr("name");
            const auto [Named, Added] = ByName.emplace(Name, Id);
            if (!Added) {
                Named->second.reset();
            }
            Names += std::format("{}'{}'", Names.empty() ? "" : ", ", Name);
        }
    }

    [[nodiscard]] const core::Json* Find(const core::Uuid& Id) const {
        const auto Found = ById.find(Id);
        return Found != ById.end() ? Found->second : nullptr;
    }
    [[nodiscard]] std::optional<core::Uuid> FindByName(std::string_view Name) const {
        const auto Found = ByName.find(Name);
        return Found != ByName.end() ? Found->second : std::nullopt;
    }
    [[nodiscard]] std::optional<core::Uuid> FindByNameOrUuid(std::string_view Text) const {
        const std::optional<core::Uuid> Id = core::Uuid::Parse(Text);
        return Id.has_value() && ById.contains(*Id) ? Id : FindByName(Text);
    }
    [[nodiscard]] bool HasName(std::string_view Name) const {
        return ByName.contains(Name);
    }
    [[nodiscard]] const std::string& ListNames() const noexcept {
        return Names;
    }

private:
    std::map<core::Uuid, const core::Json*> ById;
    std::map<std::string, std::optional<core::Uuid>, std::less<>> ByName;
    std::string Names;
};

[[nodiscard]] core::Json* FindEntry(core::Json& Entities, const core::Uuid& Id) {
    for (core::Json& Entry : Entities.Elements()) {
        if (UuidOf(Entry) == Id) {
            return &Entry;
        }
    }
    return nullptr;
}

// A field is replaced as a whole, also a list or an object, as entity_patch does.
[[nodiscard]] core::Result<void> ChangeEntity(core::Json& Entry, const VariantEntity& Change) {
    if (!Change.Name.empty()) {
        Entry["name"] = Change.Name;
    }
    core::Json& Components = Entry["components"];
    if (!Components.IsObject()) {
        Components = core::Json::MakeObject();
    }
    for (const std::string& Removed : Change.RemovedComponents) {
        if (!Components.Contains(Removed)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "entity '{}': {} lists {}, which the base prefab's entity does not have",
                    Entry.StringOr("name"),
                    RemovedComponentsKey,
                    Removed
                )
            );
        }
        Components.Erase(Removed);
    }
    for (const auto& [ComponentName, Fields] : Change.Components.Members()) {
        core::Json* const Stored = Components.Find(ComponentName);
        if (Stored == nullptr || !Stored->IsObject() || !Fields.IsObject()) {
            Components[ComponentName] = Fields;
            continue;
        }
        for (const auto& [FieldKey, Value] : Fields.Members()) {
            (*Stored)[FieldKey] = Value;
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> AddEntity(
    core::Json& Entities,
    const VariantEntity& Added,
    const EntityLookup& Base,
    const core::PrefabPath& BasePath
) {
    if (!Added.Components.Contains("ChildOf") || !Added.RemovedComponents.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "entity '{}' matches no single entity of the base prefab '{}' (it has {}); to change one, use its "
                "name, or its uuid when names repeat; a new part needs a ChildOf parent",
                Added.Name.empty() ? Added.Uuid : Added.Name,
                BasePath.GetPath(),
                Base.ListNames()
            )
        );
    }
    core::Json Entry{{"name", Added.Name}, {"components", Added.Components}};
    if (!Added.Uuid.empty()) {
        Entry["uuid"] = Added.Uuid;
    }
    Entities.PushBack(std::move(Entry));
    return {};
}

[[nodiscard]] core::Result<std::set<core::Uuid>> FindRemovedEntities(
    const VariantFile& Variant,
    const EntityLookup& Base
) {
    std::set<core::Uuid> Removed;
    for (const std::string& Text : Variant.RemovedEntities) {
        const std::optional<core::Uuid> Id = Base.FindByNameOrUuid(Text);
        if (!Id.has_value()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} lists '{}', which is no single entity of the base prefab '{}' (it has {})",
                    RemovedEntitiesKey,
                    Text,
                    Variant.Base.GetPath(),
                    Base.ListNames()
                )
            );
        }
        if (!ParentOf(*Base.Find(*Id)).IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{} lists '{}', the root of the base prefab, which stays", RemovedEntitiesKey, Text)
            );
        }
        Removed.insert(*Id);
    }
    return Removed;
}

[[nodiscard]] core::Result<core::Json> ApplyVariant(
    const World& ComponentSource,
    const core::Json& Base,
    const VariantFile& Variant
) {
    const core::Json& BaseEntities = *Base.Find("entities");
    const EntityLookup BaseLookup(BaseEntities);
    core::Json Whole{{"schema_version", Variant.SchemaVersion}, {"entities", BaseEntities}};
    if (!Variant.SceneName.empty()) {
        Whole["scene_name"] = Variant.SceneName;
    }
    if (const std::string Module =
            Variant.RequiredGameModule.empty() ? Base.StringOr("required_game_module") : Variant.RequiredGameModule;
        !Module.empty()) {
        Whole["required_game_module"] = Module;
    }

    std::set<core::Uuid> Changed;
    for (const VariantEntity& Entity : Variant.Entities) {
        const std::optional<core::Uuid> Id =
            Entity.Uuid.empty() ? BaseLookup.FindByName(Entity.Name) : core::Uuid::Parse(Entity.Uuid);
        core::Json* const Entry = Id.has_value() ? FindEntry(Whole["entities"], *Id) : nullptr;
        if (Entry != nullptr && !Changed.insert(UuidOf(*Entry)).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("two entries change the entity '{}'; put them in one", Entry->StringOr("name"))
            );
        }
        core::Result<void> Applied = Entry != nullptr ? ChangeEntity(*Entry, Entity)
                                                      : AddEntity(Whole["entities"], Entity, BaseLookup, Variant.Base);
        if (!Applied) {
            return core::Fail(std::move(Applied).error());
        }
    }
    if (core::Result<void> Resolved = SceneSerializer::ResolveFileNames(ComponentSource, Whole); !Resolved) {
        return core::Fail(std::move(Resolved).error());
    }
    core::Result<std::set<core::Uuid>> Removed = FindRemovedEntities(Variant, BaseLookup);
    if (!Removed) {
        return core::Fail(std::move(Removed).error());
    }
    EraseEntities(Whole, *std::move(Removed));
    return Whole;
}

[[nodiscard]] core::Result<WholePrefab> FillIn(
    const World& ComponentSource,
    const PrefabFileReader& ReadFile,
    const core::Json& FileJson,
    std::vector<core::PrefabPath> Variants
) {
    if (!IsPrefabVariantFile(FileJson)) {
        core::Json Document = FileJson;
        if (core::Result<void> Resolved = SceneSerializer::ResolveFileNames(ComponentSource, Document); !Resolved) {
            return core::Fail(std::move(Resolved).error());
        }
        return WholePrefab{.Document = std::move(Document), .Bases = {}};
    }
    const core::Result<VariantFile> Variant = ReadVariantFile(FileJson);
    if (!Variant) {
        return core::Fail(Variant.error());
    }
    const core::PrefabPath& BasePath = Variant->Base;
    if (std::ranges::contains(Variants, BasePath)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} '{}' leads back to the prefab itself", BasePrefabKey, BasePath.GetPath())
        );
    }
    const std::string Context = std::format("{} '{}'", BasePrefabKey, BasePath.GetPath());
    const core::Result<core::Json> BaseFile = ReadFile(BasePath);
    if (!BaseFile) {
        return core::Fail(core::ErrorCode::InvalidData, BaseFile.error().WithContext(Context).Message);
    }
    Variants.push_back(BasePath);
    core::Result<WholePrefab> Base = FillIn(ComponentSource, ReadFile, *BaseFile, std::move(Variants));
    if (!Base) {
        return core::Fail(std::move(Base).error().WithContext(Context));
    }
    // Alone the base must read too: a mistake in it is reported as the base's, not as the variant's.
    if (const auto Checked = CheckWholePrefab(ComponentSource, BasePath, *Base); !Checked) {
        return core::Fail(Checked.error().WithContext(Context));
    }
    core::Result<core::Json> Document = ApplyVariant(ComponentSource, Base->Document, *Variant);
    if (!Document) {
        return core::Fail(std::move(Document).error());
    }
    WholePrefab Whole{.Document = *std::move(Document), .Bases = {BasePath}};
    Whole.Bases.insert(Whole.Bases.end(), Base->Bases.begin(), Base->Bases.end());
    return Whole;
}

// What a variant file writes: only what differs from the base, entities by name where the name is enough.
class VariantWriter {
public:
    VariantWriter(const World& InComponentSource, const core::Json& InBase, const core::Json& InWhole)
        : ComponentSource(InComponentSource)
        , BaseEntities(*InBase.Find("entities"))
        , WholeEntities(*InWhole.Find("entities"))
        , Base(BaseEntities)
        , Whole(WholeEntities) {}

    [[nodiscard]] core::Json WriteEntities() const {
        core::Json Entries = core::Json::MakeArray();
        for (const core::Json& Entry : WholeEntities.Elements()) {
            const core::Json* const BaseEntry = Base.Find(UuidOf(Entry));
            core::Json Written = BaseEntry != nullptr ? WriteChange(*BaseEntry, Entry) : WriteAdded(Entry);
            if (Written.IsEmpty()) {
                continue;
            }
            if (core::Json* const Components = Written.Find("components")) {
                NameLinks(*Components);
            }
            Entries.PushBack(std::move(Written));
        }
        return Entries;
    }

    [[nodiscard]] core::Json WriteRemovedEntities() const {
        core::Json Removed = core::Json::MakeArray();
        for (const core::Json& Entry : BaseEntities.Elements()) {
            const core::Uuid Id = UuidOf(Entry);
            const core::Uuid Parent = ParentOf(Entry);
            const bool GoesWithParent = Parent.IsValid() && Whole.Find(Parent) == nullptr;
            if (Whole.Find(Id) == nullptr && !GoesWithParent) {
                const std::string Name = Entry.StringOr("name");
                Removed.PushBack(Base.FindByName(Name) == Id && !Name.empty() ? Name : Id.ToString());
            }
        }
        return Removed;
    }

private:
    [[nodiscard]] core::Json WriteChange(const core::Json& BaseEntry, const core::Json& Entry) const {
        const core::Json None = core::Json::MakeObject();
        const core::Json* const OldFound = BaseEntry.Find("components");
        const core::Json* const NewFound = Entry.Find("components");
        const core::Json& Old = OldFound != nullptr ? *OldFound : None;
        const core::Json& New = NewFound != nullptr ? *NewFound : None;
        core::Json Changed = core::Json::MakeObject();
        for (const auto& [ComponentName, Fields] : New.Members()) {
            const core::Json* const OldFields = Old.Find(ComponentName);
            core::Json Differing =
                OldFields != nullptr ? FindChangedFields(ComponentSource, ComponentName, *OldFields, Fields) : Fields;
            if (OldFields == nullptr || !Differing.IsEmpty()) {
                Changed[ComponentName] = std::move(Differing);
            }
        }
        core::Json Removed = core::Json::MakeArray();
        for (const auto& [ComponentName, Fields] : Old.Members()) {
            if (!New.Contains(ComponentName)) {
                Removed.PushBack(ComponentName);
            }
        }
        const std::string BaseName = BaseEntry.StringOr("name");
        const std::string Name = Entry.StringOr("name");
        if (Changed.IsEmpty() && Removed.IsEmpty() && Name == BaseName) {
            return core::Json::MakeObject();
        }
        core::Json Written{{"name", Name}};
        if (Name != BaseName || Name.empty() || !Base.FindByName(Name).has_value()) {
            Written["uuid"] = Entry.StringOr("uuid");
        }
        if (!Changed.IsEmpty()) {
            Written["components"] = std::move(Changed);
        }
        if (!Removed.IsEmpty()) {
            Written[RemovedComponentsKey] = std::move(Removed);
        }
        return Written;
    }

    [[nodiscard]] core::Json WriteAdded(const core::Json& Entry) const {
        core::Json Written = Entry;
        const std::string Name = Entry.StringOr("name");
        const bool NameIsEnough =
            IsUniqueName(Name) && !Base.HasName(Name) && UuidOf(Entry) == core::Uuid::FromName(Name);
        if (NameIsEnough) {
            Written.Erase("uuid");
        }
        return Written;
    }

    // Links are read before the removed entities go, so their names count too.
    [[nodiscard]] bool IsUniqueName(const std::string& Name) const {
        const std::optional<core::Uuid> Id = Whole.FindByName(Name);
        if (!Id.has_value() || Name.empty() || core::Uuid::Parse(Name).has_value()) {
            return false;
        }
        return std::ranges::none_of(BaseEntities.Elements(), [&](const core::Json& Entry) {
            const core::Uuid BaseId = UuidOf(Entry);
            return BaseId != *Id && Entry.StringOr("name") == Name && Whole.Find(BaseId) == nullptr;
        });
    }

    void NameLinks(core::Json& Components) const {
        ForEachEntityLink(ComponentSource, Components, [&](std::string_view, std::string_view, core::Json& Slot) {
            const std::string* const Text = Slot.AsString();
            const std::optional<core::Uuid> Id = Text != nullptr ? core::Uuid::Parse(*Text) : std::nullopt;
            const core::Json* const Linked = Id.has_value() ? Whole.Find(*Id) : nullptr;
            if (Linked != nullptr && IsUniqueName(Linked->StringOr("name"))) {
                Slot = Linked->StringOr("name");
            }
        });
    }

    const World& ComponentSource;
    const core::Json& BaseEntities;
    const core::Json& WholeEntities;
    EntityLookup Base;
    EntityLookup Whole;
};

}  // namespace

PrefabFileReader MakePrefabFileReader(const platform::VirtualFileSystem& Files) {
    return [&Files](const core::PrefabPath& Path) {
        return Files.ReadJson(Path.GetPath());
    };
}

core::Result<WholePrefab> FillInBasePrefab(
    const World& ComponentSource,
    const PrefabFileReader& ReadFile,
    const core::PrefabPath& Path,
    const core::Json& FileJson
) {
    return FillIn(ComponentSource, ReadFile, FileJson, {Path});
}

void EraseEntities(core::Json& Document, std::set<core::Uuid> Erased) {
    core::Json* const Entities = Document.Find("entities");
    if (Entities == nullptr || Erased.empty()) {
        return;
    }
    bool FoundMore = true;
    while (FoundMore) {
        FoundMore = false;
        for (const core::Json& Entry : std::as_const(*Entities).Elements()) {
            const core::Uuid Parent = ParentOf(Entry);
            FoundMore |= Parent.IsValid() && Erased.contains(Parent) && Erased.insert(UuidOf(Entry)).second;
        }
    }
    core::Json Kept = core::Json::MakeArray();
    for (core::Json& Entry : Entities->Elements()) {
        if (!Erased.contains(UuidOf(Entry))) {
            Kept.PushBack(std::move(Entry));
        }
    }
    *Entities = std::move(Kept);
}

core::Result<PrefabTemplate> ReadTemplate(
    const World& ComponentSource,
    const PrefabFileReader& ReadFile,
    const core::PrefabPath& Path,
    const core::Json& FileJson
) {
    core::Result<WholePrefab> Whole = FillInBasePrefab(ComponentSource, ReadFile, Path, FileJson);
    if (!Whole) {
        return core::Fail(std::move(Whole).error());
    }
    return CheckWholePrefab(ComponentSource, Path, *std::move(Whole));
}

std::vector<core::PrefabPath> ListBasePrefabs(const platform::VirtualFileSystem& Files, const core::PrefabPath& Path) {
    std::vector<core::PrefabPath> Bases;
    core::PrefabPath Next = Path;
    while (true) {
        const core::Result<core::Json> File = Files.ReadJson(Next.GetPath());
        if (!File || !IsPrefabVariantFile(*File)) {
            return Bases;
        }
        Next = core::PrefabPath(core::PathText{File->StringOr(BasePrefabKey)});
        if (Next == Path || std::ranges::contains(Bases, Next)) {
            return Bases;
        }
        Bases.push_back(Next);
    }
}

core::Result<core::Json> ReadWholePrefabJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Path,
    const core::Json& FileJson
) {
    core::Result<WholePrefab> Whole = FillInBasePrefab(ComponentSource, MakePrefabFileReader(Files), Path, FileJson);
    if (!Whole) {
        return core::Fail(std::move(Whole).error());
    }
    return std::move(Whole->Document);
}

bool IsPrefabVariantFile(const core::Json& FileJson) {
    return FileJson.IsObject() && FileJson.Contains(BasePrefabKey);
}

core::Json MakeEmptyPrefabVariant(const core::PrefabPath& Base) {
    return core::Json{
        {"schema_version", SceneSerializer::CurrentSchemaVersion},
        {BasePrefabKey, Base.GetPath()},
        {"entities", core::Json::MakeArray()},
    };
}

core::Result<core::Json> MakePrefabFileJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Original,
    core::Json Whole
) {
    const core::Result<core::Json> OriginalFile = Files.ReadJson(Original.GetPath());
    if (!OriginalFile) {
        return core::Fail(OriginalFile.error());
    }
    if (!IsPrefabVariantFile(*OriginalFile)) {
        SceneSerializer::ToFileForm(ComponentSource, Whole);
        return Whole;
    }
    const core::PrefabPath BasePath(core::PathText{OriginalFile->StringOr(BasePrefabKey)});
    const core::Result<core::Json> BaseFile = Files.ReadJson(BasePath.GetPath());
    if (!BaseFile) {
        return core::Fail(BaseFile.error().WithContext(BasePrefabKey));
    }
    core::Result<core::Json> Base = ReadWholePrefabJson(ComponentSource, Files, BasePath, *BaseFile);
    if (!Base) {
        return core::Fail(std::move(Base).error().WithContext(BasePrefabKey));
    }
    // With the defaults gone on both sides, a field missing on one side only is a difference.
    SceneSerializer::DropDefaultFields(ComponentSource, *Base);
    SceneSerializer::DropDefaultFields(ComponentSource, Whole);
    const VariantWriter Writer(ComponentSource, *Base, Whole);
    core::Json File = MakeEmptyPrefabVariant(BasePath);
    File["entities"] = Writer.WriteEntities();
    if (core::Json Removed = Writer.WriteRemovedEntities(); !Removed.IsEmpty()) {
        File[RemovedEntitiesKey] = std::move(Removed);
    }
    if (const std::string Name = Whole.StringOr("scene_name"); !Name.empty()) {
        File["scene_name"] = Name;
    }
    if (const std::string Module = Whole.StringOr("required_game_module");
        Module != Base->StringOr("required_game_module")) {
        File["required_game_module"] = Module;
    }
    return File;
}

core::Result<void> CheckPrefabVariants(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Base,
    const core::Json& NewBaseFile
) {
    const PrefabFileReader ReadNow = MakePrefabFileReader(Files);
    const PrefabFileReader ReadAfterSave = [&](const core::PrefabPath& Path) {
        return Path == Base ? core::Result<core::Json>(NewBaseFile) : ReadNow(Path);
    };
    for (const core::PrefabPath& Path : ListPrefabPaths(Files)) {
        const core::Result<core::Json> File = ReadNow(Path);
        if (!File || !IsPrefabVariantFile(*File) || Path == Base) {
            continue;
        }
        const core::Result<PrefabTemplate> Now = ReadTemplate(ComponentSource, ReadNow, Path, *File);
        if (!Now || !std::ranges::contains(Now->Bases, Base)) {
            continue;
        }
        const core::Result<PrefabTemplate> After = ReadTemplate(ComponentSource, ReadAfterSave, Path, *File);
        const core::Result<void> Fits = After
            ? CheckInstancesCanHold(ComponentSource, Path, After->Entities.front().Components)
            : core::Fail(After.error());
        if (!Fits) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "this change would break the variant '{}'; change that first: {}",
                    Path.GetPath(),
                    Fits.error().Message
                )
            );
        }
    }
    return {};
}

}  // namespace plana::world
