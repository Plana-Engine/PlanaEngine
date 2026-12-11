// Text: string tables (ui.text_resolve), shaping and glyph signed distance fields (UiTextService), and glyph placement
// (ui.text_layout).

#include "UiText.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "UiWriteKey.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

// Glyph fields are rasterized at this em size, with this many pixels of distance on each side of the outline: enough
// to stay sharp from small HUD numbers to titles several times larger.
constexpr u32 BakeEmPixels = 48;
constexpr i32 SdfSpreadPixels = 8;
// Empty pixels between atlas glyphs, so linear filtering never reads a neighbor.
constexpr u32 AtlasPaddingPixels = 1;

// The code point of the UTF-8 sequence at Text[Offset], and its length in bytes (one for a malformed byte).
std::pair<u32, u32> DecodeUtf8(std::string_view Text, usize Offset) {
    const auto Lead = static_cast<u8>(Text[Offset]);
    if (Lead < 0x80u) {
        return {Lead, 1u};
    }
    u32 Length = 0;
    u32 CodePoint = 0;
    if ((Lead & 0xE0u) == 0xC0u) {
        Length = 2;
        CodePoint = Lead & 0x1Fu;
    } else if ((Lead & 0xF0u) == 0xE0u) {
        Length = 3;
        CodePoint = Lead & 0x0Fu;
    } else if ((Lead & 0xF8u) == 0xF0u) {
        Length = 4;
        CodePoint = Lead & 0x07u;
    } else {
        return {0xFFFDu, 1u};
    }
    if (Offset + Length > Text.size()) {
        return {0xFFFDu, 1u};
    }
    for (u32 Index = 1; Index < Length; ++Index) {
        const auto Next = static_cast<u8>(Text[Offset + Index]);
        if ((Next & 0xC0u) != 0x80u) {
            return {0xFFFDu, 1u};
        }
        CodePoint = (CodePoint << 6u) | (Next & 0x3Fu);
    }
    return {CodePoint, Length};
}

bool IsSpace(u32 CodePoint) {
    return CodePoint == 0x20u || CodePoint == 0x09u || CodePoint == 0x3000u;
}

// Hangul, kana and CJK ideographs: a line may break between any two of them.
bool BreaksBetweenCharacters(u32 CodePoint) {
    return (CodePoint >= 0x1100u && CodePoint <= 0x11FFu) || (CodePoint >= 0x3040u && CodePoint <= 0x30FFu) ||
        (CodePoint >= 0x3130u && CodePoint <= 0x318Fu) || (CodePoint >= 0x3400u && CodePoint <= 0x4DBFu) ||
        (CodePoint >= 0x4E00u && CodePoint <= 0x9FFFu) || (CodePoint >= 0xAC00u && CodePoint <= 0xD7A3u) ||
        (CodePoint >= 0xF900u && CodePoint <= 0xFAFFu);
}

// Punctuation that stays on the line of the character before it.
bool ClosesLine(u32 CodePoint) {
    switch (CodePoint) {
        case '.':
        case ',':
        case '!':
        case '?':
        case ':':
        case ';':
        case ')':
        case ']':
        case '}':
        case '%':
        case 0x2026u:  // …
        case 0x3001u:  // 、
        case 0x3002u:  // 。
        case 0xFF09u:  // ）
            return true;
        default:
            return false;
    }
}

struct LoadedFont {
    std::string Path;
    // The file, which FreeType and HarfBuzz read in place.
    std::vector<u8> Bytes;
    FT_Face Face = nullptr;
    hb_blob_t* Blob = nullptr;
    hb_face_t* HbFace = nullptr;
    hb_font_t* HbFont = nullptr;
    f32 UnitsPerEm = 1000.0f;
    f32 AscenderEm = 0.8f;
    f32 DescenderEm = 0.2f;
    // The file was missing or unreadable: it shapes nothing.
    bool Failed = false;
};

struct AtlasShelf {
    u32 Y = 0;
    u32 Height = 0;
    u32 NextX = 0;
};

}  // namespace

struct UiTextService::Impl {
    UiFileReader ReadFile;
    FT_Library Library = nullptr;
    std::vector<LoadedFont> Fonts;
    hb_buffer_t* Buffer = nullptr;
    std::unordered_map<u64, Entry> Entries;
    std::set<std::pair<std::string, core::StringId>, std::less<>> ReportedKeys;

