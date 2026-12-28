#pragma once

#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pixelzero {

struct GlyphKey {
    uint32_t font_id = 0;
    uint32_t codepoint = 0;
    uint16_t pixel_size = 16;

    bool operator==(const GlyphKey&) const noexcept = default;
};

struct GlyphKeyHash {
    size_t operator()(const GlyphKey& k) const noexcept {
        uint64_t h = (static_cast<uint64_t>(k.font_id) << 40) ^
                     (static_cast<uint64_t>(k.codepoint) << 16) ^
                     static_cast<uint64_t>(k.pixel_size);
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

struct AtlasGlyphEntry {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    int32_t bearing_x = 0;
    int32_t bearing_y = 0;
    float advance_x = 0.0f;
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};

// Single LRU GPU Glyph Atlas with incremental upload dirty-rect tracking
class GlyphAtlas {
public:
    GlyphAtlas(uint32_t width = 512, uint32_t height = 512, uint32_t cell_size = 32);

    [[nodiscard]] const AtlasGlyphEntry* find(const GlyphKey& key);
    const AtlasGlyphEntry& insert(const GlyphKey& key,
                                  uint32_t gw, uint32_t gh,
                                  int32_t bearing_x, int32_t bearing_y,
                                  float advance_x,
                                  const uint8_t* alpha_pixels);

    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }
    [[nodiscard]] const std::vector<uint8_t>& pixels() const noexcept { return pixels_; }
    [[nodiscard]] size_t cached_count() const noexcept { return entries_.size(); }
    [[nodiscard]] size_t capacity() const noexcept { return max_cells_; }
    [[nodiscard]] uint64_t eviction_count() const noexcept { return evictions_; }
    [[nodiscard]] const std::vector<Rect>& dirty_uploads() const noexcept { return dirty_uploads_; }
    void clear_dirty_uploads() noexcept { dirty_uploads_.clear(); }

private:
    struct CellRecord {
        GlyphKey key;
        uint32_t cell_index = 0;
        AtlasGlyphEntry entry{};
    };

    uint32_t width_;
    uint32_t height_;
    uint32_t cell_size_;
    uint32_t cols_;
    uint32_t rows_;
    uint32_t max_cells_;
    uint32_t next_free_cell_ = 0;
    uint64_t evictions_ = 0;

    std::vector<uint8_t> pixels_;
    std::list<CellRecord> lru_;
    std::unordered_map<GlyphKey, std::list<CellRecord>::iterator, GlyphKeyHash> entries_;
    std::vector<Rect> dirty_uploads_;
};

struct ShapedTextRun {
    std::vector<ShapedGlyphQuad> quads;
    float total_width = 0.0f;
    float line_height = 0.0f;
    bool is_rtl = false;
};

class TextEngine {
public:
    explicit TextEngine(uint32_t atlas_w = 512, uint32_t atlas_h = 512, uint32_t cell_size = 32);
    ~TextEngine();

    TextEngine(const TextEngine&) = delete;
    TextEngine& operator=(const TextEngine&) = delete;

    Result<FontHandle> load_default_font();
    Result<ShapedTextRun> shape_and_rasterize(FontHandle font, std::string_view utf8_text,
                                              uint16_t pixel_size, bool force_rtl = false);
    // Zero-copy, zero-allocation cache-hit lookup (pointer stable across layout & paint)
    Result<const ShapedTextRun*> shape_and_rasterize_cached(FontHandle font, std::string_view utf8_text,
                                                            uint16_t pixel_size, bool force_rtl = false);

    [[nodiscard]] GlyphAtlas& atlas() noexcept { return atlas_; }
    [[nodiscard]] const GlyphAtlas& atlas() const noexcept { return atlas_; }
    [[nodiscard]] uint64_t run_cache_hits() const noexcept { return run_cache_hits_; }
    [[nodiscard]] uint64_t run_cache_misses() const noexcept { return run_cache_misses_; }

private:
    static constexpr size_t kMaxRunCacheEntries = 1024;

    struct FontData {
        void* ft_face = nullptr;
        uint32_t id = 0;
    };

    struct RunCacheEntry {
        uint64_t hash = 0;
        uint32_t font_id = 0;
        uint16_t pixel_size = 16;
        bool force_rtl = false;
        std::string text;
        ShapedTextRun run;
    };

    static uint64_t compute_run_hash(uint32_t font_id, uint16_t pixel_size, bool force_rtl,
                                     std::string_view text) noexcept {
        // 64-bit FNV-1a over metadata + UTF-8 bytes (zero allocation)
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        mix(font_id);
        mix(pixel_size);
        mix(force_rtl ? 1ULL : 0ULL);
        for (unsigned char c : text) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

    void* ft_lib_ = nullptr;
    uint32_t next_font_id_ = 1;
    SlotMap<FontData, FontTag> fonts_;
    GlyphAtlas atlas_;
    std::list<RunCacheEntry> run_lru_;
    std::unordered_multimap<uint64_t, std::list<RunCacheEntry>::iterator> run_index_;
    uint64_t run_cache_hits_ = 0;
    uint64_t run_cache_misses_ = 0;
};

} // namespace pixelzero
