#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"

namespace plana::platform {

// Content files of one JSON format by logical path (`game://particles/muzzle_flash.particle.json`), parsed once and
// shared read-only. Files load on first use from the virtual file system; a file that fails to load is remembered with
// its error (and retried only when reloaded). FormatTraits declares the format:
//
//   struct ParticleEffectFormat {
//       using Document = ParticleEffectDescription;
//       static constexpr std::string_view Name = "Particle effect";   // for messages
//       static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
//       static void Inspect(const Document& Loaded, core::Json& Out);  // adds keys to the file's inspect entry
//   };
template <typename FormatTraits>
class JsonFileLibrary {
public:
    using Document = typename FormatTraits::Document;

    void SetFileSystem(const VirtualFileSystem* InFiles) noexcept {
        Files = InFiles;
    }

    // The document at Path, loading it on first use. Null when the file is missing or invalid (logged once).
    [[nodiscard]] std::shared_ptr<const Document> Get(std::string_view Path) {
        if (const auto Found = Entries.find(Path); Found != Entries.end()) {
            return Found->second.Loaded;
        }
        Entry& Added = Entries[std::string(Path)];
        std::string Text;
        if (Files == nullptr || !Files->ReadText(Path, Text)) {
            Added.Error = "file not found";
            PLANA_LOG_WARN(Platform, "{} '{}' not found", FormatTraits::Name, Path);
            return nullptr;
        }
        NewlyReadPaths.emplace_back(Path);
        const std::optional<core::Json> Root = core::Json::Parse(Text);
        if (!Root.has_value()) {
            Added.Error = "malformed JSON";
            PLANA_LOG_WARN(Platform, "{} '{}' is not valid JSON", FormatTraits::Name, Path);
            return nullptr;
        }
        core::Result<Document> Parsed = FormatTraits::Parse(*Root, Path);
        if (!Parsed) {
            Added.Error = Parsed.error().Message;
            PLANA_LOG_WARN(Platform, "{} '{}' is invalid: {}", FormatTraits::Name, Path, Added.Error);
            return nullptr;
        }
        Added.Loaded = std::make_shared<const Document>(std::move(*Parsed));
        return Added.Loaded;
    }

    // Replaces (or adds) the document at Path from parsed JSON: hot reload and tests. On failure the previous document
    // stays.
    [[nodiscard]] core::Result<void> FromJson(std::string_view Path, const core::Json& Root) {
        core::Result<Document> Parsed = FormatTraits::Parse(Root, Path);
        if (!Parsed) {
            if (const auto Found = Entries.find(Path); Found != Entries.end()) {
                Found->second.Error = Parsed.error().Message;
            }
            return core::Fail(std::move(Parsed).error());
        }
        Entry& Target = Entries[std::string(Path)];
        Target.Loaded = std::make_shared<const Document>(std::move(*Parsed));
        Target.Error.clear();
        return {};
    }

    [[nodiscard]] bool Contains(std::string_view Path) const {
        return Entries.contains(Path);
    }

    // Paths read from files since the last call (the runtime watches them for hot reload).
    [[nodiscard]] std::vector<std::string> TakeNewlyReadPaths() {
        return std::exchange(NewlyReadPaths, {});
    }

    void Clear() {
        Entries.clear();
        NewlyReadPaths.clear();
    }

    [[nodiscard]] core::Json Inspect() const {
        core::Json List = core::Json::MakeArray();
        for (const auto& [Path, Found] : Entries) {
            core::Json EntryJson = {{"path", Path}, {"loaded", Found.Loaded != nullptr}};
            if (!Found.Error.empty()) {
                EntryJson["error"] = Found.Error;
            }
            if (Found.Loaded != nullptr) {
                FormatTraits::Inspect(*Found.Loaded, EntryJson);
            }
            List.PushBack(std::move(EntryJson));
        }
        return List;
    }

private:
    struct Entry {
        std::shared_ptr<const Document> Loaded;
        std::string Error;
    };
    std::map<std::string, Entry, std::less<>> Entries;
    std::vector<std::string> NewlyReadPaths;
    const VirtualFileSystem* Files = nullptr;
};

}  // namespace plana::platform