    u32 AtlasSize = 0;
    std::vector<u8> AtlasPixels;
    std::vector<AtlasShelf> Shelves;
    std::unordered_map<u64, UiAtlasGlyph> AtlasGlyphs;
    u64 AtlasRevision = 1;
    u64 AtlasGeneration = 1;
    u32 AtlasTexture = core::UiNoTexture;

    // The index of Path in Fonts, loading it on first use.
    u32 FindOrLoadFont(std::string_view Path) {
        for (usize Index = 0; Index < Fonts.size(); ++Index) {
            if (Fonts[Index].Path == Path) {
                return static_cast<u32>(Index);
            }
        }
        LoadedFont& Font = Fonts.emplace_back();
        Font.Path = std::string(Path);
        Font.Failed = !LoadFont(Font);
        return static_cast<u32>(Fonts.size() - 1);
    }

    bool LoadFont(LoadedFont& Font) {
        if (!ReadFile || Library == nullptr) {
            return false;
        }
        core::Result<std::vector<u8>> Bytes = ReadFile(Font.Path);
        if (!Bytes) {
            PLANA_LOG_ERROR(Ui, "UI font '{}' did not load: {}", Font.Path, Bytes.error().Message);
            return false;
        }
        Font.Bytes = std::move(*Bytes);
        if (FT_New_Memory_Face(Library, Font.Bytes.data(), static_cast<FT_Long>(Font.Bytes.size()), 0, &Font.Face) !=
            0) {
            PLANA_LOG_ERROR(Ui, "UI font '{}' is not a font FreeType reads", Font.Path);
            Font.Face = nullptr;
            return false;
        }
        (void)FT_Set_Pixel_Sizes(Font.Face, 0, BakeEmPixels);
        Font.Blob = hb_blob_create(
            reinterpret_cast<const char*>(Font.Bytes.data()),
            static_cast<u32>(Font.Bytes.size()),
            HB_MEMORY_MODE_READONLY,
            nullptr,
            nullptr
        );
        Font.HbFace = hb_face_create(Font.Blob, 0);
        Font.HbFont = hb_font_create(Font.HbFace);
        const auto UnitsPerEm = static_cast<i32>(std::max(1u, hb_face_get_upem(Font.HbFace)));
        hb_font_set_scale(Font.HbFont, UnitsPerEm, UnitsPerEm);
        Font.UnitsPerEm = static_cast<f32>(UnitsPerEm);
        hb_font_extents_t Extents{};
        if (hb_font_get_h_extents(Font.HbFont, &Extents) != 0) {
            Font.AscenderEm = static_cast<f32>(Extents.ascender) / Font.UnitsPerEm;
            Font.DescenderEm = static_cast<f32>(-Extents.descender) / Font.UnitsPerEm;
        }
        return true;
    }

    static void FreeFont(LoadedFont& Font) {
        if (Font.HbFont != nullptr) {
            hb_font_destroy(Font.HbFont);
        }
        if (Font.HbFace != nullptr) {
            hb_face_destroy(Font.HbFace);
        }
        if (Font.Blob != nullptr) {
            hb_blob_destroy(Font.Blob);
        }
        if (Font.Face != nullptr) {
            FT_Done_Face(Font.Face);
        }
    }

    [[nodiscard]] bool Covers(u32 FontIndex, u32 CodePoint) const {
        const LoadedFont& Font = Fonts[FontIndex];
        hb_codepoint_t Glyph = 0;
        return !Font.Failed && hb_font_get_nominal_glyph(Font.HbFont, CodePoint, &Glyph) != 0;
    }

