#pragma once
#include <algorithm>

// PixelZero Native Audio Playback & OS MediaSession (Android MediaSession + Persistent Notification,
// iOS AVPlayer + MPNowPlayingInfoCenter / MPRemoteCommandCenter)

#include "pixelzero/foundation/async/stream.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace pixelzero {

struct MediaMetadata {
    std::string id{};
    std::string title{};
    std::string artist{};
    std::string album{};
    std::string artwork_url{};
    std::string user_agent{};
    float duration_sec = 0.0f;
};

struct AudioOutputDevice {
    std::string id{};
    std::string name{};
    bool is_default = false;
    bool is_active = false;
};

struct PlaybackState {
    bool is_playing = false;
    bool is_buffering = false;
    float position_sec = 0.0f;
    float duration_sec = 0.0f;
    float volume = 0.85f;
};

// Cross-platform AudioPlayer & OS Lockscreen MediaSession Controller
class AudioPlayer {
public:
    using PlatformLoadFn     = std::function<void(const std::string& stream_url, const MediaMetadata& meta)>;
    using PlatformBoolFn     = std::function<void(bool)>;
    using PlatformSeekFn     = std::function<void(float)>;
    using PlatformMetadataFn = std::function<void(const MediaMetadata&, const PlaybackState&)>;
    using PlatformListDevFn  = std::function<std::vector<AudioOutputDevice>()>;
    using PlatformSetDevFn   = std::function<bool(const std::string& device_id)>;
    using PlatformVolFn      = std::function<void(float volume)>;

    static AudioPlayer& instance() {
        static AudioPlayer inst{};
        return inst;
    }

    void set_platform_bridge(PlatformLoadFn on_load,
                             PlatformBoolFn on_play_pause,
                             PlatformSeekFn on_seek,
                             PlatformMetadataFn on_media_session_update) {
        on_load_ = std::move(on_load);
        on_play_pause_ = std::move(on_play_pause);
        on_seek_ = std::move(on_seek);
        on_media_session_ = std::move(on_media_session_update);
        // New platform host / MediaPlayer instance has no stream loaded yet
        native_loaded_ = false;
        state_.is_playing = false;
        state_.is_buffering = false;
    }

    [[nodiscard]] bool is_native_loaded() const noexcept { return native_loaded_; }

    void stop_and_clear_session() {
        native_loaded_ = false;
        state_.is_playing = false;
        state_.is_buffering = false;
        if (on_play_pause_) on_play_pause_(false);
        state_stream_.add(state_);
    }

