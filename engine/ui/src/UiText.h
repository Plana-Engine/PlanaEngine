#pragma once

#include <memory>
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

// Text shaping (HarfBuzz), glyph signed distance fields (FreeType) and line breaking. Only UiText.cpp includes the
// FreeType and HarfBuzz headers.

namespace plana::ui {

// One shaped glyph, in ems (one em = the font size).
struct UiShapedGlyph {
    // Index into UiTextService's fonts.
    u32 FontIndex = 0;
    u32 GlyphIndex = 0;
    f32 AdvanceEm = 0.0f;
    core::Vec2 OffsetEm{0.0f, 0.0f};
    // A line may break before this glyph under UiLineBreak::WordOrCharacter (after a space, or between Hangul or CJK
    // characters) and under UiLineBreak::AnyCharacter (the first glyph of a character).
    bool WordBreakBefore = false;
    bool CharacterBreakBefore = false;
    // Whitespace: takes no width at the end of a line.
    bool Space = false;
};

// A string shaped at one em, split into paragraphs at its line breaks.
struct UiShapedText {
    std::vector<UiShapedGlyph> Glyphs;
    // The first glyph of each paragraph (an empty paragraph starts where the next does).
    std::vector<u32> ParagraphStarts;
    // Of the first font: the baseline's distance below the line top and above the line bottom.
    f32 AscenderEm = 0.8f;
    f32 DescenderEm = 0.2f;
};

// One line: glyphs [First, End) and the width of all but its trailing spaces.
struct UiTextLine {
    u32 First = 0;
    u32 End = 0;
    f32 WidthEm = 0.0f;
};

// Greedy line breaking of Text into lines no wider than MaxWidthEm (a line holds at least one character).
[[nodiscard]] std::vector<UiTextLine> BreakTextLines(const UiShapedText& Text, f32 MaxWidthEm, UiLineBreak Mode);

// Where a glyph's signed distance field sits in the atlas, and its box around the pen on the baseline (+Y down).
struct UiAtlasGlyph {
    core::Vec2 UvMin{0.0f, 0.0f};
    core::Vec2 UvMax{0.0f, 0.0f};
    core::Vec2 OffsetEm{0.0f, 0.0f};
    core::Vec2 SizeEm{0.0f, 0.0f};
    // No outline (a space): nothing to draw.
    bool Empty = true;
};

// Fonts, shaped strings and the glyph atlas: a cache only (AGENTS.md rule `ecs-state-placement`). Losing it costs
// shaping and rasterizing again, never a different layout. ui.layout shapes each Text's string here; ui.text_layout
// places glyphs and adds their fields to the atlas.
class UiTextService {
public:
    static constexpr std::string_view ServiceName = "UiText";

    // The font every Text falls back to for glyphs its own font lacks.
    static constexpr std::string_view DefaultFont = "engine://fonts/pretendard/Pretendard-Regular.otf";

    UiTextService(UiFileReader ReadFile, u32 AtlasSizePixels);
    ~UiTextService();

    UiTextService(const UiTextService&) = delete;
    UiTextService& operator=(const UiTextService&) = delete;

    // A Text's cached shaping and what its Yoga measure function needs.
    struct Entry {
        std::string String;
        std::string Font;
        UiShapedText Shaped;
        // Grows each time String or Font is shaped again.
        u64 ShapeRevision = 0;
        f32 EmPixels = 0.0f;
        f32 LineHeightPixels = 0.0f;
        UiLineBreak LineBreak = UiLineBreak::WordOrCharacter;
        // The ShapeRevision Yoga last measured.
        u64 MeasuredShapeRevision = 0;
        // What ui.text_layout last laid out, to skip unchanged texts.
        u64 PlacedShapeRevision = 0;
        u64 PlacedAtlasGeneration = 0;
        f32 PlacedWidthPixels = -1.0f;
        f32 PlacedEmPixels = 0.0f;
        f32 PlacedLineHeightPixels = 0.0f;
        UiJustifyText PlacedJustify = UiJustifyText::Left;
        UiLineBreak PlacedLineBreak = UiLineBreak::WordOrCharacter;
        u64 SeenFrame = 0;
    };

    // The entry of Entity with String shaped in Font (shaped again only when either changed).
    [[nodiscard]] Entry& Shape(world::EntityId Entity, std::string_view String, std::string_view Font, u64 Frame);
    [[nodiscard]] Entry* Find(world::EntityId Entity) noexcept;
    // Drops the entries of texts Frame did not see.
    void Prune(u64 Frame);

    // The atlas glyph of a shaped glyph, rasterized on first use; nullptr when the atlas is full.
    [[nodiscard]] const UiAtlasGlyph* FindOrAddGlyph(u32 FontIndex, u32 GlyphIndex);
    // Empties the atlas; every placed text must be placed again (GetAtlasGeneration changes).
    void ClearAtlas();
    [[nodiscard]] u64 GetAtlasGeneration() const noexcept;
    [[nodiscard]] UiGlyphAtlasInfo GetAtlas() const noexcept;
    [[nodiscard]] u32 GetAtlasTexture() const noexcept;
    void SetAtlasTexture(u32 BindlessTextureIndex) noexcept;

    // True the first time Name is reported in Scope (a language for a missing key, "text style" for a missing style),
    // so each is logged once.
    [[nodiscard]] bool ReportOnce(std::string_view Scope, core::StringId Name);

    [[nodiscard]] usize GetFontCount() const noexcept;
    [[nodiscard]] usize GetAtlasGlyphCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

[[nodiscard]] core::Result<void> AddTextSystems(UiScheduler& Systems);

}  // namespace plana::ui
