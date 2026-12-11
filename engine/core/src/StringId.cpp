#include "plana/core/StringId.h"

#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

#include "plana/core/Assert.h"

namespace plana::core {

namespace {

// The text of every recorded id. Entries are never removed, so a view of one stays valid for the whole process.
struct StringIdTextTable {
    std::shared_mutex Mutex;
    std::unordered_map<u64, std::string> Texts;
};

StringIdTextTable& GetTextTable() noexcept {
    // Built on first use: `_id` literals record their text during static initialization, in any order.
    static StringIdTextTable Table;
    return Table;
}

}  // namespace

StringId StringId::FromText(std::string_view Text) noexcept {
    if (Text.empty()) {
        return StringId{};
    }
    const u64 Hash = HashString64(Text);
    PLANA_VERIFY(Hash != 0, "StringId: '{}' hashes to the empty id", Text);
    StringIdTextTable& Table = GetTextTable();
    {
        const std::shared_lock Lock{Table.Mutex};
        if (const auto Found = Table.Texts.find(Hash); Found != Table.Texts.end()) {
            PLANA_VERIFY(
                Found->second == Text,
                "StringId: '{}' and '{}' have the same hash; rename one",
                Found->second,
                Text
            );
            return StringId{Hash};
        }
    }
    const std::unique_lock Lock{Table.Mutex};
    const auto [Entry, Inserted] = Table.Texts.try_emplace(Hash, Text);
    PLANA_VERIFY(
        Inserted || Entry->second == Text,
        "StringId: '{}' and '{}' have the same hash; rename one",
        Entry->second,
        Text
    );
    return StringId{Hash};
}

std::string_view StringId::GetText() const noexcept {
    if (IsEmpty()) {
        return {};
    }
    StringIdTextTable& Table = GetTextTable();
    const std::shared_lock Lock{Table.Mutex};
    const auto Found = Table.Texts.find(Value);
    return Found == Table.Texts.end() ? std::string_view{} : std::string_view{Found->second};
}

}  // namespace plana::core
