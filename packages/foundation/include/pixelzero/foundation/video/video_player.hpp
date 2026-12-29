#pragma once

// PixelZero Cross-Platform Hardware-Accelerated Video Playback Abstraction
// Single settled C++ API backed by:
// - Android: MediaPlayer + SurfaceTexture + EGL/GLES2 RGBA8 frame stream (HTTP, HLS, File, Asset)
// - Windows: Win32 Media Foundation (IMFSourceReader + RGB32)
// - macOS / iOS: AVPlayer + AVPlayerItemVideoOutput (HTTP, native HLS, File, Asset)
// - Linux: Native desktop video backend hook

#include "pixelzero/foundation/platform/system_chrome.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace pixelzero {

enum class VideoSourceKind : uint8_t {
    Network = 0, // HTTP / HTTPS MP4, HLS (.m3u8) VOD & Live
    File    = 1, // Local filesystem path
    Asset   = 2, // App-bundled asset path
};

enum class VideoFit : uint8_t {
    Contain = 0, // Preserves exact aspect ratio inside bounds (letterbox/pillarbox)
    Cover   = 1, // Fills bounds preserving aspect ratio (center-crop)
    Fill    = 2, // Stretches to fill bounds
};

enum class VideoPixelFormat : uint8_t {
    RGBA8 = 0,
    BGRA8 = 1,
};

struct VideoPlaybackState {
    bool is_loading = false;
    bool is_playing = false;
    bool is_buffering = false;
    bool is_live = false;
    bool looping = false;
    bool muted = false;
    bool fullscreen = false;
    float position_sec = 0.0f;
    float duration_sec = 0.0f;
    float buffered_sec = 0.0f;
    float volume = 1.0f;
    float playback_rate = 1.0f;
    VideoFit fit = VideoFit::Contain;
    float custom_aspect_ratio = 0.0f; // 0 = auto (source aspect)
    uint32_t video_width = 0;
    uint32_t video_height = 0;
    float fps = 0.0f;
    uint64_t frame_seq = 0;
    VideoSourceKind source_kind = VideoSourceKind::Network;
    std::string source_uri{};
    std::string error_message{};

    [[nodiscard]] float aspect_ratio() const noexcept {
        if (custom_aspect_ratio > 0.05f) return custom_aspect_ratio;
        return (video_width > 0 && video_height > 0)
            ? (static_cast<float>(video_width) / static_cast<float>(video_height))
            : (16.0f / 9.0f);
    }

    [[nodiscard]] float progress() const noexcept {
        if (is_live || duration_sec <= 0.01f) return 0.0f;
        return std::clamp(position_sec / duration_sec, 0.0f, 1.0f);
    }

    [[nodiscard]] float remaining_sec() const noexcept {
        if (is_live || duration_sec <= 0.0f) return 0.0f;
        return std::max(0.0f, duration_sec - position_sec);
    }

    [[nodiscard]] bool has_video_frame() const noexcept {
        return frame_seq > 0 && video_width > 0 && video_height > 0;
    }
};

class VideoPlayer {
public:
    struct Backend {
        std::function<void(const std::string& uri, VideoSourceKind kind, bool autoplay)> load{};
        std::function<void(bool playing)> set_playing{};
        std::function<void(float pos_sec)> seek{};
        std::function<void(float volume)> set_volume{};
        std::function<void(bool muted)> set_muted{};
        std::function<void(bool looping)> set_looping{};
        std::function<void(float rate)> set_playback_rate{};
        std::function<void()> stop{};
        std::function<void()> dispose{};
    };

    static constexpr const char* kTextureUri = "video://primary";

    static VideoPlayer& instance() {
        static VideoPlayer inst{};
        return inst;
    }

    static std::string texture_uri() { return kTextureUri; }

    void set_platform_bridge(Backend backend) {
        std::lock_guard<std::mutex> lk(mu_);
        backend_ = std::move(backend);
    }

