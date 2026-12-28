#pragma once

// PixelZero CacheManager & CachedNetworkImage
// Persistent Key-Value URL -> Local File Path cache with background HTTPS download,
// native image decoding (RGBA8), and real GPU ImageQuad rendering!

#include "pixelzero/foundation/async/stream.hpp"
#include "pixelzero/foundation/ui/components.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pixelzero {

struct HttpRawResponse {
    long status = 0;
    std::string body{};
    std::vector<std::string> set_cookies{};
};

struct DecodedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
    std::vector<uint8_t> rgba{};
};

struct ImagePalette {
    Color primary{42, 42, 48, 255};
    Color secondary{14, 14, 18, 255};
};

namespace detail {

inline Color hsv_to_color(float h_deg, float s, float v) noexcept {
    while (h_deg < 0.0f) h_deg += 360.0f;
    while (h_deg >= 360.0f) h_deg -= 360.0f;
    s = std::clamp(s, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    float c = v * s;
    float x = c * (1.0f - std::fabs(std::fmod(h_deg / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (h_deg < 60.0f)       { r = c; g = x; b = 0.0f; }
    else if (h_deg < 120.0f) { r = x; g = c; b = 0.0f; }
    else if (h_deg < 180.0f) { r = 0.0f; g = c; b = x; }
    else if (h_deg < 240.0f) { r = 0.0f; g = x; b = c; }
    else if (h_deg < 300.0f) { r = x; g = 0.0f; b = c; }
    else                     { r = c; g = 0.0f; b = x; }
    return Color{
        static_cast<uint8_t>(std::clamp((r + m) * 255.0f, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp((g + m) * 255.0f, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp((b + m) * 255.0f, 0.0f, 255.0f)),
        255
    };
}

inline void rgb_to_hsv(uint8_t r8, uint8_t g8, uint8_t b8, float& h, float& s, float& v) noexcept {
    float r = r8 / 255.0f, g = g8 / 255.0f, b = b8 / 255.0f;
    float mx = std::max({r, g, b});
    float mn = std::min({r, g, b});
    float d = mx - mn;
    v = mx;
    s = (mx > 0.001f) ? (d / mx) : 0.0f;
    if (d < 0.001f) { h = 0.0f; return; }
    if (mx == r)      h = 60.0f * std::fmod(((g - b) / d) + 6.0f, 6.0f);
    else if (mx == g) h = 60.0f * (((b - r) / d) + 2.0f);
    else              h = 60.0f * (((r - g) / d) + 4.0f);
}

// Detects uniform solid letterbox/pillarbox bars baked into thumbnails (e.g. YouTube 4:3/16:9 bars)
// so GPU object-fit: cover fills 100% edge-to-edge with zero side or top/bottom borders!
inline void detect_content_crop(DecodedImage& img) noexcept {
    img.crop_u0 = 0.0f; img.crop_v0 = 0.0f; img.crop_u1 = 1.0f; img.crop_v1 = 1.0f;
    if (img.width < 32 || img.height < 32 ||
        img.rgba.size() < static_cast<size_t>(img.width) * img.height * 4) {
        return;
    }
    // Preserve exact 1:1 aspect ratio for square logos, icons, and album covers (only trim non-square letterboxed media!)
    const uint32_t max_dim = std::max(img.width, img.height);
    const uint32_t diff_dim = (img.width > img.height) ? (img.width - img.height) : (img.height - img.width);
    if (diff_dim * 10 <= max_dim) {
        return;
    }
    auto px_at = [&](uint32_t x, uint32_t y) -> const uint8_t* {
        return &img.rgba[(static_cast<size_t>(y) * img.width + x) * 4];
    };
    auto col_uniform = [&](uint32_t x) -> bool {
        const uint8_t* ref = px_at(x, img.height / 2);
        if (ref[3] < 200) return false; // Never trim transparent logos/icons
        for (int s = 1; s <= 15; ++s) {
            uint32_t y = (img.height * static_cast<uint32_t>(s)) / 16;
            const uint8_t* p = px_at(x, y);
            int d = std::abs(int(p[0]) - int(ref[0])) + std::abs(int(p[1]) - int(ref[1])) + std::abs(int(p[2]) - int(ref[2]));
            if (d > 26 || p[3] < 200) return false;
        }
        return true;
    };
    auto row_uniform = [&](uint32_t y) -> bool {
        const uint8_t* ref = px_at(img.width / 2, y);
        if (ref[3] < 200) return false;
        for (int s = 1; s <= 15; ++s) {
            uint32_t x = (img.width * static_cast<uint32_t>(s)) / 16;
            const uint8_t* p = px_at(x, y);
            int d = std::abs(int(p[0]) - int(ref[0])) + std::abs(int(p[1]) - int(ref[1])) + std::abs(int(p[2]) - int(ref[2]));
            if (d > 26 || p[3] < 200) return false;
        }
        return true;
    };

    uint32_t max_x = (img.width * 28) / 100;
    uint32_t max_y = (img.height * 28) / 100;
    uint32_t l = 0, r = 0, t = 0, b = 0;
    while (l < max_x && col_uniform(l)) ++l;
    while (r < max_x && col_uniform(img.width - 1 - r)) ++r;
    while (t < max_y && row_uniform(t)) ++t;
    while (b < max_y && row_uniform(img.height - 1 - b)) ++b;

    // Require symmetric/real bar (at least 3% on a side, and keep >= 42% of image)
    if (l + r < (img.width * 58) / 100) {
        if (l >= (img.width * 3) / 100) img.crop_u0 = std::min(0.29f, static_cast<float>(l) / img.width + 0.015f);
        if (r >= (img.width * 3) / 100) img.crop_u1 = std::max(0.71f, 1.0f - static_cast<float>(r) / img.width - 0.015f);
    }
    if (t + b < (img.height * 58) / 100) {
        if (t >= (img.height * 3) / 100) img.crop_v0 = std::min(0.29f, static_cast<float>(t) / img.height + 0.015f);
        if (b >= (img.height * 3) / 100) img.crop_v1 = std::max(0.71f, 1.0f - static_cast<float>(b) / img.height - 0.015f);
    }
}

// Extracts rich, legible Apple Music style top/bottom gradient colors from any decoded RGBA8 thumbnail!
inline ImagePalette extract_image_palette(const DecodedImage& img) noexcept {
    if (img.width < 4 || img.height < 4 || img.rgba.size() < static_cast<size_t>(img.width) * img.height * 4) {
        return ImagePalette{};
    }
    struct Bin { double w = 0.0, r = 0.0, g = 0.0, b = 0.0; };
    Bin bins[12]{};
    double all_w = 0.0, all_r = 0.0, all_g = 0.0, all_b = 0.0;

    constexpr int kGrid = 24;
    for (int gy = 0; gy < kGrid; ++gy) {
        uint32_t y = static_cast<uint32_t>((0.08f + 0.84f * (gy + 0.5f) / kGrid) * img.height);
        y = std::min(y, img.height - 1);
        for (int gx = 0; gx < kGrid; ++gx) {
            uint32_t x = static_cast<uint32_t>((0.08f + 0.84f * (gx + 0.5f) / kGrid) * img.width);
            x = std::min(x, img.width - 1);
            size_t off = (static_cast<size_t>(y) * img.width + x) * 4;
            uint8_t r = img.rgba[off + 0];
            uint8_t g = img.rgba[off + 1];
            uint8_t b = img.rgba[off + 2];
            float h = 0.0f, s = 0.0f, v = 0.0f;
            rgb_to_hsv(r, g, b, h, s, v);
            // Skip near-black letterbox/shadows and blown-out white glare
            if (v < 0.14f) continue;
            if (s < 0.08f && v > 0.90f) continue;

            all_w += 1.0; all_r += r; all_g += g; all_b += b;
            if (s >= 0.14f) {
                int bi = std::clamp(static_cast<int>(h / 30.0f) % 12, 0, 11);
                // Favor saturated mid-tone pixels (true visual hero color of album artwork)
                double weight = 0.25 + static_cast<double>(s * s) * 2.2 * (1.0 - std::fabs(static_cast<double>(v) - 0.55));
                bins[bi].w += weight;
                bins[bi].r += r * weight;
                bins[bi].g += g * weight;
                bins[bi].b += b * weight;
            }
        }
    }

    int best = -1;
    double best_w = 0.0;
    for (int i = 0; i < 12; ++i) {
        if (bins[i].w > best_w) { best_w = bins[i].w; best = i; }
    }

    uint8_t dom_r = 46, dom_g = 46, dom_b = 54;
    if (best >= 0 && best_w > 1.5) {
        dom_r = static_cast<uint8_t>(std::clamp(bins[best].r / bins[best].w, 0.0, 255.0));
        dom_g = static_cast<uint8_t>(std::clamp(bins[best].g / bins[best].w, 0.0, 255.0));
        dom_b = static_cast<uint8_t>(std::clamp(bins[best].b / bins[best].w, 0.0, 255.0));
    } else if (all_w > 1.0) {
        dom_r = static_cast<uint8_t>(std::clamp(all_r / all_w, 0.0, 255.0));
        dom_g = static_cast<uint8_t>(std::clamp(all_g / all_w, 0.0, 255.0));
        dom_b = static_cast<uint8_t>(std::clamp(all_b / all_w, 0.0, 255.0));
    }

    float h = 0.0f, s = 0.0f, v = 0.0f;
    rgb_to_hsv(dom_r, dom_g, dom_b, h, s, v);
    // Primary ambient top color: rich & saturated, capped brightness so white text pops cleanly!
    float top_s = (s < 0.14f) ? s : std::clamp(s * 1.12f, 0.42f, 0.80f);
    float top_v = std::clamp(v * 0.78f, 0.34f, 0.56f);
    // Secondary deep bottom color: harmonious shadow with gentle hue drift
    float bot_s = (s < 0.14f) ? s : std::clamp(top_s * 0.88f, 0.30f, 0.72f);
    float bot_v = std::clamp(top_v * 0.34f, 0.10f, 0.21f);
    return ImagePalette{
        .primary = hsv_to_color(h, top_s, top_v),
        .secondary = hsv_to_color(h - 14.0f, bot_s, bot_v)
    };
}

} // namespace detail

struct CacheEntry {
    std::string url{};
    std::string local_path{};
    uint64_t size_bytes = 0;
    bool ready = false;
    bool loading = false;
};

// Key-Value Persistent File CacheManager (URL -> local disk path + persistent index DB + decoded RGBA cache)
class CacheManager {
public:
    using FetchFileFn = std::function<bool(const std::string& url, const std::string& dest_path)>;
    using FetchTextFn = std::function<std::string(const std::string& url)>;
    using HttpReqFn   = std::function<HttpRawResponse(const std::string& url,
                                                      const std::vector<std::string>& headers,
                                                      const std::string* post_body,
                                                      long timeout_s)>;
    using DecodeImgFn = std::function<std::optional<DecodedImage>(const std::string& local_path)>;

    struct ComplexTextBitmap {
        uint32_t width = 0;
        uint32_t height = 0;
        int baseline_y = 0;
        std::vector<uint8_t> rgba;
    };
    using ComplexTextRasterFn = std::function<std::optional<ComplexTextBitmap>(const std::string& text, float px_size, bool bold)>;

    static CacheManager& instance() {
        static CacheManager mgr{};
        return mgr;
    }

    void configure(std::string cache_dir, FetchFileFn file_fetcher = {}, FetchTextFn text_fetcher = {}, HttpReqFn http_fn = {}) {
        std::lock_guard<std::mutex> lk(mu_);
        cache_dir_ = std::move(cache_dir);
        if (file_fetcher) fetcher_ = std::move(file_fetcher);
        if (text_fetcher) text_fetcher_ = std::move(text_fetcher);
        if (http_fn) http_fn_ = std::move(http_fn);
        std::error_code ec;
        std::filesystem::create_directories(cache_dir_, ec);
        load_index_locked();
    }

    [[nodiscard]] std::string cache_dir() const {
        std::lock_guard<std::mutex> lk(mu_);
        return cache_dir_;
    }

    HttpRawResponse http_request(const std::string& url,
                                 const std::vector<std::string>& headers,
                                 const std::string* post_body,
                                 long timeout_s = 15) {
        HttpReqFn fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = http_fn_;
        }
        if (!fn) return {};
        return fn(url, headers, post_body, timeout_s);
    }

    void set_image_decoder(DecodeImgFn decoder) {
        std::lock_guard<std::mutex> lk(mu_);
        decoder_ = std::move(decoder);
    }

    void set_complex_text_rasterizer(ComplexTextRasterFn fn) {
        std::lock_guard<std::mutex> lk(mu_);
        complex_text_fn_ = std::move(fn);
    }

    std::optional<ComplexTextBitmap> rasterize_complex_text(const std::string& text, float px_size, bool bold) {
        ComplexTextRasterFn fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = complex_text_fn_;
        }
        if (!fn) return std::nullopt;
        return fn(text, px_size, bold);
    }

    // O(1) non-blocking cache peek: NEVER starts a network download (used during widget build for lazy visibility streaming!)
    std::optional<std::string> peek_cached(const std::string& url) const {
        if (url.empty()) return std::nullopt;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = index_.find(url);
        if (it != index_.end() && it->second.ready) {
            return it->second.local_path;
        }
        return std::nullopt;
    }

    void set_on_cache_updated(std::function<void()> cb) {
        std::lock_guard<std::mutex> lk(mu_);
        on_updated_ = std::move(cb);
    }

    // Async HTTPS GET text/JSON offloaded to native Compute worker pool!
    void fetch_text_async(const std::string& url, std::function<void(std::string)> on_done) {
        FetchTextFn fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = text_fetcher_;
        }
        if (!fn) {
            if (on_done) on_done({});
            return;
        }
        Compute::run([url, fn = std::move(fn), cb = std::move(on_done)]() {
            std::string body = fn(url);
            if (cb) cb(std::move(body));
        });
    }

    // Returns local file path immediately if cached; otherwise triggers async download & decode on worker pool!
    std::optional<std::string> get_or_fetch(const std::string& url) {
        if (url.empty()) return std::nullopt;
        std::string dest_path;
        FetchFileFn fetcher_copy;
        DecodeImgFn decoder_copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = index_.find(url);
            if (it != index_.end()) {
                if (it->second.ready && std::filesystem::exists(it->second.local_path)) {
                    return it->second.local_path;
                }
                if (it->second.loading) return std::nullopt;
            }
            if (cache_dir_.empty()) {
                cache_dir_ = "/data/local/tmp/pixelzero_cache";
                std::error_code ec;
                std::filesystem::create_directories(cache_dir_, ec);
            }
            size_t h = std::hash<std::string>{}(url);
            dest_path = cache_dir_ + "/obj_" + std::to_string(h) + ".img";
            index_[url] = CacheEntry{.url = url, .local_path = dest_path, .ready = false, .loading = true};
            fetcher_copy = fetcher_;
            decoder_copy = decoder_;
        }

        if (fetcher_copy) {
            Compute::run([this, url, dest_path, fetcher_copy, decoder_copy]() {
                bool ok = fetcher_copy(url, dest_path);
                std::optional<DecodedImage> decoded{};
                if (ok && decoder_copy) {
                    decoded = decoder_copy(dest_path);
                }
                std::function<void()> notify_cb;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    auto& e = index_[url];
                    e.loading = false;
                    if (ok && std::filesystem::exists(dest_path)) {
                        std::error_code ec;
                        e.size_bytes = std::filesystem::file_size(dest_path, ec);
                        e.ready = true;
                        if (decoded.has_value() && decoded->width > 0 && decoded->height > 0) {
                            detail::detect_content_crop(*decoded);
                            palette_cache_[dest_path] = detail::extract_image_palette(*decoded);
                            put_decoded_lru_locked(dest_path, std::make_shared<DecodedImage>(std::move(*decoded)));
                        }
                        append_index_entry_locked(e);
                    }
                    notify_cb = on_updated_;
                }
                if (ok && notify_cb) notify_cb();
            });
        }
        return std::nullopt;
    }

    // Non-blocking GPU-thread RGBA lookup: NEVER blocks the render thread on disk I/O or JPEG decode!
    // If cached on disk from a previous session, kicks off async decode on Compute pool & returns nullptr for this frame.
    std::shared_ptr<const DecodedImage> peek_decoded_rgba_async(const std::string& local_path) {
        DecodeImgFn decoder_copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (auto it = decoded_index_.find(local_path); it != decoded_index_.end()) {
                decoded_lru_.splice(decoded_lru_.begin(), decoded_lru_, it->second);
                return it->second->img;
            }
            if (decoding_in_flight_.count(local_path)) return nullptr;
            decoding_in_flight_.insert(local_path);
            decoder_copy = decoder_;
        }
        if (decoder_copy) {
            Compute::run([this, local_path, decoder_copy]() {
                std::optional<DecodedImage> decoded{};
                if (std::filesystem::exists(local_path)) {
                    decoded = decoder_copy(local_path);
                }
                std::function<void()> notify_cb;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    decoding_in_flight_.erase(local_path);
                    if (decoded.has_value() && decoded->width > 0 && decoded->height > 0) {
                        detail::detect_content_crop(*decoded);
                        auto ptr = std::make_shared<DecodedImage>(std::move(*decoded));
                        palette_cache_[local_path] = detail::extract_image_palette(*ptr);
                        put_decoded_lru_locked(local_path, std::move(ptr));
                        notify_cb = on_updated_;
                    }
                }
                if (notify_cb) notify_cb();
            });
        }
        return nullptr;
    }

    // Returns cached RGBA8 image for GPU upload (lazily decodes from disk if already cached from previous run)
    std::shared_ptr<const DecodedImage> get_decoded_rgba(const std::string& local_path) {
        DecodeImgFn decoder_copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (auto it = decoded_index_.find(local_path); it != decoded_index_.end()) {
                decoded_lru_.splice(decoded_lru_.begin(), decoded_lru_, it->second);
                return it->second->img;
            }
            decoder_copy = decoder_;
        }
        if (!decoder_copy || !std::filesystem::exists(local_path)) return nullptr;
        auto decoded = decoder_copy(local_path);
        if (!decoded.has_value() || decoded->width == 0 || decoded->height == 0) return nullptr;
        auto ptr = std::make_shared<DecodedImage>(std::move(*decoded));
        ImagePalette pal = detail::extract_image_palette(*ptr);
        std::lock_guard<std::mutex> lk(mu_);
        put_decoded_lru_locked(local_path, ptr);
        palette_cache_[local_path] = pal;
        return ptr;
    }

    // Returns thumbnail-extracted ambient gradient colors {top, bottom} (O(1) cached; NEVER blocks UI thread!)
    std::pair<Color, Color> get_gradient_for_url(const std::string& url, Color fallback_a, Color fallback_b) {
        if (url.empty()) return {fallback_a, fallback_b};
        std::string local_path;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = index_.find(url);
            if (it == index_.end() || !it->second.ready) return {fallback_a, fallback_b};
            local_path = it->second.local_path;
            if (auto pit = palette_cache_.find(local_path); pit != palette_cache_.end()) {
                return {pit->second.primary, pit->second.secondary};
            }
        }
        // Kick off non-blocking background decode + palette extraction so UI thread stays 0ms!
        (void)peek_decoded_rgba_async(local_path);
        return {fallback_a, fallback_b};
    }

    [[nodiscard]] size_t cached_file_count() const {
        std::lock_guard<std::mutex> lk(mu_);
        size_t n = 0;
        for (const auto& [k, v] : index_) if (v.ready) ++n;
        return n;
    }

    [[nodiscard]] uint64_t total_cached_bytes() const {
        std::lock_guard<std::mutex> lk(mu_);
        uint64_t total = 0;
        for (const auto& [k, v] : index_) if (v.ready) total += v.size_bytes;
        return total;
    }

    void clear_all() {
        std::lock_guard<std::mutex> lk(mu_);
        std::error_code ec;
        for (const auto& [k, v] : index_) {
            if (!v.local_path.empty()) std::filesystem::remove(v.local_path, ec);
        }
        index_.clear();
        decoded_lru_.clear();
        decoded_index_.clear();
        decoded_bytes_ = 0;
        palette_cache_.clear();
        save_index_locked();
    }

    // Native OAuth / Google Sign-In launcher hook (wired by AndroidHost / iOS host)
    void set_google_auth_launcher(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(mu_);
        google_auth_launcher_ = std::move(fn);
    }

    bool launch_google_auth() {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = google_auth_launcher_;
        }
        if (!fn) return false;
        fn();
        return true;
    }

    void set_on_app_resumed(std::function<void()> cb) {
        std::lock_guard<std::mutex> lk(mu_);
        on_app_resumed_ = std::move(cb);
    }

    void notify_app_resumed() {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = on_app_resumed_;
        }
        if (fn) fn();
    }

    // Native OS File Picker hooks for JSON Backup Export (SAF Create) & Import (SAF Open)
    void set_backup_picker_launchers(std::function<void(const std::string&)> export_fn,
                                     std::function<void()> import_fn) {
        std::lock_guard<std::mutex> lk(mu_);
        backup_export_launcher_ = std::move(export_fn);
        backup_import_launcher_ = std::move(import_fn);
    }

    bool launch_backup_export(const std::string& json_payload, std::function<void(bool)> on_done = {}) {
        std::function<void(const std::string&)> fn;
        std::string tmp_path;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = backup_export_launcher_;
            backup_export_cb_ = std::move(on_done);
            tmp_path = cache_dir_ + "/pending_export.json";
        }
        if (!fn) return false;
        {
            std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
            if (!ofs) return false;
            ofs << json_payload;
        }
        fn(tmp_path);
        return true;
    }

    bool launch_backup_import(std::function<void(const std::string&)> on_loaded) {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = backup_import_launcher_;
            backup_import_cb_ = std::move(on_loaded);
        }
        if (!fn) return false;
        fn();
        return true;
    }

    void deliver_backup_export_result(bool ok) {
        std::function<void(bool)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = std::move(backup_export_cb_);
        }
        if (cb) cb(ok);
    }

    void deliver_backup_import_result(const std::string& json_payload) {
        std::function<void(const std::string&)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = std::move(backup_import_cb_);
        }
        if (cb) cb(json_payload);
    }

