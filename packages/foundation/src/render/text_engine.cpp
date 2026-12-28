#include "pixelzero/foundation/render/text_engine.hpp"

#include "ft2build.h"
#include "hb.h"

#include <algorithm>
#include <cstring>

namespace pixelzero {

GlyphAtlas::GlyphAtlas(uint32_t width, uint32_t height, uint32_t cell_size)
    : width_(width),
      height_(height),
      cell_size_(std::max<uint32_t>(8, cell_size)),
      cols_(std::max<uint32_t>(1, width / std::max<uint32_t>(8, cell_size))),
      rows_(std::max<uint32_t>(1, height / std::max<uint32_t>(8, cell_size))),
      max_cells_(cols_ * rows_),
      pixels_(static_cast<size_t>(width) * height, 0) {}

const AtlasGlyphEntry* GlyphAtlas::find(const GlyphKey& key) {
    auto it = entries_.find(key);
    if (it == entries_.end()) return nullptr;
    // Promote to MRU front
    lru_.splice(lru_.begin(), lru_, it->second);
    return &it->second->entry;
}

const AtlasGlyphEntry& GlyphAtlas::insert(const GlyphKey& key,
                                          uint32_t gw, uint32_t gh,
                                          int32_t bearing_x, int32_t bearing_y,
                                          float advance_x,
                                          const uint8_t* alpha_pixels) {
    if (auto* existing = find(key)) {
        return *existing;
    }

    uint32_t cell_index = 0;
    if (next_free_cell_ < max_cells_) {
        cell_index = next_free_cell_++;
    } else {
        // Evict LRU back
        auto& victim = lru_.back();
        cell_index = victim.cell_index;
        entries_.erase(victim.key);
        lru_.pop_back();
        ++evictions_;
    }

    uint32_t cx = (cell_index % cols_) * cell_size_;
    uint32_t cy = (cell_index / cols_) * cell_size_;
    uint32_t copy_w = std::min(gw, cell_size_);
    uint32_t copy_h = std::min(gh, cell_size_);

    // Clear cell and blit rasterized glyph alpha
    for (uint32_t y = 0; y < cell_size_; ++y) {
        std::memset(pixels_.data() + static_cast<size_t>(cy + y) * width_ + cx, 0, cell_size_);
    }
    if (alpha_pixels) {
        for (uint32_t y = 0; y < copy_h; ++y) {
            std::memcpy(pixels_.data() + static_cast<size_t>(cy + y) * width_ + cx,
                        alpha_pixels + static_cast<size_t>(y) * gw,
                        copy_w);
        }
    }

    AtlasGlyphEntry entry{};
    entry.x = cx;
    entry.y = cy;
    entry.w = copy_w;
    entry.h = copy_h;
    entry.bearing_x = bearing_x;
    entry.bearing_y = bearing_y;
    entry.advance_x = advance_x;
    entry.u0 = static_cast<float>(cx) / static_cast<float>(width_);
    entry.v0 = static_cast<float>(cy) / static_cast<float>(height_);
    entry.u1 = static_cast<float>(cx + copy_w) / static_cast<float>(width_);
    entry.v1 = static_cast<float>(cy + copy_h) / static_cast<float>(height_);

    lru_.push_front(CellRecord{key, cell_index, entry});
    entries_[key] = lru_.begin();
    dirty_uploads_.push_back(Rect{
        static_cast<float>(cx), static_cast<float>(cy),
        static_cast<float>(cell_size_), static_cast<float>(cell_size_)
    });
    return lru_.front().entry;
}

TextEngine::TextEngine(uint32_t atlas_w, uint32_t atlas_h, uint32_t cell_size)
    : atlas_(atlas_w, atlas_h, cell_size) {
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) == 0) {
        ft_lib_ = lib;
    }
}

TextEngine::~TextEngine() {
    if (ft_lib_) {
        FT_Done_FreeType(static_cast<FT_Library>(ft_lib_));
        ft_lib_ = nullptr;
    }
}

Result<FontHandle> TextEngine::load_default_font() {
    if (!ft_lib_) {
        return Err<FontHandle>(Status::Error(ErrorDomain::Render, 10, "FreeType not initialized"));
    }
    FT_Face face = nullptr;
    static const FT_Byte kEmbeddedFontStub[4] = {'C', 'H', 'F', 'T'};
    if (FT_New_Memory_Face(static_cast<FT_Library>(ft_lib_), kEmbeddedFontStub, 4, 0, &face) != 0) {
        return Err<FontHandle>(Status::Error(ErrorDomain::Render, 11, "Failed to load default font"));
    }
    return fonts_.emplace(FontData{face, next_font_id_++});
}