    // Shapes Paragraph (bytes [Begin, End) of String) font run by font: each character takes the first font of Chain
    // that has it; spaces and characters no font has stay in the run before them.
    void ShapeParagraph(
        std::string_view String,
        usize Begin,
        usize End,
        std::span<const u32> Chain,
        UiShapedText& Out
    ) {
        usize RunBegin = Begin;
        u32 RunFont = Chain.front();
        bool RunFontChosen = false;
        const auto Flush = [&](usize RunEnd) {
            if (RunEnd > RunBegin && !Fonts[RunFont].Failed) {
                ShapeRun(String, Begin, End, RunBegin, RunEnd, RunFont, Out);
            }
            RunBegin = RunEnd;
        };
        for (usize Offset = Begin; Offset < End;) {
            const auto [CodePoint, Length] = DecodeUtf8(String, Offset);
            if (!IsSpace(CodePoint)) {
                u32 Wanted = RunFont;
                for (const u32 Candidate : Chain) {
                    if (Covers(Candidate, CodePoint)) {
                        Wanted = Candidate;
                        break;
                    }
                }
                if (!RunFontChosen) {
                    RunFont = Wanted;
                    RunFontChosen = true;
                } else if (Wanted != RunFont) {
                    Flush(Offset);
                    RunFont = Wanted;
                }
            }
            Offset += Length;
        }
        Flush(End);
    }

    void ShapeRun(
        std::string_view String,
        usize ParagraphBegin,
        usize ParagraphEnd,
        usize RunBegin,
        usize RunEnd,
        u32 FontIndex,
        UiShapedText& Out
    ) {
        const LoadedFont& Font = Fonts[FontIndex];
        hb_buffer_clear_contents(Buffer);
        // The whole paragraph is context, so shaping at the run's edges sees its neighbors.
        hb_buffer_add_utf8(
            Buffer,
            String.data() + ParagraphBegin,
            static_cast<i32>(ParagraphEnd - ParagraphBegin),
            static_cast<u32>(RunBegin - ParagraphBegin),
            static_cast<i32>(RunEnd - RunBegin)
        );
        hb_buffer_set_direction(Buffer, HB_DIRECTION_LTR);
        hb_buffer_guess_segment_properties(Buffer);
        hb_shape(Font.HbFont, Buffer, nullptr, 0);
        u32 Count = 0;
        const hb_glyph_info_t* Infos = hb_buffer_get_glyph_infos(Buffer, &Count);
        const hb_glyph_position_t* Positions = hb_buffer_get_glyph_positions(Buffer, &Count);
        const f32 PerUnit = 1.0f / Font.UnitsPerEm;
        for (u32 Index = 0; Index < Count; ++Index) {
            const usize Cluster = ParagraphBegin + Infos[Index].cluster;
            const bool ClusterStart = Index == 0 || Infos[Index].cluster != Infos[Index - 1].cluster;
            const u32 CodePoint = DecodeUtf8(String, Cluster).first;
            UiShapedGlyph Glyph{
                .FontIndex = FontIndex,
                .GlyphIndex = Infos[Index].codepoint,
                .AdvanceEm = static_cast<f32>(Positions[Index].x_advance) * PerUnit,
                .OffsetEm =
                    core::Vec2{
                        static_cast<f32>(Positions[Index].x_offset) * PerUnit,
                        static_cast<f32>(-Positions[Index].y_offset) * PerUnit,
                    },
                .Space = IsSpace(CodePoint),
            };
            if (ClusterStart && Cluster > ParagraphBegin) {
                usize PreviousOffset = Cluster - 1;
                while (PreviousOffset > ParagraphBegin && (static_cast<u8>(String[PreviousOffset]) & 0xC0u) == 0x80u) {
                    --PreviousOffset;
                }
                const u32 Previous = DecodeUtf8(String, PreviousOffset).first;
                Glyph.CharacterBreakBefore = !Glyph.Space;
                Glyph.WordBreakBefore = !Glyph.Space && !ClosesLine(CodePoint) &&
                    (IsSpace(Previous) || BreaksBetweenCharacters(CodePoint) || BreaksBetweenCharacters(Previous));
            }
            Out.Glyphs.push_back(Glyph);
        }
    }

    void Reshape(Entry& Item) {
        Item.Shaped = UiShapedText{};
        const u32 Requested = FindOrLoadFont(Item.Font);
        const u32 Fallback = FindOrLoadFont(DefaultFont);
        std::vector<u32> Chain{Requested};
        if (Fallback != Requested) {
            Chain.push_back(Fallback);
        }
        const LoadedFont& First = Fonts[Fonts[Requested].Failed ? Fallback : Requested];
        Item.Shaped.AscenderEm = First.AscenderEm;
        Item.Shaped.DescenderEm = First.DescenderEm;
        const std::string_view String = Item.String;
        usize Begin = 0;
        while (true) {
            const usize End = std::min(String.find('\n', Begin), String.size());
            Item.Shaped.ParagraphStarts.push_back(static_cast<u32>(Item.Shaped.Glyphs.size()));
            // A "\r\n" line break ends the paragraph before its '\r'.
            const usize TextEnd = End > Begin && String[End - 1] == '\r' ? End - 1 : End;
            ShapeParagraph(String, Begin, TextEnd, Chain, Item.Shaped);
            if (End >= String.size()) {
                break;
            }
            Begin = End + 1;
        }
        ++Item.ShapeRevision;
    }