private:
    void load_index_locked() {
        std::ifstream ifs(cache_dir_ + "/cache_index.tsv");
        if (!ifs) return;
        std::string line;
        while (std::getline(ifs, line)) {
            size_t p1 = line.find('\t');
            size_t p2 = (p1 != std::string::npos) ? line.find('\t', p1 + 1) : std::string::npos;
            if (p1 == std::string::npos || p2 == std::string::npos) continue;
            std::string url = line.substr(0, p1);
            std::string path = line.substr(p1 + 1, p2 - p1 - 1);
            uint64_t sz = std::strtoull(line.substr(p2 + 1).c_str(), nullptr, 10);
            if (std::filesystem::exists(path)) {
                index_[url] = CacheEntry{.url = url, .local_path = path, .size_bytes = sz, .ready = true, .loading = false};
            }
        }
    }

    void append_index_entry_locked(const CacheEntry& v) {
        if (!v.ready) return;
        std::ofstream ofs(cache_dir_ + "/cache_index.tsv", std::ios::app);
        if (ofs) ofs << v.url << '\t' << v.local_path << '\t' << v.size_bytes << '\n';
    }

    void save_index_locked() {
        std::ofstream ofs(cache_dir_ + "/cache_index.tsv", std::ios::trunc);
        if (!ofs) return;
        for (const auto& [k, v] : index_) {
            if (v.ready) ofs << v.url << '\t' << v.local_path << '\t' << v.size_bytes << '\n';
        }
    }

    struct DecodedLruNode {
        std::string path;
        std::shared_ptr<DecodedImage> img;
        size_t bytes = 0;
    };

    static constexpr size_t kMaxDecodedCacheBytes = 24ULL * 1024ULL * 1024ULL; // 24 MiB hard CPU RAM cap
    static constexpr size_t kMaxDecodedCacheEntries = 48;

    void put_decoded_lru_locked(const std::string& path, std::shared_ptr<DecodedImage> img) {
        size_t sz = img ? img->rgba.size() : 0;
        if (auto it = decoded_index_.find(path); it != decoded_index_.end()) {
            decoded_bytes_ -= it->second->bytes;
            decoded_lru_.erase(it->second);
            decoded_index_.erase(it);
        }
        decoded_lru_.push_front(DecodedLruNode{path, std::move(img), sz});
        decoded_index_[path] = decoded_lru_.begin();
        decoded_bytes_ += sz;
        while ((decoded_bytes_ > kMaxDecodedCacheBytes || decoded_lru_.size() > kMaxDecodedCacheEntries) &&
               decoded_lru_.size() > 1) {
            const auto& back = decoded_lru_.back();
            decoded_bytes_ -= back.bytes;
            decoded_index_.erase(back.path);
            decoded_lru_.pop_back();
        }
    }

    mutable std::mutex mu_;
    std::string cache_dir_{};
    FetchFileFn fetcher_{};
    FetchTextFn text_fetcher_{};
    HttpReqFn http_fn_{};
    DecodeImgFn decoder_{};
    ComplexTextRasterFn complex_text_fn_{};
    std::function<void()> on_updated_{};
    std::function<void()> google_auth_launcher_{};
    std::function<void()> on_app_resumed_{};
    std::function<void(const std::string&)> backup_export_launcher_{};
    std::function<void()> backup_import_launcher_{};
    std::function<void(bool)> backup_export_cb_{};
    std::function<void(const std::string&)> backup_import_cb_{};
    std::unordered_map<std::string, CacheEntry> index_;
    std::list<DecodedLruNode> decoded_lru_;
    std::unordered_map<std::string, std::list<DecodedLruNode>::iterator> decoded_index_;
    size_t decoded_bytes_ = 0;
    std::unordered_map<std::string, ImagePalette> palette_cache_;
    std::unordered_set<std::string> decoding_in_flight_;
};

