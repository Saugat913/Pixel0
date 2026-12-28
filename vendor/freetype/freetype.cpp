#include "ft2build.h"
#include "google_sans_embedded.hpp"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

struct FT_LibraryRec {
    uint32_t magic = 0x46544C42;
};

struct FaceInternal {
    stbtt_fontinfo font{};
    bool valid = false;
    float scale = 1.0f;
    std::vector<uint8_t> raster_buf;
    FT_GlyphSlotRec slot{};
};

extern "C" {

FT_Error FT_Init_FreeType(FT_Library* alibrary) {
    if (!alibrary) return 1;
    *alibrary = new FT_LibraryRec();
    return 0;
}

FT_Error FT_Done_FreeType(FT_Library library) {
    delete library;
    return 0;
}

FT_Error FT_New_Memory_Face(FT_Library library, const FT_Byte* file_base,
                            long file_size, long face_index, FT_Face* aface) {
    if (!library || !aface) return 1;
    auto* internal = new FaceInternal();

    const unsigned char* ttf_data = nullptr;
    if (file_base && file_size > 16) {
        ttf_data = file_base;
    } else if (face_index == 1) {
        ttf_data = pixelzero::vendor::fonts::kGoogleSansBold;
    } else {
        ttf_data = pixelzero::vendor::fonts::kGoogleSansRegular;
    }

    int offset = stbtt_GetFontOffsetForIndex(ttf_data, 0);
    if (offset >= 0 && stbtt_InitFont(&internal->font, ttf_data, offset)) {
        internal->valid = true;
    }

    auto* face = new FT_FaceRec();
    face->glyph = &internal->slot;
    face->internal_data = internal;
    FT_Set_Pixel_Sizes(face, 0, 16);
    *aface = face;
    return 0;
}

FT_Error FT_Done_Face(FT_Face face) {
    if (!face) return 0;
    delete static_cast<FaceInternal*>(face->internal_data);
    delete face;
    return 0;
}

FT_Error FT_Set_Pixel_Sizes(FT_Face face, FT_UInt pixel_width, FT_UInt pixel_height) {
    if (!face || !face->internal_data) return 1;
    auto* internal = static_cast<FaceInternal*>(face->internal_data);
    FT_UInt h = pixel_height > 0 ? pixel_height : pixel_width;
    if (h == 0) h = 16;
    face->pixel_height = h;
    face->pixel_width = pixel_width > 0 ? pixel_width : h;

    if (internal->valid) {
        internal->scale = stbtt_ScaleForPixelHeight(&internal->font, static_cast<float>(h));
        int asc = 0, desc = 0, gap = 0;
        stbtt_GetFontVMetrics(&internal->font, &asc, &desc, &gap);
        face->ascender = static_cast<int>(std::round(asc * internal->scale));
        face->descender = static_cast<int>(std::round(desc * internal->scale));
        face->height = static_cast<int>(std::round((asc - desc + gap) * internal->scale));
        if (face->height <= 0) face->height = static_cast<int>(h * 1.2f);
    } else {
        face->ascender = static_cast<int>(h * 0.8f);
        face->descender = -static_cast<int>(h * 0.2f);
        face->height = static_cast<int>(h * 1.2f);
    }
    return 0;
}

FT_Error FT_Load_Char(FT_Face face, FT_ULong char_code, int32_t /*load_flags*/) {
    if (!face || !face->internal_data) return 1;
    auto* internal = static_cast<FaceInternal*>(face->internal_data);
    if (!internal->valid) return 1;

    int glyph = stbtt_FindGlyphIndex(&internal->font, static_cast<int>(char_code));
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&internal->font, glyph, &adv, &lsb);

    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    stbtt_GetGlyphBitmapBox(&internal->font, glyph, internal->scale, internal->scale, &ix0, &iy0, &ix1, &iy1);

    int gw = std::max(0, ix1 - ix0);
    int gh = std::max(0, iy1 - iy0);

    internal->raster_buf.assign(static_cast<size_t>(gw) * static_cast<size_t>(gh), 0);
    if (gw > 0 && gh > 0) {
        stbtt_MakeGlyphBitmap(&internal->font, internal->raster_buf.data(),
                              gw, gh, gw, internal->scale, internal->scale, glyph);
    }

    internal->slot.bitmap.width = static_cast<unsigned int>(gw);
    internal->slot.bitmap.rows = static_cast<unsigned int>(gh);
    internal->slot.bitmap.pitch = gw;
    internal->slot.bitmap.buffer = internal->raster_buf.empty() ? nullptr : internal->raster_buf.data();
    internal->slot.bitmap_left = ix0;
    // bitmap_top = distance from baseline up to top of glyph (-iy0)
    internal->slot.bitmap_top = -iy0;
    internal->slot.advance.x = static_cast<FT_Pos>(std::round(adv * internal->scale * 64.0f));
    internal->slot.advance.y = 0;
    return 0;
}

} // extern "C"