    // Space for a Width x Height image in the atlas, top-left corner; false when it is full.
    bool Allocate(u32 Width, u32 Height, u32& OutX, u32& OutY) {
        const u32 PaddedWidth = Width + AtlasPaddingPixels;
        const u32 PaddedHeight = Height + AtlasPaddingPixels;
        if (PaddedWidth > AtlasSize || PaddedHeight > AtlasSize) {
            return false;
        }
        for (AtlasShelf& Shelf : Shelves) {
            if (PaddedHeight <= Shelf.Height && Shelf.NextX + PaddedWidth <= AtlasSize) {
                OutX = Shelf.NextX;
                OutY = Shelf.Y;
                Shelf.NextX += PaddedWidth;
                return true;
            }
        }
        const u32 NextY = Shelves.empty() ? 0u : Shelves.back().Y + Shelves.back().Height;
        if (NextY + PaddedHeight > AtlasSize) {
            return false;
        }
        Shelves.push_back(AtlasShelf{.Y = NextY, .Height = PaddedHeight, .NextX = PaddedWidth});
        OutX = 0;
        OutY = NextY;
        return true;
    }

    // Rasterizes one glyph's field; false when the atlas has no room for it.
    bool Rasterize(u32 FontIndex, u32 GlyphIndex, UiAtlasGlyph& Out) {
        Out = UiAtlasGlyph{};
        const LoadedFont& Font = Fonts[FontIndex];
        if (Font.Failed || FT_Load_Glyph(Font.Face, GlyphIndex, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
            return true;
        }
        FT_GlyphSlot Slot = Font.Face->glyph;
        if (Slot->format != FT_GLYPH_FORMAT_OUTLINE || Slot->outline.n_points == 0 ||
            FT_Render_Glyph(Slot, FT_RENDER_MODE_SDF) != 0) {
            return true;
        }
        const FT_Bitmap& Bitmap = Slot->bitmap;
        if (Bitmap.width == 0 || Bitmap.rows == 0) {
            return true;
        }
        u32 X = 0;
        u32 Y = 0;
        if (!Allocate(Bitmap.width, Bitmap.rows, X, Y)) {
            return false;
        }
        for (u32 Row = 0; Row < Bitmap.rows; ++Row) {
            const u8* Source = Bitmap.buffer + static_cast<std::ptrdiff_t>(Row) * Bitmap.pitch;
            const usize Target = static_cast<usize>(Y + Row) * AtlasSize + X;
            std::copy_n(Source, Bitmap.width, AtlasPixels.begin() + static_cast<std::ptrdiff_t>(Target));
        }
        const f32 InverseSize = 1.0f / static_cast<f32>(AtlasSize);
        const f32 PerPixel = 1.0f / static_cast<f32>(BakeEmPixels);
        Out.UvMin = core::Vec2{static_cast<f32>(X), static_cast<f32>(Y)} * InverseSize;
        Out.UvMax = core::Vec2{static_cast<f32>(X + Bitmap.width), static_cast<f32>(Y + Bitmap.rows)} * InverseSize;
        Out.OffsetEm = core::Vec2{static_cast<f32>(Slot->bitmap_left), static_cast<f32>(-Slot->bitmap_top)} * PerPixel;
        Out.SizeEm = core::Vec2{static_cast<f32>(Bitmap.width), static_cast<f32>(Bitmap.rows)} * PerPixel;
        Out.Empty = false;
        ++AtlasRevision;
        return true;
    }
};

UiTextService::UiTextService(UiFileReader ReadFile, u32 AtlasSizePixels)
    : Self(std::make_unique<Impl>()) {
    Self->ReadFile = std::move(ReadFile);
    if (FT_Init_FreeType(&Self->Library) != 0) {
        PLANA_LOG_ERROR(Ui, "FreeType did not start: UI text draws nothing");
        Self->Library = nullptr;
    } else {
        FT_Int Spread = SdfSpreadPixels;
        (void)FT_Property_Set(Self->Library, "sdf", "spread", &Spread);
    }
    Self->Buffer = hb_buffer_create();
    Self->AtlasSize = std::max(AtlasSizePixels, 64u);
    Self->AtlasPixels.assign(static_cast<usize>(Self->AtlasSize) * Self->AtlasSize, u8{0});
}

UiTextService::~UiTextService() {
    for (LoadedFont& Font : Self->Fonts) {
        Impl::FreeFont(Font);
    }
    hb_buffer_destroy(Self->Buffer);
    if (Self->Library != nullptr) {
        FT_Done_FreeType(Self->Library);
    }
}

UiTextService::Entry& UiTextService::Shape(
    world::EntityId Entity,
    std::string_view String,
    std::string_view Font,
    u64 Frame
) {
    Entry& Item = Self->Entries[Entity.Pack64()];
    Item.SeenFrame = Frame;
    if (Item.ShapeRevision == 0 || Item.String != String || Item.Font != Font) {
        Item.String = std::string(String);
        Item.Font = std::string(Font);
        Self->Reshape(Item);
    }
    return Item;
}

UiTextService::Entry* UiTextService::Find(world::EntityId Entity) noexcept {
    const auto Found = Self->Entries.find(Entity.Pack64());
    return Found == Self->Entries.end() ? nullptr : &Found->second;
}

void UiTextService::Prune(u64 Frame) {
    std::erase_if(Self->Entries, [Frame](const auto& Item) {
        return Item.second.SeenFrame != Frame;
    });
}

const UiAtlasGlyph* UiTextService::FindOrAddGlyph(u32 FontIndex, u32 GlyphIndex) {
    const u64 Key = (static_cast<u64>(FontIndex) << 32u) | GlyphIndex;
    if (const auto Found = Self->AtlasGlyphs.find(Key); Found != Self->AtlasGlyphs.end()) {
        return &Found->second;
    }
    UiAtlasGlyph Glyph;
    if (!Self->Rasterize(FontIndex, GlyphIndex, Glyph)) {
        return nullptr;
    }
    return &Self->AtlasGlyphs.emplace(Key, Glyph).first->second;
}

void UiTextService::ClearAtlas() {
    std::ranges::fill(Self->AtlasPixels, u8{0});
    Self->Shelves.clear();
    Self->AtlasGlyphs.clear();
    ++Self->AtlasRevision;
    ++Self->AtlasGeneration;
}

u64 UiTextService::GetAtlasGeneration() const noexcept {
    return Self->AtlasGeneration;
}

UiGlyphAtlasInfo UiTextService::GetAtlas() const noexcept {
    return UiGlyphAtlasInfo{
        .WidthPixels = Self->AtlasSize,
        .HeightPixels = Self->AtlasSize,
        .Pixels = Self->AtlasPixels,
        .Revision = Self->AtlasRevision,
    };
}

u32 UiTextService::GetAtlasTexture() const noexcept {
    return Self->AtlasTexture;
}

void UiTextService::SetAtlasTexture(u32 BindlessTextureIndex) noexcept {
    Self->AtlasTexture = BindlessTextureIndex;
}

bool UiTextService::ReportOnce(std::string_view Language, core::StringId Key) {
    return Self->ReportedKeys.emplace(std::string(Language), Key).second;
}

usize UiTextService::GetFontCount() const noexcept {
    return Self->Fonts.size();
}

usize UiTextService::GetAtlasGlyphCount() const noexcept {
    return Self->AtlasGlyphs.size();
}

std::vector<UiTextLine> BreakTextLines(const UiShapedText& Text, f32 MaxWidthEm, UiLineBreak Mode) {
    std::vector<UiTextLine> Lines;
    const auto Glyphs = std::span(Text.Glyphs);
    const auto CanBreakBefore = [&](u32 Index) {
        switch (Mode) {
            case UiLineBreak::WordOrCharacter:
                return Glyphs[Index].WordBreakBefore;
            case UiLineBreak::AnyCharacter:
                return Glyphs[Index].CharacterBreakBefore;
            case UiLineBreak::NoWrap:
                return false;
        }
        return false;
    };
    // Width of [First, End) without its trailing spaces.
    const auto TrimmedWidth = [&](u32 First, u32 End) {
        f32 Width = 0.0f;
        f32 Trimmed = 0.0f;
        for (u32 Index = First; Index < End; ++Index) {
            Width += Glyphs[Index].AdvanceEm;
            if (!Glyphs[Index].Space) {
                Trimmed = Width;
            }
        }
        return Trimmed;
    };
    for (usize Paragraph = 0; Paragraph < Text.ParagraphStarts.size(); ++Paragraph) {
        const u32 Begin = Text.ParagraphStarts[Paragraph];
        const u32 End = Paragraph + 1 < Text.ParagraphStarts.size() ? Text.ParagraphStarts[Paragraph + 1]
                                                                    : static_cast<u32>(Glyphs.size());
        u32 LineStart = Begin;
        // The last place in this line a break may go (LineStart: none yet).
        u32 LastBreak = Begin;
        f32 Width = 0.0f;
        for (u32 Index = Begin; Index < End; ++Index) {
            if (Index > LineStart && CanBreakBefore(Index)) {
                LastBreak = Index;
            }
            Width += Glyphs[Index].AdvanceEm;
            if (Width <= MaxWidthEm || Glyphs[Index].Space || Index == LineStart) {
                continue;
            }
            // A character overflows: break at the last opportunity, or before it when a word fills the line (a
            // character never leaves the line it starts unless it was the first).
            u32 BreakAt = LastBreak > LineStart ? LastBreak : Index;
            if (Mode == UiLineBreak::NoWrap) {
                continue;
            }
            if (BreakAt == Index && !Glyphs[Index].CharacterBreakBefore) {
                // Inside a cluster: keep it whole.
                continue;
            }
            Lines.push_back(
                UiTextLine{.First = LineStart, .End = BreakAt, .WidthEm = TrimmedWidth(LineStart, BreakAt)}
            );
            LineStart = BreakAt;
            LastBreak = BreakAt;
            Width = 0.0f;
            for (u32 Rest = LineStart; Rest <= Index; ++Rest) {
                Width += Glyphs[Rest].AdvanceEm;
            }
        }
        Lines.push_back(UiTextLine{.First = LineStart, .End = End, .WidthEm = TrimmedWidth(LineStart, End)});
    }
    return Lines;
}

namespace {

using TextResolveWorld = world::SystemWorld<
    world::Reads<TextComponent, UiStringTable, UiLocale>,
    world::Writes<TextRuntimeComponent, UiTextService>>;

// Key's string in the shown language, else in the default language (a warning, once per language and key), else
// nullptr (an error, once per key: every key needs a string in the default language). Quiet before any language is set.
const std::string* FindKeyString(
    core::StringId Key,
    const UiStringTable& Table,
    const UiLocale& Locale,
    UiTextService& Service
) {
    if (const auto Found = Table.Strings.find(Key); Found != Table.Strings.end()) {
        return &Found->second;
    }
    if (const auto Found = Table.FallbackStrings.find(Key); Found != Table.FallbackStrings.end()) {
        if (Service.ReportOnce(Locale.Language, Key)) {
            PLANA_LOG_WARN(
                Ui,
                "Text key '{}' has no '{}' string; showing the default language's ('{}')",
                Key.GetText(),
                Locale.Language,
                Locale.DefaultLanguage
            );
        }
        return &Found->second;
    }
    if (!Locale.Language.empty() && Service.ReportOnce(Locale.DefaultLanguage, Key)) {
        PLANA_LOG_ERROR(
            Ui,
            "Text key '{}' has no string in the default language '{}'; add it to its loc table",
            Key.GetText(),
            Locale.DefaultLanguage
        );
    }
    return nullptr;
}

// Pattern with each "{name}" of Args replaced by its value.
void SubstituteArgs(std::string_view Pattern, const UiTextArgs& Args, std::string& Out) {
    usize Offset = 0;
    while (Offset < Pattern.size()) {
        const usize Open = Pattern.find('{', Offset);
        const usize Close = Open == std::string_view::npos ? Open : Pattern.find('}', Open);
        if (Close == std::string_view::npos) {
            Out.append(Pattern.substr(Offset));
            return;
        }
        Out.append(Pattern.substr(Offset, Open - Offset));
        const std::string_view Name = Pattern.substr(Open + 1, Close - Open - 1);
        if (const core::Json* Value = Args.Find(Name); Value != nullptr) {
            Out.append(UiTextArgs::FormatValue(*Value));
        } else {
            Out.append(Pattern.substr(Open, Close - Open + 1));
        }
        Offset = Close + 1;
    }
}

// Pseudo-localization: Text between [ ] and padded with '~' to 40% more characters than it had.
void PseudoLocalize(std::string& Text) {
    const auto Characters = static_cast<usize>(std::ranges::count_if(Text, [](char Byte) {
        return (static_cast<u8>(Byte) & 0xC0u) != 0x80u;
    }));
    const usize Target = (Characters * 14 + 9) / 10;
    const usize Padding = Target > Characters + 2 ? Target - Characters - 2 : 0;
    Text = std::format("[{}{}]", Text, std::string(Padding, '~'));
}

void TextResolveSystem(TextResolveWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_resolve");
    World.MatchRuntimeComponents<TextRuntimeComponent>();
    const UiStringTable& Table = World.GetResource<UiStringTable>();
    const UiLocale& Locale = World.GetResource<UiLocale>();
    UiTextService& Service = World.GetResource<UiTextService>();
    std::string Resolved;
    World.Each<TextComponent>([&](world::EntityId Entity, const TextComponent& Text) {
        auto* Runtime = World.TryGet<TextRuntimeComponent>(Entity);
        if (Runtime == nullptr) {
            return;
        }
        Resolved.clear();
        if (const std::string* Pattern = FindKeyString(Text.Key, Table, Locale, Service); Pattern != nullptr) {
            SubstituteArgs(*Pattern, Text.Args, Resolved);
        } else {
            Resolved = Text.Key.GetText();
        }
        if (Locale.PseudoLocalized) {
            PseudoLocalize(Resolved);
        }
        if (Runtime->String != Resolved) {
            Runtime->String = Resolved;
        }
    });
}

using TextLayoutWorld = world::SystemWorld<
    world::Reads<NodeRuntimeComponent, TextLayoutComponent>,
    world::Writes<TextRuntimeComponent, UiTextService>>;

// Lays the glyphs of one text out in Width display pixels. False when the atlas filled up: then it stops, or with
// SkipMissing leaves out the glyphs that did not fit.
bool PlaceGlyphs(
    UiTextService& Service,
    const UiTextService::Entry& Item,
    f32 WidthPixels,
    UiJustifyText Justify,
    bool SkipMissing,
    TextRuntimeComponent& Out
) {
    bool AllFit = true;
    Out.Glyphs.clear();
    const f32 Em = Item.EmPixels;
    // One pixel of slack: layout rounds the box the measured text asked for to whole pixels.
    const f32 MaxWidthEm = Em > 0.0f ? (WidthPixels + 1.0f) / Em : 0.0f;
    const std::vector<UiTextLine> Lines = BreakTextLines(Item.Shaped, MaxWidthEm, Item.LineBreak);
    const f32 LineHeight = Item.LineHeightPixels;
    // Half the space a line has beyond the font's own height goes above it (CSS half-leading).
    const f32 FirstBaseline =
        (LineHeight - (Item.Shaped.AscenderEm + Item.Shaped.DescenderEm) * Em) * 0.5f + Item.Shaped.AscenderEm * Em;
    f32 WidestPixels = 0.0f;
    for (usize LineIndex = 0; LineIndex < Lines.size(); ++LineIndex) {
        const UiTextLine& Line = Lines[LineIndex];
        const f32 LineWidth = Line.WidthEm * Em;
        WidestPixels = std::max(WidestPixels, LineWidth);
        f32 PenX = 0.0f;
        switch (Justify) {
            case UiJustifyText::Left:
                break;
            case UiJustifyText::Center:
                PenX = (WidthPixels - LineWidth) * 0.5f;
                break;
            case UiJustifyText::Right:
                PenX = WidthPixels - LineWidth;
                break;
        }
        const f32 Baseline = FirstBaseline + static_cast<f32>(LineIndex) * LineHeight;
        for (u32 Index = Line.First; Index < Line.End; ++Index) {
            const UiShapedGlyph& Glyph = Item.Shaped.Glyphs[Index];
            if (!Glyph.Space) {
                const UiAtlasGlyph* Atlas = Service.FindOrAddGlyph(Glyph.FontIndex, Glyph.GlyphIndex);
                if (Atlas == nullptr) {
                    AllFit = false;
                    if (!SkipMissing) {
                        return false;
                    }
                }
                if (Atlas != nullptr && !Atlas->Empty) {
                    const core::Vec2 Pen{PenX + Glyph.OffsetEm.x * Em, Baseline + Glyph.OffsetEm.y * Em};
                    Out.Glyphs.push_back(
                        core::UiQuad{
                            .Min = Pen + Atlas->OffsetEm * Em,
                            .Size = Atlas->SizeEm * Em,
                            .UvMin = Atlas->UvMin,
                            .UvMax = Atlas->UvMax,
                        }
                    );
                }
            }
            PenX += Glyph.AdvanceEm * Em;
        }
    }
    Out.SizePixels = core::Vec2{WidestPixels, static_cast<f32>(Lines.size()) * LineHeight};
    Out.LineCount = static_cast<u32>(Lines.size());
    return AllFit;
}

// Places every text whose string, size, box or atlas changed; when the atlas fills up, empties it and places them all
// again (once a frame: a frame whose texts alone overflow it leaves out the glyphs that do not fit).
void TextLayoutSystem(TextLayoutWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_layout");
    UiTextService& Service = World.GetResource<UiTextService>();
    for (u32 Attempt = 0; Attempt < 2; ++Attempt) {
        bool Full = false;
        World.Each<TextRuntimeComponent>([&](world::EntityId Entity, const TextRuntimeComponent&) {
            UiTextService::Entry* Item = Service.Find(Entity);
            const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
            auto* Runtime = World.TryGet<TextRuntimeComponent>(Entity);
            if (Item == nullptr || Placed == nullptr || Runtime == nullptr || (Full && Attempt == 0)) {
                return;
            }
            const auto* Layout = World.TryGet<TextLayoutComponent>(Entity);
            const UiJustifyText Justify = Layout != nullptr ? Layout->Justify : UiJustifyText::Left;
            const f32 Width = std::max(
                0.0f,
                Placed->SizePixels.x - Placed->BorderPixels.x - Placed->BorderPixels.z - Placed->PaddingPixels.x -
                    Placed->PaddingPixels.z
            );
            if (Item->PlacedShapeRevision == Item->ShapeRevision &&
                Item->PlacedAtlasGeneration == Service.GetAtlasGeneration() && Item->PlacedWidthPixels == Width &&
                Item->PlacedEmPixels == Item->EmPixels && Item->PlacedLineHeightPixels == Item->LineHeightPixels &&
                Item->PlacedJustify == Justify && Item->PlacedLineBreak == Item->LineBreak) {
                return;
            }
            const bool LastAttempt = Attempt == 1;
            if (!PlaceGlyphs(Service, *Item, Width, Justify, LastAttempt, *Runtime)) {
                Full = true;
                if (!LastAttempt) {
                    return;
                }
            }
            Item->PlacedShapeRevision = Item->ShapeRevision;
            Item->PlacedAtlasGeneration = Service.GetAtlasGeneration();
            Item->PlacedWidthPixels = Width;
            Item->PlacedEmPixels = Item->EmPixels;
            Item->PlacedLineHeightPixels = Item->LineHeightPixels;
            Item->PlacedJustify = Justify;
            Item->PlacedLineBreak = Item->LineBreak;
        });
        if (!Full) {
            return;
        }
        if (Attempt == 1) {
            PLANA_LOG_WARN(
                Ui,
                "UI glyph atlas too small for one frame's text: raise UiWorldConfig::GlyphAtlasSizePixels"
            );
            return;
        }
        Service.ClearAtlas();
    }
}

}  // namespace

core::Result<void> AddTextSystems(UiScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem<UiStage>(
                {.Name = "ui.text_resolve", .Stage = UiStage::Prepare},
                &TextResolveSystem,
                UiWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.text_layout", .Stage = UiStage::PostLayout}, &TextLayoutSystem, UiWrite)
    );
}

}  // namespace plana::ui
