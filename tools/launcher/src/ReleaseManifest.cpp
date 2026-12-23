#include "plana/launcher/ReleaseManifest.h"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::launcher {

namespace {

constexpr i32 SchemaVersion = 1;

// The launcher writes and deletes files by these names, so a manifest may not name anything outside the folder they
// are joined to.
bool IsPathInsideFolder(std::string_view Path) {
    if (Path.empty() || Path.find_first_of(":\\") != std::string_view::npos) {
        return false;
    }
    while (true) {
        const usize End = Path.find('/');
        const std::string_view Part = Path.substr(0, End);
        if (Part.empty() || Part == "." || Part == "..") {
            return false;
        }
        if (End == std::string_view::npos) {
            return true;
        }
        Path.remove_prefix(End + 1);
    }
}

void ReadInsidePath(core::JsonObjectReader& Reader, std::string_view Key, std::string& OutPath) {
    Reader.ReadRequired(Key, OutPath);
    if (!Reader.HasError() && !IsPathInsideFolder(OutPath)) {
        Reader.Fail(Key, std::format("'{}' is not a path inside its folder", OutPath));
    }
}

void ReadAsset(core::JsonObjectReader& Reader, ReleaseAsset& Out) {
    ReadInsidePath(Reader, "release_tag", Out.ReleaseTag);
    ReadInsidePath(Reader, "file_name", Out.FileName);
    Reader.ReadRequired("size", Out.Size);
    Reader.ReadRequired("sha256", Out.Sha256);
}

core::Json WriteAsset(const ReleaseAsset& Asset) {
    core::Json Out = core::Json::MakeObject();
    Out["release_tag"] = Asset.ReleaseTag;
    Out["file_name"] = Asset.FileName;
    Out["size"] = Asset.Size;
    Out["sha256"] = Asset.Sha256;
    return Out;
}

}  // namespace

core::Result<ReleaseManifest> ParseReleaseManifest(std::string_view Text) {
    std::string ParseError;
    const std::optional<core::Json> Root = core::Json::Parse(Text, &ParseError);
    if (!Root.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("the release manifest is not JSON: {}", ParseError)
        );
    }
    // An older launcher must be able to read a newer manifest: that is how it finds its own update.
    core::JsonObjectReader Reader(*Root, "manifest", core::JsonObjectReader::UnknownKeys::Allow);
    i32 Schema = 0;
    Reader.ReadRequired("schema_version", Schema);
    if (!Reader.HasError() && Schema != SchemaVersion) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("the release manifest has schema_version {}, this launcher reads {}", Schema, SchemaVersion)
        );
    }
    ReleaseManifest Manifest;
    Reader.ReadRequired("version", Manifest.Version);
    Reader.ReadRequired("release_date", Manifest.ReleaseDate);
    Reader.Read("title", Manifest.Title);
    Reader.Read("notes", Manifest.Notes);
    Reader.ReadObject("launcher", [&Manifest](core::JsonObjectReader& Item) {
        ReadAsset(Item, Manifest.Launcher);
    });
    Reader.ReadArray("products", Manifest.Products, [](core::JsonObjectReader& Item, ReleaseProduct& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("display_name", Out.DisplayName);
        Item.Read("description", Out.Description);
        ReadInsidePath(Item, "executable", Out.Executable);
        Item.ReadRequired("default_scene", Out.DefaultScene);
        Item.ReadRequired("is_game", Out.IsGame);
    });
    Reader.ReadArray("packs", Manifest.Packs, [](core::JsonObjectReader& Item, ReleasePack& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadObject("archive", [&Out](core::JsonObjectReader& Archive) {
            ReadAsset(Archive, Out.Archive);
        });
        Item.ReadArray("files", Out.Files, [](core::JsonObjectReader& FileItem, ReleaseFile& File) {
            ReadInsidePath(FileItem, "path", File.Path);
            FileItem.ReadRequired("size", File.Size);
            FileItem.ReadRequired("sha256", File.Sha256);
        });
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Manifest;
}

std::string WriteReleaseManifest(const ReleaseManifest& Manifest) {
    core::Json Root = core::Json::MakeObject();
    Root["schema_version"] = SchemaVersion;
    Root["version"] = Manifest.Version;
    Root["release_date"] = Manifest.ReleaseDate;
    Root["title"] = Manifest.Title;
    Root["notes"] = core::Json(Manifest.Notes);
    Root["launcher"] = WriteAsset(Manifest.Launcher);
    core::Json Products = core::Json::MakeArray();
    for (const ReleaseProduct& Product : Manifest.Products) {
        core::Json Item = core::Json::MakeObject();
        Item["name"] = Product.Name;
        Item["display_name"] = Product.DisplayName;
        Item["description"] = Product.Description;
        Item["executable"] = Product.Executable;
        Item["default_scene"] = Product.DefaultScene;
        Item["is_game"] = Product.IsGame;
        Products.PushBack(std::move(Item));
    }
    Root["products"] = std::move(Products);
    core::Json Packs = core::Json::MakeArray();
    for (const ReleasePack& Pack : Manifest.Packs) {
        core::Json Files = core::Json::MakeArray();
        for (const ReleaseFile& File : Pack.Files) {
            core::Json Item = core::Json::MakeObject();
            Item["path"] = File.Path;
            Item["size"] = File.Size;
            Item["sha256"] = File.Sha256;
            Files.PushBack(std::move(Item));
        }
        core::Json Item = core::Json::MakeObject();
        Item["name"] = Pack.Name;
        Item["archive"] = WriteAsset(Pack.Archive);
        Item["files"] = std::move(Files);
        Packs.PushBack(std::move(Item));
    }
    Root["packs"] = std::move(Packs);
    return core::ToCanonicalJsonText(Root);
}

const ReleasePack* FindPack(const ReleaseManifest& Manifest, std::string_view Name) {
    const auto Found = std::ranges::find(Manifest.Packs, Name, &ReleasePack::Name);
    return Found == Manifest.Packs.end() ? nullptr : &*Found;
}

}  // namespace plana::launcher