    void set_on_frame_ready(std::function<void()> cb) {
        std::lock_guard<std::mutex> lk(mu_);
        on_frame_ready_ = std::move(cb);
    }

    void add_listener(std::function<void()> cb) {
        if (!cb) return;
        std::lock_guard<std::mutex> lk(mu_);
        listeners_.push_back(std::move(cb));
    }

    void clear_listeners() {
        std::lock_guard<std::mutex> lk(mu_);
        listeners_.clear();
    }

    void load_network(const std::string& url, bool autoplay = true) {
        load_internal(url, VideoSourceKind::Network, autoplay);
    }

    void load_file(const std::string& file_path, bool autoplay = true) {
        load_internal(file_path, VideoSourceKind::File, autoplay);
    }

    void load_asset(const std::string& asset_path, bool autoplay = true) {
        load_internal(asset_path, VideoSourceKind::Asset, autoplay);
    }

    void play() { set_playing(true); }
    void pause() { set_playing(false); }

    void toggle_play_pause() {
        bool target = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            target = !state_.is_playing;
        }
        set_playing(target);
    }

    void set_playing(bool playing) {
        std::function<void(bool)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.is_playing = playing;
            fn = backend_.set_playing;
        }
        if (fn) fn(playing);
        notify_listeners();
    }

    void seek(float pos_sec) {
        std::function<void(float)> fn;
        float clamped = 0.0f;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_.is_live) return;
            clamped = std::max(0.0f, pos_sec);
            if (state_.duration_sec > 0.0f) {
                clamped = std::min(clamped, state_.duration_sec);
            }
            state_.position_sec = clamped;
            state_.is_buffering = true;
            fn = backend_.seek;
        }
        seek_epoch_.fetch_add(1, std::memory_order_acq_rel);
        if (fn) fn(clamped);
        notify_listeners();
    }

    void seek_relative(float delta_sec) {
        float cur = 0.0f;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cur = state_.position_sec;
        }
        seek(cur + delta_sec);
    }

    void seek_progress(float normalized_0_1) {
        float dur = 0.0f;
        bool live = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            dur = state_.duration_sec;
            live = state_.is_live;
        }
        if (!live && dur > 0.01f) {
            seek(std::clamp(normalized_0_1, 0.0f, 1.0f) * dur);
        }
    }

    void toggle_mute() {
        bool target = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            target = !state_.muted;
        }
        set_muted(target);
    }

    void set_fit(VideoFit fit) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.fit = fit;
        }
        notify_listeners();
    }

    void set_aspect_ratio(float ar) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.custom_aspect_ratio = (ar > 0.05f) ? ar : 0.0f;
        }
        notify_listeners();
    }

    [[nodiscard]] float position_sec() const { std::lock_guard<std::mutex> lk(mu_); return state_.position_sec; }
    [[nodiscard]] float duration_sec() const { std::lock_guard<std::mutex> lk(mu_); return state_.duration_sec; }
    [[nodiscard]] float remaining_sec() const { std::lock_guard<std::mutex> lk(mu_); return state_.remaining_sec(); }
    [[nodiscard]] float progress() const { std::lock_guard<std::mutex> lk(mu_); return state_.progress(); }
    [[nodiscard]] float buffered_sec() const { std::lock_guard<std::mutex> lk(mu_); return state_.buffered_sec; }
    [[nodiscard]] float volume() const { std::lock_guard<std::mutex> lk(mu_); return state_.volume; }
    [[nodiscard]] float playback_rate() const { std::lock_guard<std::mutex> lk(mu_); return state_.playback_rate; }
    [[nodiscard]] float fps() const { std::lock_guard<std::mutex> lk(mu_); return state_.fps; }
    [[nodiscard]] float aspect_ratio() const { std::lock_guard<std::mutex> lk(mu_); return state_.aspect_ratio(); }
    [[nodiscard]] VideoFit fit() const { std::lock_guard<std::mutex> lk(mu_); return state_.fit; }
    [[nodiscard]] uint32_t video_width() const { std::lock_guard<std::mutex> lk(mu_); return state_.video_width; }
    [[nodiscard]] uint32_t video_height() const { std::lock_guard<std::mutex> lk(mu_); return state_.video_height; }
    [[nodiscard]] bool is_playing() const { std::lock_guard<std::mutex> lk(mu_); return state_.is_playing; }
    [[nodiscard]] bool is_loading() const { std::lock_guard<std::mutex> lk(mu_); return state_.is_loading; }
    [[nodiscard]] bool is_buffering() const { std::lock_guard<std::mutex> lk(mu_); return state_.is_buffering; }
    [[nodiscard]] bool is_live() const { std::lock_guard<std::mutex> lk(mu_); return state_.is_live; }
    [[nodiscard]] bool is_muted() const { std::lock_guard<std::mutex> lk(mu_); return state_.muted; }
    [[nodiscard]] bool is_looping() const { std::lock_guard<std::mutex> lk(mu_); return state_.looping; }
    [[nodiscard]] bool has_video_frame() const { std::lock_guard<std::mutex> lk(mu_); return state_.has_video_frame(); }

    void set_volume(float vol) {
        float clamped = std::clamp(vol, 0.0f, 1.0f);
        std::function<void(float)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.volume = clamped;
            if (clamped > 0.001f) state_.muted = false;
            fn = backend_.set_volume;
        }
        if (fn) fn(clamped);
        notify_listeners();
    }

    void set_muted(bool muted) {
        std::function<void(bool)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.muted = muted;
            fn = backend_.set_muted;
        }
        if (fn) fn(muted);
        notify_listeners();
    }

    void set_looping(bool looping) {
        std::function<void(bool)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.looping = looping;
            fn = backend_.set_looping;
        }
        if (fn) fn(looping);
        notify_listeners();
    }

    void set_playback_rate(float rate) {
        float clamped = std::clamp(rate, 0.25f, 3.0f);
        std::function<void(float)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.playback_rate = clamped;
            fn = backend_.set_playback_rate;
        }
        if (fn) fn(clamped);
        notify_listeners();
    }

    void stop() {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.is_playing = false;
            state_.is_loading = false;
            state_.is_buffering = false;
            state_.position_sec = 0.0f;
            fn = backend_.stop;
        }
        if (fn) fn();
        notify_listeners();
    }

    // Gracefully unhooks video playback, clears URL disk cache, and releases frame memory
    void dispose() {
        std::function<void()> fn;
        std::optional<SystemChromeConfig> restore_chrome;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_.fullscreen && saved_chrome_.has_value()) {
                restore_chrome = *saved_chrome_;
                saved_chrome_.reset();
            }
            state_.is_playing = false;
            state_.is_loading = false;
            state_.is_buffering = false;
            state_.fullscreen = false;
            state_.position_sec = 0.0f;
            state_.duration_sec = 0.0f;
            state_.video_width = 0;
            state_.video_height = 0;
            state_.fps = 0.0f;
            state_.frame_seq = 0;
            fn = backend_.dispose ? backend_.dispose : backend_.stop;
        }
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            frame_rgba_.clear();
            frame_rgba_.shrink_to_fit();
            shared_pixels_.reset();
            gpu_handle_.reset();
            frame_w_ = 0;
            frame_h_ = 0;
            frame_seq_.store(0, std::memory_order_release);
            gpu_frame_seq_.store(0, std::memory_order_release);
        }
        if (restore_chrome.has_value()) {
            SystemChrome::apply_config(*restore_chrome);
        }
        if (fn) fn();
        notify_listeners();
    }

    void set_fullscreen(bool fs) {
        std::optional<SystemChromeConfig> chrome_to_apply;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_.fullscreen != fs) {
                state_.fullscreen = fs;
                if (fs) {
                    if (!saved_chrome_.has_value()) {
                        saved_chrome_ = SystemChrome::active_config();
                    }
                    SystemChromeConfig fs_cfg = *saved_chrome_;
                    fs_cfg.ui_mode = SystemUiMode::ImmersiveSticky;
                    fs_cfg.overlays.clear();
                    fs_cfg.keep_screen_on = true;
                    chrome_to_apply = std::move(fs_cfg);
                } else if (saved_chrome_.has_value()) {
                    chrome_to_apply = *saved_chrome_;
                    saved_chrome_.reset();
                }
            }
        }
        if (chrome_to_apply.has_value()) {
            SystemChrome::apply_config(*chrome_to_apply);
        }
        touch_hud();
        notify_listeners();
    }

    void toggle_fullscreen() {
        bool target = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            target = !state_.fullscreen;
        }
        set_fullscreen(target);
    }

    [[nodiscard]] bool is_fullscreen() const {
        std::lock_guard<std::mutex> lk(mu_);
        return state_.fullscreen;
    }

    // Intelligent HUD auto-hide controller (stays visible when paused/buffering, auto-hides after timeout while playing)
    void touch_hud() {
        std::lock_guard<std::mutex> lk(mu_);
        hud_manually_hidden_ = false;
        hud_last_touch_ = std::chrono::steady_clock::now();
    }

    void show_hud() {
        touch_hud();
        notify_listeners();
    }

    void hide_hud() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            hud_manually_hidden_ = true;
        }
        notify_listeners();
    }

    void toggle_hud(bool auto_hide = true, float auto_hide_sec = 2.0f) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            bool currently_vis = compute_hud_visible_locked(auto_hide, auto_hide_sec);
            if (currently_vis) {
                hud_manually_hidden_ = true;
            } else {
                hud_manually_hidden_ = false;
                hud_last_touch_ = std::chrono::steady_clock::now();
            }
        }
        notify_listeners();
    }

    [[nodiscard]] bool is_hud_visible(bool auto_hide = true, float auto_hide_sec = 2.0f) const {
        std::lock_guard<std::mutex> lk(mu_);
        return compute_hud_visible_locked(auto_hide, auto_hide_sec);
    }

    [[nodiscard]] VideoPlaybackState state() const {
        std::lock_guard<std::mutex> lk(mu_);
        return state_;
    }

    [[nodiscard]] uint64_t seek_epoch() const noexcept {
        return seek_epoch_.load(std::memory_order_acquire);
    }

    // --- Zero-copy GPU frame handoff (Android AHardwareBuffer* / Apple CVPixelBufferRef) ---
    // The caller passes a refcounted shared_ptr<void> whose custom deleter releases the native
    // hardware buffer ONLY after the GPU renderer's frame fence / command buffer completes.
    void push_gpu_frame(std::shared_ptr<void> native_handle, uint32_t w, uint32_t h, uint64_t epoch = 0) {
        if (!native_handle || w == 0 || h == 0) return;
        if (epoch != 0 && epoch != seek_epoch_.load(std::memory_order_acquire)) {
            return;
        }
        uint64_t seq = 0;
        std::function<void()> wake_fn;
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            gpu_handle_ = std::move(native_handle);
            gpu_w_ = w;
            gpu_h_ = h;
            seq = gpu_frame_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.frame_seq = seq;
            if (state_.video_width == 0) state_.video_width = w;
            if (state_.video_height == 0) state_.video_height = h;
            state_.is_loading = false;
            wake_fn = on_frame_ready_;
        }
        if (wake_fn) wake_fn();
    }

    bool peek_gpu_frame_if_newer(uint64_t last_seq, uint64_t& out_seq,
                                 uint32_t& out_w, uint32_t& out_h,
                                 std::shared_ptr<void>& out_handle) const {
        uint64_t cur = gpu_frame_seq_.load(std::memory_order_acquire);
        if (cur == 0 || cur == last_seq) return false;
        std::lock_guard<std::mutex> lk(frame_mu_);
        if (!gpu_handle_ || gpu_w_ == 0 || gpu_h_ == 0) return false;
        out_seq = gpu_frame_seq_.load(std::memory_order_acquire);
        out_w = gpu_w_;
        out_h = gpu_h_;
        out_handle = gpu_handle_;
        return true;
    }

    // --- Zero-copy CPU pointer-swap handoff (Windows BGRA8 -> Vulkan VK_FORMAT_B8G8R8A8_UNORM) ---
    void push_frame_shared(std::shared_ptr<std::vector<uint8_t>> pixels, uint32_t w, uint32_t h,
                           VideoPixelFormat fmt = VideoPixelFormat::RGBA8, uint64_t epoch = 0) {
        if (!pixels || pixels->empty() || w == 0 || h == 0) return;
        if (epoch != 0 && epoch != seek_epoch_.load(std::memory_order_acquire)) return;
        uint64_t seq = 0;
        std::function<void()> wake_fn;
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            shared_pixels_ = std::move(pixels);
            frame_fmt_ = fmt;
            frame_w_ = w;
            frame_h_ = h;
            seq = frame_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.frame_seq = seq;
            if (state_.video_width == 0) state_.video_width = w;
            if (state_.video_height == 0) state_.video_height = h;
            state_.is_loading = false;
            wake_fn = on_frame_ready_;
        }
        if (wake_fn) wake_fn();
    }

    bool peek_shared_frame_if_newer(uint64_t last_seq, uint64_t& out_seq,
                                    uint32_t& out_w, uint32_t& out_h,
                                    VideoPixelFormat& out_fmt,
                                    std::shared_ptr<std::vector<uint8_t>>& out_pixels) const {
        uint64_t cur = frame_seq_.load(std::memory_order_acquire);
        if (cur == 0 || cur == last_seq) return false;
        std::lock_guard<std::mutex> lk(frame_mu_);
        if (!shared_pixels_ || frame_w_ == 0 || frame_h_ == 0) return false;
        out_seq = cur;
        out_w = frame_w_;
        out_h = frame_h_;
        out_fmt = frame_fmt_;
        out_pixels = shared_pixels_;
        return true;
    }

    // --- Called by platform backends when a decoded RGBA8 video frame is ready ---
    void push_frame_rgba(const uint8_t* rgba, uint32_t w, uint32_t h, uint64_t epoch = 0) {
        if (!rgba || w == 0 || h == 0) return;
        if (epoch != 0 && epoch != seek_epoch_.load(std::memory_order_acquire)) {
            return; // Drop stale frame from an older seek/load generation
        }
        std::function<void()> wake_fn;
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            frame_rgba_.resize(bytes);
            std::memcpy(frame_rgba_.data(), rgba, bytes);
            frame_w_ = w;
            frame_h_ = h;
            ++frame_seq_;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.frame_seq = frame_seq_.load(std::memory_order_acquire);
            if (state_.video_width == 0) state_.video_width = w;
            if (state_.video_height == 0) state_.video_height = h;
            state_.is_loading = false;
            wake_fn = on_frame_ready_;
        }
        if (wake_fn) wake_fn();
    }

    void update_playback_metrics(bool playing, bool buffering, bool is_live,
                                 float pos_sec, float dur_sec, float buf_sec,
                                 uint32_t video_w, uint32_t video_h, float fps) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.is_playing = playing;
            state_.is_buffering = buffering;
            if (!buffering) state_.is_loading = false;
            state_.is_live = is_live;
            state_.position_sec = std::max(0.0f, pos_sec);
            state_.duration_sec = std::max(0.0f, dur_sec);
            state_.buffered_sec = std::max(0.0f, buf_sec);
            if (video_w > 0) state_.video_width = video_w;
            if (video_h > 0) state_.video_height = video_h;
            if (fps > 0.0f) state_.fps = fps;
            if (playing || video_w > 0) state_.error_message.clear();
        }
        notify_listeners();
    }

    void report_error(const std::string& msg) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.is_loading = false;
            state_.is_playing = false;
            state_.is_buffering = false;
            state_.error_message = msg;
        }
        notify_listeners();
    }

    // --- Called by GPU renderers (Vulkan / Metal) to pull latest RGBA8 frame in-place ---
    bool copy_frame_if_newer(uint64_t last_seq, uint64_t& out_seq,
                             uint32_t& out_w, uint32_t& out_h,
                             std::vector<uint8_t>& out_rgba) const {
        uint64_t cur = frame_seq_.load(std::memory_order_acquire);
        if (cur == 0 || cur == last_seq) return false;
        std::lock_guard<std::mutex> lk(frame_mu_);
        if (frame_w_ == 0 || frame_h_ == 0 || frame_rgba_.empty()) return false;
        out_seq = frame_seq_.load(std::memory_order_acquire);
        out_w = frame_w_;
        out_h = frame_h_;
        out_rgba = frame_rgba_;
        return true;
    }

    [[nodiscard]] bool has_active_playback() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return state_.is_playing || state_.is_loading || state_.is_buffering;
    }

