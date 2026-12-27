#include "UiText.h"

#include <ft2build.h>

#include "UiSystems.h"
#include FT_FREETYPE_H
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "GlyphDistanceField.h"
#include "UiWriteKey.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

constexpr u32 SmallBakeEmPixels = 48;
// Large letters show the corners a small distance field rounds off.
constexpr u32 LargeBakeEmPixels = 192;
constexpr f32 LargestSmallBakeEmPixels = 128.0f;
constexpr u32 SdfSpreadPixels = 8;
constexpr u32 AtlasPaddingPixels = 1;

// Both bakes reach SdfSpreadPixels past a letter, so a wide outline fits only around the small one.
u32 BakeEmPixelsFor(f32 EmPixels, f32 OutlinePixels) {
    const f32 LargeReachPixels = static_cast<f32>(SdfSpreadPixels - 1) * EmPixels / static_cast<f32>(LargeBakeEmPixels);
    return EmPixels > LargestSmallBakeEmPixels && OutlinePixels <= LargeReachPixels ? LargeBakeEmPixels
                                                                                    : SmallBakeEmPixels;
}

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

// Japanese and Chinese write no spaces; Korean does, so its lines break there.
bool BreaksBetweenCharacters(u32 CodePoint) {
    return (CodePoint >= 0x3040u && CodePoint <= 0x30FFu) || (CodePoint >= 0x3400u && CodePoint <= 0x4DBFu) ||
        (CodePoint >= 0x4E00u && CodePoint <= 0x9FFFu) || (CodePoint >= 0xF900u && CodePoint <= 0xFAFFu);
}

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
        case 0x2026u:
        case 0x3001u:
        case 0x3002u:
        case 0xFF09u:
            return true;
        default:
            return false;
    }
}

struct LoadedFont {
    std::string Path;
    std::vector<u8> Bytes;
    FT_Face Face = nullptr;
    hb_blob_t* Blob = nullptr;
    hb_face_t* HbFace = nullptr;
    hb_font_t* HbFont = nullptr;
    f32 UnitsPerEm = 1000.0f;
    f32 AscenderEm = 0.8f;
    f32 DescenderEm = 0.2f;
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
            PLANA_LOG_ERROR("UI font '{}' did not load: {}", Font.Path, Bytes.error().Message);
            return false;
        }
        Font.Bytes = std::move(*Bytes);
        if (FT_New_Memory_Face(Library, Font.Bytes.data(), static_cast<FT_Long>(Font.Bytes.size()), 0, &Font.Face) !=
            0) {
            PLANA_LOG_ERROR("UI font '{}' is not a font FreeType reads", Font.Path);
            Font.Face = nullptr;
            return false;
        }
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
                .Byte = static_cast<u32>(Cluster),
                .FontIndex = FontIndex,
                .GlyphIndex = Infos[Index].codepoint,
                .AdvanceEm = static_cast<f32>(Positions[Index].x_advance) * PerUnit,
                .OffsetEm =
                    core::Vec2{
                        static_cast<f32>(Positions[Index].x_offset) * PerUnit,
                        static_cast<f32>(-Positions[Index].y_offset) * PerUnit,
                    },
                .Space = IsSpace(CodePoint),
                .ClusterStart = ClusterStart,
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
        const u32 Fallback = FindOrLoadFont(DefaultUiFont);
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
            const usize TextEnd = End > Begin && String[End - 1] == '\r' ? End - 1 : End;
            ShapeParagraph(String, Begin, TextEnd, Chain, Item.Shaped);
            if (End >= String.size()) {
                break;
            }
            Begin = End + 1;
        }
        ++Item.ShapeRevision;
    }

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

    // Empty when the atlas has no room left.
    [[nodiscard]] std::optional<UiAtlasGlyph> Rasterize(u32 FontIndex, u32 GlyphIndex, u32 BakeEmPixels) {
        const LoadedFont& Font = Fonts[FontIndex];
        if (Font.Failed || FT_Set_Pixel_Sizes(Font.Face, 0, BakeEmPixels) != 0 ||
            FT_Load_Glyph(Font.Face, GlyphIndex, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
            return UiAtlasGlyph{};
        }
        FT_GlyphSlot Slot = Font.Face->glyph;
        if (Slot->format != FT_GLYPH_FORMAT_OUTLINE || Slot->outline.n_points == 0 ||
            FT_Render_Glyph(Slot, FT_RENDER_MODE_NORMAL) != 0) {
            return UiAtlasGlyph{};
        }
        const FT_Bitmap& Bitmap = Slot->bitmap;
        if (Bitmap.width == 0 || Bitmap.rows == 0) {
            return UiAtlasGlyph{};
        }
        const GlyphDistanceField Field = MakeGlyphDistanceField(
            GlyphCoverage{
                .Pixels = Bitmap.buffer,
                .RowStride = Bitmap.pitch,
                .Width = Bitmap.width,
                .Height = Bitmap.rows,
            },
            SdfSpreadPixels
        );
        u32 X = 0;
        u32 Y = 0;
        if (!Allocate(Field.Width, Field.Height, X, Y)) {
            return std::nullopt;
        }
        for (u32 Row = 0; Row < Field.Height; ++Row) {
            const usize Source = static_cast<usize>(Row) * Field.Width;
            const usize Target = static_cast<usize>(Y + Row) * AtlasSize + X;
            std::copy_n(Field.Pixels.data() + Source, Field.Width, AtlasPixels.data() + Target);
        }
        const f32 InverseSize = 1.0f / static_cast<f32>(AtlasSize);
        const f32 PerPixel = 1.0f / static_cast<f32>(BakeEmPixels);
        const auto SpreadPixels = static_cast<f32>(SdfSpreadPixels);
        const core::Vec2 TopLeftPixels{
            static_cast<f32>(Slot->bitmap_left) - SpreadPixels,
            static_cast<f32>(-Slot->bitmap_top) - SpreadPixels,
        };
        ++AtlasRevision;
        return UiAtlasGlyph{
            .UvMin = core::Vec2{static_cast<f32>(X), static_cast<f32>(Y)} * InverseSize,
            .UvMax = core::Vec2{static_cast<f32>(X + Field.Width), static_cast<f32>(Y + Field.Height)} * InverseSize,
            .OffsetEm = TopLeftPixels * PerPixel,
            .SizeEm = core::Vec2{static_cast<f32>(Field.Width), static_cast<f32>(Field.Height)} * PerPixel,
            .Empty = false,
        };
    }
};