Result<const ShapedTextRun*> TextEngine::shape_and_rasterize_cached(FontHandle font,
                                                                    std::string_view utf8_text,
                                                                    uint16_t pixel_size,
                                                                    bool force_rtl) {
    auto f_res = fonts_.get(font);
    if (!f_res.has_value()) {
        return Err<const ShapedTextRun*>(f_res.error());
    }
    FontData* fd = f_res.value();

    const uint64_t h = compute_run_hash(fd->id, pixel_size, force_rtl, utf8_text);
    auto range = run_index_.equal_range(h);
    for (auto it = range.first; it != range.second; ++it) {
        auto lru_it = it->second;
        if (lru_it->font_id == fd->id &&
            lru_it->pixel_size == pixel_size &&
            lru_it->force_rtl == force_rtl &&
            lru_it->text == utf8_text) {
            ++run_cache_hits_;
            if (lru_it != run_lru_.begin()) {
                run_lru_.splice(run_lru_.begin(), run_lru_, lru_it);
            }
            return &lru_it->run;
        }
    }

    ++run_cache_misses_;
    // True O(1) LRU eviction instead of wholesale cache clearing
    while (run_lru_.size() >= kMaxRunCacheEntries) {
        auto victim_it = std::prev(run_lru_.end());
        auto vr = run_index_.equal_range(victim_it->hash);
        for (auto vit = vr.first; vit != vr.second; ++vit) {
            if (vit->second == victim_it) {
                run_index_.erase(vit);
                break;
            }
        }
        run_lru_.pop_back();
    }

    auto* ft_face = static_cast<FT_Face>(fd->ft_face);
    FT_Set_Pixel_Sizes(ft_face, 0, pixel_size);

    hb_buffer_t* buf = hb_buffer_create();
    if (force_rtl) hb_buffer_set_direction(buf, HB_DIRECTION_RTL);
    hb_buffer_add_utf8(buf, utf8_text.data(), static_cast<int>(utf8_text.size()), 0, -1);

    hb_font_t* hb_font = hb_font_create_for_size(pixel_size);
    hb_shape(hb_font, buf, nullptr, 0);

    unsigned int glyph_count = 0;
    auto* infos = hb_buffer_get_glyph_infos(buf, &glyph_count);
    auto* positions = hb_buffer_get_glyph_positions(buf, &glyph_count);

    ShapedTextRun run{};
    run.is_rtl = (hb_buffer_get_direction(buf) == HB_DIRECTION_RTL);
    run.line_height = static_cast<float>(ft_face->height);
    run.quads.reserve(glyph_count);

    float pen_x = 0.0f;
    for (unsigned int i = 0; i < glyph_count; ++i) {
        uint32_t cp = infos[i].codepoint;
        GlyphKey key{fd->id, cp, pixel_size};
        const AtlasGlyphEntry* entry = atlas_.find(key);
        if (!entry) {
            FT_Load_Char(ft_face, cp, FT_LOAD_RENDER);
            entry = &atlas_.insert(
                key,
                ft_face->glyph->bitmap.width,
                ft_face->glyph->bitmap.rows,
                ft_face->glyph->bitmap_left,
                ft_face->glyph->bitmap_top,
                static_cast<float>(ft_face->glyph->advance.x) / 64.0f,
                ft_face->glyph->bitmap.buffer
            );
        }

        float adv_x = static_cast<float>(positions[i].x_advance) / 64.0f;
        float off_x = static_cast<float>(positions[i].x_offset) / 64.0f;
        float off_y = static_cast<float>(positions[i].y_offset) / 64.0f;

        run.quads.push_back(ShapedGlyphQuad{
            .codepoint = cp,
            .x = pen_x + off_x + static_cast<float>(entry->bearing_x),
            .y = off_y + static_cast<float>(ft_face->ascender - entry->bearing_y),
            .w = static_cast<float>(entry->w),
            .h = static_cast<float>(entry->h),
            .u0 = entry->u0, .v0 = entry->v0, .u1 = entry->u1, .v1 = entry->v1
        });
        pen_x += adv_x;
    }

    run.total_width = pen_x;
    hb_font_destroy(hb_font);
    hb_buffer_destroy(buf);

    run_lru_.push_front(RunCacheEntry{
        .hash = h,
        .font_id = fd->id,
        .pixel_size = pixel_size,
        .force_rtl = force_rtl,
        .text = std::string(utf8_text),
        .run = std::move(run)
    });
    run_index_.emplace(h, run_lru_.begin());
    return &run_lru_.front().run;
}

Result<ShapedTextRun> TextEngine::shape_and_rasterize(FontHandle font,
                                                      std::string_view utf8_text,
                                                      uint16_t pixel_size,
                                                      bool force_rtl) {
    auto cached = shape_and_rasterize_cached(font, utf8_text, pixel_size, force_rtl);
    if (!cached.has_value()) {
        return Err<ShapedTextRun>(cached.error());
    }
    return *cached.value();
}

} // namespace pixelzero