    void prepare_buffering(const MediaMetadata& meta) {
        meta_ = meta;
        state_.is_playing = false;
        state_.is_buffering = true;
        state_.position_sec = 0.0f;
        state_.duration_sec = meta.duration_sec;
        if (on_load_) on_load_("", meta);
        sync_media_session();
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    void load_and_play(const std::string& stream_url, const MediaMetadata& meta) {
        meta_ = meta;
        state_.position_sec = 0.0f;
        state_.duration_sec = meta.duration_sec;
        native_loaded_ = !stream_url.empty();
        if (on_load_) {
            // Native audio bridge drives real start once cached/prepared — keep timer halted while buffering!
            state_.is_playing = false;
            state_.is_buffering = true;
            on_load_(stream_url, meta);
        } else {
            state_.is_playing = true;
            state_.is_buffering = false;
        }
        sync_media_session();
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    void toggle_play_pause() {
        if (state_.is_buffering) return; // Don't race timer while audio is still caching
        state_.is_playing = !state_.is_playing;
        if (on_play_pause_) on_play_pause_(state_.is_playing);
        sync_media_session();
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    void set_playing(bool playing) {
        if (state_.is_buffering || state_.is_playing == playing) return;
        state_.is_playing = playing;
        if (on_play_pause_) on_play_pause_(state_.is_playing);
        sync_media_session();
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    void seek(float pos_sec) {
        state_.position_sec = std::clamp(pos_sec, 0.0f, std::max(1.0f, state_.duration_sec));
        if (on_seek_) on_seek_(state_.position_sec);
        sync_media_session();
        state_stream_.add(state_);
    }

    void set_device_bridge(PlatformListDevFn on_list_devices,
                           PlatformSetDevFn on_set_device,
                           PlatformVolFn on_set_volume) {
        on_list_devices_ = std::move(on_list_devices);
        on_set_device_ = std::move(on_set_device);
        on_set_volume_ = std::move(on_set_volume);
        if (on_set_volume_) on_set_volume_(state_.volume);
    }

    [[nodiscard]] std::vector<AudioOutputDevice> list_output_devices() const {
        if (on_list_devices_) return on_list_devices_();
        return {AudioOutputDevice{.id = "default", .name = "System Default", .is_default = true, .is_active = true}};
    }

    bool set_output_device(const std::string& device_id) {
        if (device_id.empty()) return false;
        if (on_set_device_ ? !on_set_device_(device_id) : device_id != "default") return false;
        active_device_id_ = device_id;
        if (on_state_changed_) on_state_changed_();
        return true;
    }

    [[nodiscard]] const std::string& active_output_device_id() const noexcept { return active_device_id_; }

    void set_volume(float vol) {
        state_.volume = std::clamp(vol, 0.0f, 1.0f);
        if (on_set_volume_) on_set_volume_(state_.volume);
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    // Advances playback clock smoothly ONLY when real audio is playing (halted while buffering/caching!)
    bool tick(float dt_sec) {
        if (state_.is_buffering || !state_.is_playing || state_.duration_sec <= 5.0f) return false;
        state_.position_sec += dt_sec;
        if (state_.position_sec >= state_.duration_sec) {
            state_.position_sec = 0.0f;
            state_.is_playing = false;
            if (on_track_complete_) on_track_complete_();
        }
        return true;
    }

    void sync_native_state(float pos_sec, float dur_sec, bool playing) {
        bool state_flipped = (state_.is_playing != playing) || state_.is_buffering;
        if (dur_sec > 1.0f) state_.duration_sec = dur_sec;
        if (pos_sec >= 0.0f) state_.position_sec = pos_sec;
        state_.is_playing = playing;
        state_.is_buffering = false;
        if (state_flipped) sync_media_session();
        state_stream_.add(state_);
        if (on_state_changed_) on_state_changed_();
    }

    void sync_native_position(float pos_sec) {
        if (!state_.is_buffering && state_.is_playing && pos_sec >= 0.0f) {
            state_.position_sec = pos_sec;
        }
    }

    void set_buffering(bool buffering) {
        state_.is_buffering = buffering;
        if (buffering) state_.is_playing = false;
        if (on_state_changed_) on_state_changed_();
    }

    void set_on_state_changed(std::function<void()> cb) {
        on_state_changed_ = std::move(cb);
    }

    // Native OS MediaSession / Lockscreen / Bluetooth remote transport callbacks!
    void set_remote_transport_handlers(std::function<void()> on_toggle,
                                       std::function<void()> on_next,
                                       std::function<void()> on_prev,
                                       std::function<void(float)> on_seek) {
        remote_toggle_ = std::move(on_toggle);
        remote_next_ = std::move(on_next);
        remote_prev_ = std::move(on_prev);
        remote_seek_ = std::move(on_seek);
    }

    void dispatch_remote_toggle() { if (remote_toggle_) remote_toggle_(); else toggle_play_pause(); }
    void dispatch_remote_play()   { if (!state_.is_playing) dispatch_remote_toggle(); }
    void dispatch_remote_pause()  { if (state_.is_playing) dispatch_remote_toggle(); }
    void dispatch_remote_next()   { if (remote_next_) remote_next_(); }
    void dispatch_remote_prev()   { if (remote_prev_) remote_prev_(); }
    void dispatch_remote_seek(float sec) { if (remote_seek_) remote_seek_(sec); else seek(sec); }

    void set_on_track_complete(std::function<void()> cb) {
        on_track_complete_ = std::move(cb);
    }

    [[nodiscard]] const MediaMetadata& metadata() const noexcept { return meta_; }
    [[nodiscard]] const PlaybackState& state() const noexcept { return state_; }
    [[nodiscard]] StreamController<PlaybackState>& stream() noexcept { return state_stream_; }

private:
    void sync_media_session() {
        if (on_media_session_) on_media_session_(meta_, state_);
    }

    MediaMetadata meta_{};
    PlaybackState state_{};
    bool native_loaded_ = false;
    StreamController<PlaybackState> state_stream_{};
    PlatformLoadFn on_load_{};
    PlatformBoolFn on_play_pause_{};
    PlatformSeekFn on_seek_{};
    PlatformMetadataFn on_media_session_{};
    PlatformListDevFn on_list_devices_{};
    PlatformSetDevFn on_set_device_{};
    PlatformVolFn on_set_volume_{};
    std::string active_device_id_{};
    std::function<void()> on_state_changed_{};
    std::function<void()> on_track_complete_{};
    std::function<void()> remote_toggle_{};
    std::function<void()> remote_next_{};
    std::function<void()> remote_prev_{};
    std::function<void(float)> remote_seek_{};
};

} // namespace pixelzero
