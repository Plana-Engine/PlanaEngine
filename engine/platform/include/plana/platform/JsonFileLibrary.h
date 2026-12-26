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

template <typename FormatTraits>
class JsonFileLibrary {
public:
    using Document = typename FormatTraits::Document;

    void SetFileSystem(const VirtualFileSystem* InFiles) noexcept {
        Files = InFiles;
    }

    [[nodiscard]] std::shared_ptr<const Document> Find(std::string_view Path) const {
        const auto Found = Entries.find(Path);
        return Found != Entries.end() ? Found->second.Loaded : nullptr;
    }

    // Reads and parses the file the first time a path is asked for.
    [[nodiscard]] std::shared_ptr<const Document> GetOrLoad(std::string_view Path) {
        if (const auto Found = Entries.find(Path); Found != Entries.end()) {
            return Found->second.Loaded;
        }
        Entry& Added = Entries[std::string(Path)];
        ReadEntry(Path, Added);
        return Added.Loaded;
    }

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
        Target.FileMissing = false;
        return {};
    }

    [[nodiscard]] bool Contains(std::string_view Path) const {
        return Entries.contains(Path);
    }

    // Reads the files that did not exist when they were asked for and exist now.
    void ReadAppearedFiles() {
        for (auto& [Path, Asked] : Entries) {
            if (Asked.FileMissing && Files->Exists(Path)) {
                ReadEntry(Path, Asked);
            }
        }
    }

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
            core::Json EntryJson = {{"Path", Path}, {"Loaded", Found.Loaded != nullptr}};
            if (!Found.Error.empty()) {
                EntryJson["Error"] = Found.Error;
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
        bool FileMissing = false;
    };

    void ReadEntry(std::string_view Path, Entry& Target) {
        Target = {};
        if (Files == nullptr) {
            Target.Error = "no file system";
            return;
        }
        const core::Result<core::Json> Root = Files->ReadJson(Path);
        Target.FileMissing = !Root && Root.error().Code == core::ErrorCode::NotFound;
        if (!Target.FileMissing) {
            NewlyReadPaths.emplace_back(Path);
        }
        if (!Root) {
            Target.Error = Root.error().Message;
            PLANA_LOG_IN_CATEGORY(Warn, Platform, "{}: {}", FormatTraits::Name, Target.Error);
            return;
        }
        core::Result<Document> Parsed = FormatTraits::Parse(*Root, Path);
        if (!Parsed) {
            Target.Error = Parsed.error().Message;
            PLANA_LOG_IN_CATEGORY(Warn, Platform, "{} '{}' is invalid: {}", FormatTraits::Name, Path, Target.Error);
            return;
        }
        Target.Loaded = std::make_shared<const Document>(std::move(*Parsed));
    }

    std::map<std::string, Entry, std::less<>> Entries;
    std::vector<std::string> NewlyReadPaths;
    const VirtualFileSystem* Files = nullptr;
};

}  // namespace plana::platform
