#pragma once

#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Entity.h"

namespace plana::ui {

struct UiShapedGlyph {
    u32 Byte = 0;
    u32 FontIndex = 0;
    u32 GlyphIndex = 0;
    f32 AdvanceEm = 0.0f;
    core::Vec2 OffsetEm{0.0f, 0.0f};
    bool WordBreakBefore = false;
    bool CharacterBreakBefore = false;
    bool Space = false;
    bool ClusterStart = false;
};

struct UiShapedText {
    std::vector<UiShapedGlyph> Glyphs;
    std::vector<u32> ParagraphStarts;
    f32 AscenderEm = 0.8f;
    f32 DescenderEm = 0.2f;
};

struct UiTextLine {
    u32 First = 0;
    u32 End = 0;
    f32 WidthEm = 0.0f;
    // The text goes on after a line end, not where this line was wrapped.
    bool EndsParagraph = false;
};

[[nodiscard]] std::vector<UiTextLine> BreakTextLines(const UiShapedText& Text, f32 MaxWidthEm, UiLineBreak Mode);

struct UiAtlasGlyph {
    core::Vec2 UvMin{0.0f, 0.0f};
    core::Vec2 UvMax{0.0f, 0.0f};
    core::Vec2 OffsetEm{0.0f, 0.0f};
    core::Vec2 SizeEm{0.0f, 0.0f};
    bool Empty = true;
};

class UiTextService {
public:
    static constexpr std::string_view ServiceName = "UiText";
    static constexpr bool OutsideSimulation = true;

    UiTextService(UiFileReader ReadFile, u32 AtlasSizePixels);
    ~UiTextService();

    UiTextService(const UiTextService&) = delete;
    UiTextService& operator=(const UiTextService&) = delete;

    // What the size of a text depends on.
    struct MeasureKey {
        u64 ShapeRevision = 0;
        f32 EmPixels = 0.0f;
        f32 OutlinePixels = 0.0f;
        f32 LineHeightPixels = 0.0f;
        UiLineBreak LineBreak = UiLineBreak::WordOrCharacter;

        bool operator==(const MeasureKey&) const = default;
    };

    // What the glyph quads of a text depend on.
    struct PlacementKey {
        MeasureKey Measure;
        u64 AtlasGeneration = 0;
        f32 WidthPixels = 0.0f;
        UiJustifyText Justify = UiJustifyText::Left;

        bool operator==(const PlacementKey&) const = default;
    };

    struct Entry {
        std::string String;
        std::string Font;
        UiShapedText Shaped;
        u64 ShapeRevision = 0;
        MeasureKey LastMeasure;
        std::optional<PlacementKey> LastPlacement;
        u64 SeenFrame = 0;
    };

    [[nodiscard]] Entry& Shape(world::EntityId Entity, std::string_view String, std::string_view Font, u64 Frame);
    [[nodiscard]] Entry* Find(world::EntityId Entity) noexcept;
    void Prune(u64 Frame);

    [[nodiscard]] const UiAtlasGlyph* FindOrAddGlyph(u32 FontIndex, u32 GlyphIndex, u32 BakeEmPixels);
    void ClearAtlas();
    [[nodiscard]] u64 GetAtlasGeneration() const noexcept;
    [[nodiscard]] UiGlyphAtlasInfo GetAtlas() const noexcept;
    [[nodiscard]] u32 GetAtlasTexture() const noexcept;
    void SetAtlasTexture(u32 BindlessTextureIndex) noexcept;

    [[nodiscard]] bool MarkReported(std::string_view Scope, core::StringId Name);

    [[nodiscard]] usize GetFontCount() const noexcept;
    [[nodiscard]] usize GetAtlasGlyphCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

// The names of the {arguments} a string has.
[[nodiscard]] std::set<std::string_view> FindTextArgs(std::string_view Pattern);

[[nodiscard]] std::string LocalizedText(
    core::StringId Key,
    const UiTextArgs& Args,
    const UiStringTable& Table,
    const UiLocale& Locale,
    UiTextService& Service
);

[[nodiscard]] core::Result<void> AddTextSystems(UiScheduler& Systems);

}  // namespace plana::ui