private:
    void load_internal(const std::string& uri, VideoSourceKind kind, bool autoplay) {
        seek_epoch_.fetch_add(1, std::memory_order_acq_rel);
        std::function<void(const std::string&, VideoSourceKind, bool)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_.source_kind = kind;
            state_.source_uri = uri;
            state_.is_loading = true;
            state_.is_buffering = true;
            state_.is_playing = false;
            state_.is_live = false;
            state_.position_sec = 0.0f;
            state_.duration_sec = 0.0f;
            state_.buffered_sec = 0.0f;
            state_.video_width = 0;
            state_.video_height = 0;
            state_.fps = 0.0f;
            state_.error_message.clear();
            fn = backend_.load;
        }
        if (fn) {
            fn(uri, kind, autoplay);
        } else {
            report_error("Video playback backend not registered on this platform");
        }
        notify_listeners();
    }

    void notify_listeners() {
        std::vector<std::function<void()>> copy;
        std::function<void()> wake_fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            copy = listeners_;
            wake_fn = on_frame_ready_;
        }
        for (auto& cb : copy) {
            if (cb) cb();
        }
        if (wake_fn) wake_fn();
    }

    bool compute_hud_visible_locked(bool auto_hide, float auto_hide_sec) const {
        if (!state_.has_video_frame()) return false;
        if (hud_manually_hidden_) return false;
        if (!auto_hide) return true;
        // Always keep HUD visible while paused, loading, buffering, or on error
        if (!state_.is_playing || state_.is_loading || state_.is_buffering || !state_.error_message.empty()) {
            return true;
        }
        float timeout = std::max(0.5f, auto_hide_sec);
        float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - hud_last_touch_).count();
        return elapsed < timeout;
    }

    mutable std::mutex mu_;
    Backend backend_{};
    VideoPlaybackState state_{};
    std::optional<SystemChromeConfig> saved_chrome_{};
    bool hud_manually_hidden_ = false;
    std::chrono::steady_clock::time_point hud_last_touch_ = std::chrono::steady_clock::now();
    std::vector<std::function<void()>> listeners_{};
    std::function<void()> on_frame_ready_{};

    mutable std::mutex frame_mu_;
    std::vector<uint8_t> frame_rgba_{};
    std::shared_ptr<std::vector<uint8_t>> shared_pixels_{};
    VideoPixelFormat frame_fmt_ = VideoPixelFormat::RGBA8;
    uint32_t frame_w_ = 0;
    uint32_t frame_h_ = 0;
    std::atomic<uint64_t> frame_seq_{0};
    std::shared_ptr<void> gpu_handle_{};
    uint32_t gpu_w_ = 0;
    uint32_t gpu_h_ = 0;
    std::atomic<uint64_t> gpu_frame_seq_{0};
    std::atomic<uint64_t> seek_epoch_{1};
};

using VideoController = VideoPlayer;

} // namespace pixelzero
