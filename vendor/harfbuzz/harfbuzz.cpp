#include "hb.h"
#include "google_sans_embedded.hpp"
#include "stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

struct hb_buffer_t {
    hb_direction_t direction = HB_DIRECTION_INVALID;
    std::vector<hb_glyph_info_t> infos;
    std::vector<hb_glyph_position_t> positions;
};

struct hb_font_t {
    uint32_t pixel_height = 16;
    bool bold = false;
    stbtt_fontinfo info{};
    float scale = 1.0f;
    bool valid = false;
};

static bool is_rtl_codepoint(uint32_t cp) {
    return (cp >= 0x0590 && cp <= 0x08FF) || (cp >= 0xFB1D && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF);
}

extern "C" {

hb_buffer_t* hb_buffer_create(void) { return new hb_buffer_t(); }
void hb_buffer_destroy(hb_buffer_t* buffer) { delete buffer; }
void hb_buffer_set_direction(hb_buffer_t* buffer, hb_direction_t direction) { if (buffer) buffer->direction = direction; }
hb_direction_t hb_buffer_get_direction(hb_buffer_t* buffer) { return buffer ? buffer->direction : HB_DIRECTION_INVALID; }

void hb_buffer_add_utf8(hb_buffer_t* buffer, const char* text, int text_length,
                        unsigned int item_offset, int item_length) {
    if (!buffer || !text) return;
    size_t total_len = text_length < 0 ? std::strlen(text) : static_cast<size_t>(text_length);
    size_t start = std::min<size_t>(item_offset, total_len);
    size_t end = item_length < 0 ? total_len : std::min<size_t>(start + static_cast<size_t>(item_length), total_len);

    size_t i = start;
    while (i < end) {
        uint32_t cluster = static_cast<uint32_t>(i);
        uint8_t c = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0xFFFD;
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < end) {
            cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(text[i+1]) & 0x3F); i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < end) {
            cp = ((c & 0x0F) << 12) | ((static_cast<uint8_t>(text[i+1]) & 0x3F) << 6)
               | (static_cast<uint8_t>(text[i+2]) & 0x3F); i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < end) {
            cp = ((c & 0x07) << 18) | ((static_cast<uint8_t>(text[i+1]) & 0x3F) << 12)
               | ((static_cast<uint8_t>(text[i+2]) & 0x3F) << 6)
               | (static_cast<uint8_t>(text[i+3]) & 0x3F); i += 4;
        } else { i += 1; }
        buffer->infos.push_back({cp, cluster});
    }
}

void hb_buffer_guess_segment_properties(hb_buffer_t* buffer) {
    if (!buffer || buffer->direction != HB_DIRECTION_INVALID) return;
    for (const auto& info : buffer->infos) {
        if (is_rtl_codepoint(info.codepoint)) {
            buffer->direction = HB_DIRECTION_RTL;
            return;
        }
    }
    buffer->direction = HB_DIRECTION_LTR;
}

hb_font_t* hb_font_create_for_size(uint32_t pixel_height) {
    auto* f = new hb_font_t();
    f->pixel_height = pixel_height > 0 ? pixel_height : 16;
    const unsigned char* ttf = pixelzero::vendor::fonts::kGoogleSansRegular;
    int off = stbtt_GetFontOffsetForIndex(ttf, 0);
    if (off >= 0 && stbtt_InitFont(&f->info, ttf, off)) {
        f->scale = stbtt_ScaleForPixelHeight(&f->info, static_cast<float>(f->pixel_height));
        f->valid = true;
    }
    return f;
}

void hb_font_destroy(hb_font_t* font) { delete font; }

void hb_shape(hb_font_t* font, hb_buffer_t* buffer, const void* /*features*/, unsigned int /*num_features*/) {
    if (!buffer) return;
    hb_buffer_guess_segment_properties(buffer);
    if (buffer->direction == HB_DIRECTION_RTL) {
        std::reverse(buffer->infos.begin(), buffer->infos.end());
    }

    buffer->positions.resize(buffer->infos.size());
    for (size_t i = 0; i < buffer->infos.size(); ++i) {
        hb_position_t x_adv = static_cast<hb_position_t>((font ? font->pixel_height : 16) * 0.55f * 64.0f);
        if (font && font->valid) {
            int g1 = stbtt_FindGlyphIndex(&font->info, static_cast<int>(buffer->infos[i].codepoint));
            int adv = 0, lsb = 0;
            stbtt_GetGlyphHMetrics(&font->info, g1, &adv, &lsb);
            int kern = 0;
            if (i + 1 < buffer->infos.size()) {
                int g2 = stbtt_FindGlyphIndex(&font->info, static_cast<int>(buffer->infos[i + 1].codepoint));
                kern = stbtt_GetGlyphKernAdvance(&font->info, g1, g2);
            }
            x_adv = static_cast<hb_position_t>(std::round((adv + kern) * font->scale * 64.0f));
        }
        buffer->positions[i] = {x_adv, 0, 0, 0};
    }
}

hb_glyph_info_t* hb_buffer_get_glyph_infos(hb_buffer_t* buffer, unsigned int* length) {
    if (!buffer) { if (length) *length = 0; return nullptr; }
    if (length) *length = static_cast<unsigned int>(buffer->infos.size());
    return buffer->infos.data();
}

hb_glyph_position_t* hb_buffer_get_glyph_positions(hb_buffer_t* buffer, unsigned int* length) {
    if (!buffer) { if (length) *length = 0; return nullptr; }
    if (length) *length = static_cast<unsigned int>(buffer->positions.size());
    return buffer->positions.data();
}

} // extern "C"