// Flutter-style CachedNetworkImage widget: renders real GPU ImageQuad once cached, smooth shimmer while loading!
struct CachedNetworkImageProps {
    std::string url{};
    float width = 120.0f;
    float height = 120.0f;
    float corner_radius = 14.0f;
    Color fallback_start = Color::from_rgb(0x2C2C2E);
    Color fallback_end = Color::from_rgb(0x1C1C1E);
    std::string badge_text{};
    IconData fallback_icon = Icons.music;
    CacheManager* cache = nullptr;
};

inline Widget CachedNetworkImage(CachedNetworkImageProps p) {
    CacheManager& mgr = p.cache ? *p.cache : CacheManager::instance();
    // Lazy visibility streaming: only PEEK cache during widget build!
    // UiPipeline::paint_node triggers mgr.get_or_fetch(w.image_url) ONLY if this widget is actually visible on screen!
    auto local = p.url.empty() ? std::nullopt : mgr.peek_cached(p.url);

    if (local.has_value()) {
        Widget img_box = Widget{
            .kind = WidgetKind::Container,
            .width = p.width,
            .height = p.height,
            .corner_radius = p.corner_radius,
            .border_width = 0.6f,
            .background_color = p.fallback_start,
            .border_color = Color{255, 255, 255, 28},
            .image_path = *local
        };
        if (p.badge_text.empty()) return img_box;
        return Container({
            .width = p.width,
            .height = p.height,
            .children = {
                Stack({
                    std::move(img_box),
                    Align({
                        .alignment = Alignment::BottomLeft,
                        .children = {
                            Padding({
                                .padding = EdgeInsets::all(8.0f),
                                .children = {
                                    Badge({.label = std::move(p.badge_text), .color = Color{0, 0, 0, 145}})
                                }
                            })
                        }
                    })
                })
            }
        });
    }

    std::vector<Widget> kids;
    kids.push_back(Center(Icon(p.fallback_icon, {.size = std::min(p.width, p.height) * 0.30f, .color = Color{255, 255, 255, 165}})));
    if (!p.badge_text.empty()) {
        kids.push_back(Align({
            .alignment = Alignment::BottomLeft,
            .children = {
                Padding({
                    .padding = EdgeInsets::all(8.0f),
                    .children = {
                        Text(std::move(p.badge_text), {.font_size = 11.5f, .weight = FontWeight::Bold, .color = Color::from_rgb(0xFFFFFF)})
                    }
                })
            }
        }));
    }
    Widget box = Container({
        .width = p.width,
        .height = p.height,
        .corner_radius = p.corner_radius,
        .border_width = 0.75f,
        .color = p.fallback_start,
        .gradient_end = p.fallback_end,
        .gradient_angle_deg = 135.0f,
        .border_color = Color{255, 255, 255, 32},
        .children = {Stack(std::move(kids))}
    });
    box.image_url = p.url;
    return box;
}

} // namespace pixelzero