UiTextService::UiTextService(UiFileReader ReadFile, u32 AtlasSizePixels)
    : Self(std::make_unique<Impl>()) {
    Self->ReadFile = std::move(ReadFile);
    if (FT_Init_FreeType(&Self->Library) != 0) {
        PLANA_LOG_ERROR("FreeType did not start: UI text draws nothing");
        Self->Library = nullptr;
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

const UiAtlasGlyph* UiTextService::FindOrAddGlyph(u32 FontIndex, u32 GlyphIndex, u32 BakeEmPixels) {
    const u64 Key = (static_cast<u64>(BakeEmPixels) << 48u) | (static_cast<u64>(FontIndex) << 32u) | GlyphIndex;
    if (const auto Found = Self->AtlasGlyphs.find(Key); Found != Self->AtlasGlyphs.end()) {
        return &Found->second;
    }
    const std::optional<UiAtlasGlyph> Glyph = Self->Rasterize(FontIndex, GlyphIndex, BakeEmPixels);
    return Glyph.has_value() ? &Self->AtlasGlyphs.emplace(Key, *Glyph).first->second : nullptr;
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

bool UiTextService::MarkReported(std::string_view Scope, core::StringId Name) {
    return Self->ReportedKeys.emplace(std::string(Scope), Name).second;
}

usize UiTextService::GetFontCount() const noexcept {
    return Self->Fonts.size();
}

usize UiTextService::GetAtlasGlyphCount() const noexcept {
    return Self->AtlasGlyphs.size();
}

namespace {

bool CanBreakBefore(const UiShapedGlyph& Glyph, UiLineBreak Mode) {
    switch (Mode) {
        case UiLineBreak::WordOrCharacter:
            return Glyph.WordBreakBefore;
        case UiLineBreak::AnyCharacter:
            return Glyph.CharacterBreakBefore;
        case UiLineBreak::NoWrap:
            return false;
    }
    std::unreachable();
}

f32 AdvanceEm(std::span<const UiShapedGlyph> Glyphs) {
    f32 Width = 0.0f;
    for (const UiShapedGlyph& Glyph : Glyphs) {
        Width += Glyph.AdvanceEm;
    }
    return Width;
}

UiTextLine MakeLine(std::span<const UiShapedGlyph> Glyphs, u32 First, u32 End) {
    u32 LastInk = End;
    while (LastInk > First && Glyphs[LastInk - 1].Space) {
        --LastInk;
    }
    return UiTextLine{.First = First, .End = End, .WidthEm = AdvanceEm(Glyphs.subspan(First, LastInk - First))};
}

void BreakParagraph(
    std::span<const UiShapedGlyph> Glyphs,
    u32 Begin,
    u32 End,
    f32 MaxWidthEm,
    UiLineBreak Mode,
    std::vector<UiTextLine>& OutLines
) {
    u32 LineStart = Begin;
    u32 LastBreak = Begin;
    f32 Width = 0.0f;
    for (u32 Index = Begin; Index < End; ++Index) {
        if (Index > LineStart && CanBreakBefore(Glyphs[Index], Mode)) {
            LastBreak = Index;
        }
        Width += Glyphs[Index].AdvanceEm;
        const bool Fits = Width <= MaxWidthEm || Glyphs[Index].Space || Index == LineStart;
        const bool HasBreak = LastBreak > LineStart || Glyphs[Index].CharacterBreakBefore;
        if (Fits || !HasBreak || Mode == UiLineBreak::NoWrap) {
            continue;
        }
        const u32 BreakAt = LastBreak > LineStart ? LastBreak : Index;
        OutLines.push_back(MakeLine(Glyphs, LineStart, BreakAt));
        LineStart = BreakAt;
        LastBreak = BreakAt;
        Width = AdvanceEm(Glyphs.subspan(LineStart, Index + 1 - LineStart));
    }
    OutLines.push_back(MakeLine(Glyphs, LineStart, End));
}

}  // namespace

std::vector<UiTextLine> BreakTextLines(const UiShapedText& Text, f32 MaxWidthEm, UiLineBreak Mode) {
    std::vector<UiTextLine> Lines;
    for (usize Paragraph = 0; Paragraph < Text.ParagraphStarts.size(); ++Paragraph) {
        const u32 End = Paragraph + 1 < Text.ParagraphStarts.size() ? Text.ParagraphStarts[Paragraph + 1]
                                                                    : static_cast<u32>(Text.Glyphs.size());
        BreakParagraph(Text.Glyphs, Text.ParagraphStarts[Paragraph], End, MaxWidthEm, Mode, Lines);
        Lines.back().EndsParagraph = true;
    }
    return Lines;
}

namespace {

using TextResolveWorld = world::SystemWorld<
    world::Reads<
        TextComponent,
        UiStringTable,
        UiLocale,
        world::ChildOfComponent,
        TextInputComponent,
        TextInputRuntimeComponent>,
    world::Writes<TextRuntimeComponent, UiTextService>>;

const std::string* FindKeyString(
    core::StringId Key,
    const UiStringTable& Table,
    const UiLocale& Locale,
    UiTextService& Service
) {
    if (Key.IsEmpty()) {
        static const std::string Nothing;
        return &Nothing;
    }
    if (const auto Found = Table.Strings.find(Key); Found != Table.Strings.end()) {
        return &Found->second;
    }
    if (const auto Found = Table.FallbackStrings.find(Key); Found != Table.FallbackStrings.end()) {
        if (Service.MarkReported(Locale.Language, Key)) {
            PLANA_LOG_WARN(
                "Text key '{}' has no '{}' string; showing the default language's ('{}')",
                Key.GetText(),
                Locale.Language,
                Locale.DefaultLanguage
            );
        }
        return &Found->second;
    }
    if (!Locale.Language.empty() && Service.MarkReported(Locale.DefaultLanguage, Key)) {
        PLANA_LOG_ERROR(
            "Text key '{}' has no string in the default language '{}'; add it to its localization table",
            Key.GetText(),
            Locale.DefaultLanguage
        );
    }
    return nullptr;
}

// Calls OnArg(text before it, its name) for each {argument} and returns the text after the last one.
template <typename OnArgFunction>
std::string_view ReadPattern(std::string_view Pattern, OnArgFunction OnArg) {
    while (true) {
        const usize Open = Pattern.find('{');
        const usize Close = Open == std::string_view::npos ? Open : Pattern.find('}', Open);
        if (Close == std::string_view::npos) {
            return Pattern;
        }
        OnArg(Pattern.substr(0, Open), Pattern.substr(Open + 1, Close - Open - 1));
        Pattern.remove_prefix(Close + 1);
    }
}

void SubstituteArgs(std::string_view Pattern, const UiTextArgs& Args, std::string& Out) {
    const std::string_view Rest = ReadPattern(Pattern, [&](std::string_view Before, std::string_view Name) {
        Out.append(Before);
        if (const core::Json* Value = Args.Find(Name); Value != nullptr) {
            Out.append(UiTextArgs::FormatValue(*Value));
        } else {
            Out.append("{").append(Name).append("}");
        }
    });
    Out.append(Rest);
}

void PseudoLocalize(std::string& Text) {
    const auto Characters = static_cast<usize>(std::ranges::count_if(Text, [](char Byte) {
        return (static_cast<u8>(Byte) & 0xC0u) != 0x80u;
    }));
    const usize Target = (Characters * 14 + 9) / 10;
    const usize Padding = Target > Characters + 2 ? Target - Characters - 2 : 0;
    Text = std::format("[{}{}]", Text, std::string(Padding, '~'));
}

// The text of an edited field with the IME's unfinished text at the caret; empty when nothing was typed.
std::string FieldTextWithComposition(TextResolveWorld& World, world::EntityId Entity) {
    const world::EntityId Field = world::ParentOf(World, Entity);
    const auto* Input = World.TryGet<TextInputComponent>(Field);
    const auto* State = World.TryGet<TextInputRuntimeComponent>(Field);
    if (Input == nullptr) {
        return {};
    }
    std::string Typed = Input->Text;
    if (State != nullptr) {
        Typed.insert(std::min<usize>(State->CaretByte, Typed.size()), State->Composition);
    }
    return Typed;
}

}  // namespace

std::set<std::string_view> FindTextArgs(std::string_view Pattern) {
    std::set<std::string_view> Names;
    ReadPattern(Pattern, [&Names](std::string_view, std::string_view Name) {
        Names.insert(Name);
    });
    return Names;
}

std::string LocalizedText(
    core::StringId Key,
    const UiTextArgs& Args,
    const UiStringTable& Table,
    const UiLocale& Locale,
    UiTextService& Service
) {
    if (Key.IsEmpty()) {
        return {};
    }
    std::string Resolved;
    if (const std::string* Pattern = FindKeyString(Key, Table, Locale, Service); Pattern != nullptr) {
        SubstituteArgs(*Pattern, Args, Resolved);
    } else {
        Resolved = Key.GetText();
    }
    if (Locale.PseudoLocalized) {
        PseudoLocalize(Resolved);
    }
    return Resolved;
}

namespace {

void TextResolveSystem(TextResolveWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_resolve");
    const UiStringTable& Table = World.GetResource<UiStringTable>();
    const UiLocale& Locale = World.GetResource<UiLocale>();
    UiTextService& Service = World.GetResource<UiTextService>();
    World.Each<TextComponent, TextRuntimeComponent>(
        [&](world::EntityId Entity, const TextComponent& Text, TextRuntimeComponent& Runtime) {
            Runtime.String = FieldTextWithComposition(World, Entity);
            if (Runtime.String.empty()) {
                Runtime.String = LocalizedText(Text.Key, Text.Args, Table, Locale, Service);
            }
        }
    );
}

using TextLayoutWorld = world::SystemWorld<
    world::Reads<NodeRuntimeComponent, TextLayoutComponent>,
    world::Writes<TextRuntimeComponent, UiTextService>>;

f32 LineStartX(UiJustifyText Justify, f32 WidthPixels, f32 LineWidthPixels) {
    switch (Justify) {
        case UiJustifyText::Left:
            return 0.0f;
        case UiJustifyText::Center:
            return (WidthPixels - LineWidthPixels) * 0.5f;
        case UiJustifyText::Right:
            return WidthPixels - LineWidthPixels;
    }
    std::unreachable();
}

enum class WhenAtlasFull : u8 {
    Stop,
    SkipGlyph,
};

// Returns whether every glyph had room in the atlas.
bool PlaceGlyphs(
    UiTextService& Service,
    const UiTextService::Entry& Item,
    const UiTextService::PlacementKey& Placed,
    WhenAtlasFull Full,
    TextRuntimeComponent& Out
) {
    const f32 Em = Placed.Measure.EmPixels;
    const u32 BakeEmPixels = BakeEmPixelsFor(Em, Placed.Measure.OutlinePixels);
    const f32 LineHeight = Placed.Measure.LineHeightPixels;
    const f32 MaxWidthEm = Em > 0.0f ? (Placed.WidthPixels + 1.0f) / Em : 0.0f;
    const std::vector<UiTextLine> Lines = BreakTextLines(Item.Shaped, MaxWidthEm, Placed.Measure.LineBreak);
    const f32 FirstBaseline =
        (LineHeight - (Item.Shaped.AscenderEm + Item.Shaped.DescenderEm) * Em) * 0.5f + Item.Shaped.AscenderEm * Em;
    bool AllFit = true;
    f32 WidestPixels = 0.0f;
    usize LineEndByte = 0;
    Out.Glyphs.clear();
    Out.CaretStops.clear();
    for (u32 LineIndex = 0; LineIndex < Lines.size(); ++LineIndex) {
        const UiTextLine& Line = Lines[LineIndex];
        const f32 LineWidth = Line.WidthEm * Em;
        const f32 Baseline = FirstBaseline + static_cast<f32>(LineIndex) * LineHeight;
        WidestPixels = std::max(WidestPixels, LineWidth);
        f32 PenX = LineStartX(Placed.Justify, Placed.WidthPixels, LineWidth);
        for (u32 Index = Line.First; Index < Line.End; ++Index) {
            const UiShapedGlyph& Glyph = Item.Shaped.Glyphs[Index];
            if (Glyph.ClusterStart) {
                Out.CaretStops.push_back(UiCaretStop{.Byte = Glyph.Byte, .XPixels = PenX, .Line = LineIndex});
            }
            const UiAtlasGlyph* Atlas =
                Glyph.Space ? nullptr : Service.FindOrAddGlyph(Glyph.FontIndex, Glyph.GlyphIndex, BakeEmPixels);
            if (!Glyph.Space && Atlas == nullptr) {
                AllFit = false;
                if (Full == WhenAtlasFull::Stop) {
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
            PenX += Glyph.AdvanceEm * Em;
        }
        if (Line.EndsParagraph) {
            LineEndByte = std::min(Item.String.find('\n', LineEndByte), Item.String.size());
            Out.CaretStops.push_back(
                UiCaretStop{.Byte = static_cast<u32>(LineEndByte), .XPixels = PenX, .Line = LineIndex}
            );
            ++LineEndByte;
        }
    }
    Out.SizePixels = core::Vec2{WidestPixels, static_cast<f32>(Lines.size()) * LineHeight};
    Out.LineCount = static_cast<u32>(Lines.size());
    Out.LineHeightPixels = LineHeight;
    return AllFit;
}

// Places every text that changed since it was last placed. Returns whether all glyphs had room in the atlas.
bool PlaceTexts(TextLayoutWorld& World, UiTextService& Service, WhenAtlasFull Full) {
    bool AllFit = true;
    World.Each<TextRuntimeComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, TextRuntimeComponent& Runtime, const NodeRuntimeComponent& Node) {
            UiTextService::Entry* Item = Service.Find(Entity);
            if (Item == nullptr || (!AllFit && Full == WhenAtlasFull::Stop)) {
                return;
            }
            const auto* Layout = World.TryGet<TextLayoutComponent>(Entity);
            const UiTextService::PlacementKey Wanted{
                .Measure = Item->LastMeasure,
                .AtlasGeneration = Service.GetAtlasGeneration(),
                .WidthPixels = Node.InsidePadding().SizePixels.x,
                .Justify = Layout != nullptr ? Layout->Justify : UiJustifyText::Left,
            };
            if (Item->LastPlacement == Wanted) {
                return;
            }
            if (!PlaceGlyphs(Service, *Item, Wanted, Full, Runtime)) {
                AllFit = false;
            }
            Item->LastPlacement = Wanted;
        }
    );
    return AllFit;
}

void TextLayoutSystem(TextLayoutWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_layout");
    UiTextService& Service = World.GetResource<UiTextService>();
    if (PlaceTexts(World, Service, WhenAtlasFull::Stop)) {
        return;
    }
    // Glyphs that nothing shows any more make room. A new atlas generation places every text again.
    Service.ClearAtlas();
    if (!PlaceTexts(World, Service, WhenAtlasFull::SkipGlyph)) {
        PLANA_LOG_WARN("UI glyph atlas too small for one frame's text: raise UiWorldConfig::GlyphAtlasSizePixels");
    }
}

}  // namespace

core::Result<void> AddTextSystems(UiScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem<UiStage>({.Name = "ui.text_resolve", .Stage = UiStage::Prepare}, &TextResolveSystem, UiWrite),
        world::MakeSystem<UiStage>(
            {.Name = "ui.text_layout", .Stage = UiStage::PostLayout},
            &TextLayoutSystem,
            UiWrite
        ),
    });
}

}  // namespace plana::ui
