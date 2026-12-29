#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(_WIN32) && defined(PIXELZERO_HAS_GLFW)

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#define GLFW_INCLUDE_NONE
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <audioclient.h>
#include <commdlg.h>
#include <dpapi.h>
#include <dwmapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <objbase.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windows.h>
#include <winhttp.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/runtime.hpp"

#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace pixelzero::platform {

namespace {

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

static HttpRawResponse win32_http_request(const std::string& url,
                                          const std::vector<std::string>& headers,
                                          const std::string* post_body,
                                          long timeout_s) {
    HttpRawResponse out{};
    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) return out;

    HINTERNET hSession = WinHttpOpen(L"Pixel0Desktop/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return out;
    int ms = static_cast<int>((timeout_s > 0 ? timeout_s : 15) * 1000);
    WinHttpSetTimeouts(hSession, ms, ms, ms, ms);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return out; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, post_body ? L"POST" : L"GET", path,
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return out; }

    for (const auto& h : headers) {
        std::wstring wh = utf8_to_wide(h + "\r\n");
        WinHttpAddRequestHeaders(hReq, wh.c_str(), static_cast<DWORD>(wh.size()), WINHTTP_ADDREQ_FLAG_ADD);
    }

    LPVOID body_ptr = post_body ? const_cast<char*>(post_body->data()) : WINHTTP_NO_REQUEST_DATA;
    DWORD body_len = post_body ? static_cast<DWORD>(post_body->size()) : 0;
    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_ptr, body_len, body_len, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, slen = sizeof(status);
        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX)) {
            out.status = static_cast<long>(status);
        }
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            size_t prev = out.body.size();
            out.body.resize(prev + avail);
            DWORD got = 0;
            if (!WinHttpReadData(hReq, out.body.data() + prev, avail, &got)) {
                out.body.resize(prev);
                break;
            }
            out.body.resize(prev + got);
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return out;
}

static std::string wide_to_utf8(const std::wstring& w);

// Pure C++ zero-dependency DASH Fragmented MP4 (ftypdash / moof+mdat) -> ADTS (.aac) remuxer.
// Windows Media Foundation IMFSourceReader returns 0 samples on local ftypdash files, whereas
// ADTS .aac decodes 100% natively on every Windows 10/11 PC with full duration, seeking & audio!
static uint32_t pz_rd32_be(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
static uint64_t pz_rd64_be(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(pz_rd32_be(p)) << 32) | pz_rd32_be(p + 4);
}
static bool remux_dash_m4a_to_adts_file(const std::string& m4a_path, std::string& out_aac_path) {
    std::ifstream ifs(m4a_path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = ifs.tellg();
    if (sz < 24 || sz > 256 * 1024 * 1024) return false;
    std::vector<uint8_t> in(static_cast<size_t>(sz));
    ifs.seekg(0);
    if (!ifs.read(reinterpret_cast<char*>(in.data()), sz)) return false;
    if (std::memcmp(in.data() + 4, "ftyp", 4) != 0) return false;

    // Only remux DASH/fragmented MP4 (contains "dash" brand or a "moof" box)
    bool is_dash = (in.size() >= 12 && std::memcmp(in.data() + 8, "dash", 4) == 0);
    if (!is_dash) {
        size_t scan = 0;
        while (scan + 8 <= in.size()) {
            uint64_t bsz = pz_rd32_be(in.data() + scan);
            size_t hdr = 8;
            if (bsz == 1 && scan + 16 <= in.size()) { bsz = pz_rd64_be(in.data() + scan + 8); hdr = 16; }
            else if (bsz == 0) bsz = in.size() - scan;
            if (bsz < hdr || scan + bsz > in.size()) break;
            if (std::memcmp(in.data() + scan + 4, "moof", 4) == 0) { is_dash = true; break; }
            scan += static_cast<size_t>(bsz);
        }
    }
    if (!is_dash) return false;

    int aot = 2, sr_idx = 4, ch_cfg = 2; // AAC-LC, 44100Hz, Stereo defaults
    std::vector<uint8_t> out;
    out.reserve(in.size());
    std::vector<uint32_t> pending_sizes;

    size_t pos = 0;
    while (pos + 8 <= in.size()) {
        uint64_t bsz = pz_rd32_be(in.data() + pos);
        size_t hdr = 8;
        if (bsz == 1 && pos + 16 <= in.size()) { bsz = pz_rd64_be(in.data() + pos + 8); hdr = 16; }
        else if (bsz == 0) bsz = in.size() - pos;
        if (bsz < hdr || pos + bsz > in.size()) break;
        const uint8_t* tag = in.data() + pos + 4;
        const uint8_t* body = in.data() + pos + hdr;
        size_t blen = static_cast<size_t>(bsz - hdr);

        if (std::memcmp(tag, "moov", 4) == 0) {
            for (size_t i = 0; i + 12 < blen; ++i) {
                if (std::memcmp(body + i, "esds", 4) == 0) {
                    size_t lim = std::min(blen, i + 128);
                    for (size_t j = i + 8; j + 6 < lim; ++j) {
                        if (body[j] == 0x05) {
                            size_t k = j + 1;
                            while (k < lim && (body[k] & 0x80)) ++k;
                            ++k;
                            if (k + 1 < lim) {
                                uint16_t asc = (static_cast<uint16_t>(body[k]) << 8) | body[k + 1];
                                int t_aot = (asc >> 11) & 0x1F;
                                int t_sr = (asc >> 7) & 0x0F;
                                int t_ch = (asc >> 3) & 0x0F;
                                if (t_aot >= 1 && t_aot <= 4 && t_sr <= 12 && t_ch >= 1 && t_ch <= 7) {
                                    aot = t_aot; sr_idx = t_sr; ch_cfg = t_ch;
                                    break;
                                }
                            }
                        }
                    }
                    break;
                }
            }
        } else if (std::memcmp(tag, "moof", 4) == 0) {
            pending_sizes.clear();
            size_t mp = 0;
            while (mp + 8 <= blen) {
                uint32_t msz = pz_rd32_be(body + mp);
                if (msz < 8 || mp + msz > blen) break;
                if (std::memcmp(body + mp + 4, "traf", 4) == 0) {
                    const uint8_t* tb = body + mp + 8;
                    size_t tlen = msz - 8, tp = 0;
                    uint32_t traf_def_sz = 0;
                    while (tp + 8 <= tlen) {
                        uint32_t tsz = pz_rd32_be(tb + tp);
                        if (tsz < 8 || tp + tsz > tlen) break;
                        const uint8_t* x = tb + tp + 8;
                        size_t xl = tsz - 8;
                        if (std::memcmp(tb + tp + 4, "tfhd", 4) == 0 && xl >= 8) {
                            uint32_t fl = pz_rd32_be(x) & 0x00FFFFFFu;
                            size_t o = 8;
                            if (fl & 0x01) o += 8;
                            if (fl & 0x02) o += 4;
                            if (fl & 0x08) o += 4;
                            if ((fl & 0x10) && o + 4 <= xl) traf_def_sz = pz_rd32_be(x + o);
                        } else if (std::memcmp(tb + tp + 4, "trun", 4) == 0 && xl >= 8) {
                            uint32_t fl = pz_rd32_be(x) & 0x00FFFFFFu;
                            uint32_t sc = pz_rd32_be(x + 4);
                            size_t o = 8;
                            if (fl & 0x000001) o += 4;
                            if (fl & 0x000004) o += 4;
                            for (uint32_t i = 0; i < sc; ++i) {
                                uint32_t ssz = traf_def_sz;
                                if (fl & 0x000100) o += 4;
                                if (fl & 0x000200) { if (o + 4 > xl) break; ssz = pz_rd32_be(x + o); o += 4; }
                                if (fl & 0x000400) o += 4;
                                if (fl & 0x000800) o += 4;
                                if (ssz > 0) pending_sizes.push_back(ssz);
                            }
                        }
                        tp += tsz;
                    }
                }
                mp += msz;
            }
        } else if (std::memcmp(tag, "mdat", 4) == 0 && !pending_sizes.empty()) {
            size_t mo = 0;
            for (uint32_t fsz : pending_sizes) {
                if (mo + fsz > blen) break;
                uint32_t full_len = fsz + 7;
                uint8_t adts[7] = {
                    0xFF, 0xF1,
                    static_cast<uint8_t>(((aot - 1) << 6) | (sr_idx << 2) | ((ch_cfg >> 2) & 1)),
                    static_cast<uint8_t>(((ch_cfg & 3) << 6) | ((full_len >> 11) & 3)),
                    static_cast<uint8_t>((full_len >> 3) & 0xFF),
                    static_cast<uint8_t>(((full_len & 7) << 5) | 0x1F),
                    0xFC
                };
                out.insert(out.end(), adts, adts + 7);
                out.insert(out.end(), body + mo, body + mo + fsz);
                mo += fsz;
            }
            pending_sizes.clear();
        }
        pos += static_cast<size_t>(bsz);
    }
    if (out.size() <= 1024) return false;

    out_aac_path = m4a_path + ".aac";
    std::string tmp = out_aac_path + ".part";
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    ofs.close();
    std::error_code ec;
    std::filesystem::rename(tmp, out_aac_path, ec);
    return !ec;
}

// Pure Win32 Native Media Foundation (IMFSourceReader) -> Direct WASAPI (IAudioClient) Audio Engine:
// - Decodes M4A/AAC, MP3, MP4, FLAC, WAV natively via Windows Media Foundation
// - Streams 32-bit float PCM directly to the user-selected WASAPI IMMDevice endpoint
// - Supports live output device switching, zero-latency volume scaling, seeking, and hardware position sync
class Win32AudioEngine {
public:
    static Win32AudioEngine& instance() {
        static Win32AudioEngine eng{};
        return eng;
    }

    std::vector<AudioOutputDevice> list_output_devices() {
        std::vector<AudioOutputDevice> out;
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* enumerator = nullptr;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&enumerator));
        if (FAILED(hr) || !enumerator) {
            return {AudioOutputDevice{.id = "", .name = "System Default", .is_default = true, .is_active = true}};
        }

        std::string default_id;
        IMMDevice* def_dev = nullptr;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &def_dev)) && def_dev) {
            LPWSTR wid = nullptr;
            if (SUCCEEDED(def_dev->GetId(&wid)) && wid) {
                default_id = wide_to_utf8(wid);
                CoTaskMemFree(wid);
            }
            def_dev->Release();
        }

        std::string active_id;
        {
            std::lock_guard<std::mutex> lk(mu_);
            active_id = selected_device_id_.empty() ? default_id : selected_device_id_;
        }

        IMMDeviceCollection* coll = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll)) && coll) {
            UINT count = 0;
            coll->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (FAILED(coll->Item(i, &dev)) || !dev) continue;
                AudioOutputDevice info{};
                LPWSTR wid = nullptr;
                if (SUCCEEDED(dev->GetId(&wid)) && wid) {
                    info.id = wide_to_utf8(wid);
                    CoTaskMemFree(wid);
                }
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                        info.name = wide_to_utf8(pv.pwszVal);
                    }
                    PropVariantClear(&pv);
                    props->Release();
                }
                if (info.name.empty()) info.name = "Audio Output " + std::to_string(i + 1);
                info.is_default = (info.id == default_id);
                info.is_active = (info.id == active_id);
                out.push_back(std::move(info));
                dev->Release();
            }
            coll->Release();
        }
        enumerator->Release();
        if (out.empty()) {
            out.push_back(AudioOutputDevice{.id = "", .name = "System Default", .is_default = true, .is_active = true});
        }
        return out;
    }

    bool set_output_device(const std::string& device_id) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            selected_device_id_ = device_id;
        }
        device_switch_req_.store(true, std::memory_order_release);
        return true;
    }

    void set_volume(float vol) {
        volume_.store(std::clamp(vol, 0.0f, 1.0f), std::memory_order_release);
    }

    void load_and_play(const std::string& stream_url, const MediaMetadata& meta) {
        uint64_t gen = load_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        playing_.store(true, std::memory_order_release);
        pending_seek_sec_.store(-1.0f, std::memory_order_release);
        if (stream_url.empty()) {
            playing_.store(false, std::memory_order_release);
            return;
        }

        // Download/cache on background thread, then stream decoded float PCM directly to WASAPI
        std::thread([this, stream_url, meta, gen]() {
            std::string local_file = stream_url;
            if (stream_url.rfind("http://", 0) == 0 || stream_url.rfind("https://", 0) == 0) {
                std::string cdir = CacheManager::instance().cache_dir();
                if (cdir.empty()) cdir = native::FileSystem::app_cache_dir();
                std::error_code ec;
                std::filesystem::create_directories(cdir + "/audio", ec);
                std::string key = !meta.id.empty() ? meta.id : std::to_string(std::hash<std::string>{}(stream_url));
                std::string ext = (stream_url.find("mime=audio%2Fwebm") != std::string::npos ||
                                   stream_url.find("mime=audio/webm") != std::string::npos) ? ".webm" : ".m4a";
                local_file = cdir + "/audio/" + key + ext;
                if (!std::filesystem::exists(local_file, ec) || std::filesystem::file_size(local_file, ec) < 4096) {
                    std::vector<std::string> base_hdrs;
                    if (!meta.user_agent.empty()) base_hdrs.push_back("User-Agent: " + meta.user_agent);
                    else base_hdrs.push_back("User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64)");

                    // Fast 1.5 MB chunked Range download for YouTube CDN (bypasses single-stream throttling -> <1s!)
                    const bool is_yt_cdn = (stream_url.find("googlevideo.com") != std::string::npos);
                    std::string body_all;
                    if (is_yt_cdn) {
                        constexpr size_t kChunk = 1536 * 1024;
                        size_t offset = 0;
                        for (int part = 0; part < 24; ++part) {
                            if (load_gen_.load(std::memory_order_acquire) != gen) return;
                            auto hdrs = base_hdrs;
                            hdrs.push_back("Range: bytes=" + std::to_string(offset) + "-" + std::to_string(offset + kChunk - 1));
                            auto r = win32_http_request(stream_url, hdrs, nullptr, 15);
                            if (load_gen_.load(std::memory_order_acquire) != gen) return;
                            if (r.status < 200 || r.status >= 300 || r.body.empty()) break;
                            body_all.append(r.body);
                            offset += r.body.size();
                            if (r.body.size() < kChunk) break;
                        }
                    } else {
                        auto r = win32_http_request(stream_url, base_hdrs, nullptr, 20);
                        if (load_gen_.load(std::memory_order_acquire) != gen) return;
                        if (r.status >= 200 && r.status < 300) body_all = std::move(r.body);
                    }

                    if (body_all.size() > 1024) {
                        if (body_all.size() >= 4 &&
                            static_cast<unsigned char>(body_all[0]) == 0x1A &&
                            static_cast<unsigned char>(body_all[1]) == 0x45) {
                            local_file = cdir + "/audio/" + key + ".webm";
                        } else if (body_all.size() >= 8 && body_all.compare(4, 4, "ftyp") == 0) {
                            local_file = cdir + "/audio/" + key + ".m4a";
                        }
                        std::string tmp = local_file + ".part";
                        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
                        if (ofs) {
                            ofs.write(body_all.data(), static_cast<std::streamsize>(body_all.size()));
                            ofs.close();
                            std::filesystem::rename(tmp, local_file, ec);
                        }
                    } else {
                        AudioPlayer::instance().sync_native_state(0.0f, meta.duration_sec > 1.0f ? meta.duration_sec : 180.0f, false);
                        return;
                    }
                }
            }
            if (load_gen_.load(std::memory_order_acquire) != gen) return;
            stream_file_to_wasapi(local_file, meta, gen);
        }).detach();
    }

    void set_playing(bool playing) {
        playing_.store(playing, std::memory_order_release);
    }

    void seek(float pos_sec) {
        pending_seek_sec_.store(std::max(0.0f, pos_sec), std::memory_order_release);
    }

private:
    void stream_file_to_wasapi(const std::string& file_path, const MediaMetadata& meta, uint64_t gen) {
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HRESULT mf_hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(mf_hr)) {
            AudioPlayer::instance().sync_native_state(0.0f, meta.duration_sec > 1.0f ? meta.duration_sec : 180.0f, false);
            return;
        }

        float resume_pos_sec = 0.0f;
        float track_dur = meta.duration_sec > 1.0f ? meta.duration_sec : 180.0f;
        bool finished_naturally = false;
        uint64_t total_frames_rendered = 0;

        // If this is a YouTube DASH fragmented MP4 (ftypdash), transparently remux to native ADTS .aac once (<10ms)
        std::string play_path = file_path;
        {
            std::error_code ec;
            std::string cached_aac = file_path + ".aac";
            if (std::filesystem::exists(cached_aac, ec) && std::filesystem::file_size(cached_aac, ec) > 4096) {
                play_path = cached_aac;
            } else {
                std::string remuxed;
                if (remux_dash_m4a_to_adts_file(file_path, remuxed)) {
                    play_path = remuxed;
                }
            }
        }

        while (load_gen_.load(std::memory_order_acquire) == gen && !finished_naturally) {
            device_switch_req_.store(false, std::memory_order_release);

            // 1. Open selected WASAPI output endpoint (or system default)
            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* device = nullptr;
            IAudioClient* audio_client = nullptr;
            IAudioRenderClient* render_client = nullptr;
            WAVEFORMATEX* mix_fmt = nullptr;
            IMFSourceReader* reader = nullptr;

            auto cleanup = [&]() {
                if (audio_client) { audio_client->Stop(); audio_client->Release(); audio_client = nullptr; }
                if (render_client) { render_client->Release(); render_client = nullptr; }
                if (mix_fmt) { CoTaskMemFree(mix_fmt); mix_fmt = nullptr; }
                if (reader) { reader->Release(); reader = nullptr; }
                if (device) { device->Release(); device = nullptr; }
                if (enumerator) { enumerator->Release(); enumerator = nullptr; }
            };

            // 1. Open local audio file with Media Foundation IMFSourceReader FIRST so we know its native sample rate/channels!
            std::wstring wpath = utf8_to_wide(play_path);
            if (FAILED(MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &reader)) || !reader) {
                cleanup();
                break;
            }
            (void)reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
            (void)reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

            // Query true duration
            PROPVARIANT dur_var;
            PropVariantInit(&dur_var);
            if (SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &dur_var)) &&
                (dur_var.vt == VT_I8 || dur_var.vt == VT_UI8)) {
                float d = static_cast<float>(dur_var.uhVal.QuadPart) / 10'000'000.0f;
                if (d > 1.0f) track_dur = d;
            }
            PropVariantClear(&dur_var);

            // Request decoded 32-bit IEEE float PCM at the file's NATIVE sample rate & channel count!
            // (Forcing a different sample rate on IMFSourceReader fails with MF_E_TOPO_CODEC_NOT_FOUND on 44.1kHz AAC -> 48kHz USB DAC!)
            IMFMediaType* partial_type = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&partial_type)) && partial_type) {
                partial_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                partial_type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
                HRESULT st_hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, partial_type);
                partial_type->Release();
                if (FAILED(st_hr)) {
                    cleanup();
                    break;
                }
            }

            // Read back the decoder's ACTUAL sample rate, channels, and bits-per-sample
            IMFMediaType* actual_type = nullptr;
            if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &actual_type)) || !actual_type) {
                cleanup();
                break;
            }
            UINT32 sample_rate = 44100;
            UINT32 channels = 2;
            UINT32 bits_per_sample = 32;
            (void)actual_type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sample_rate);
            (void)actual_type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
            (void)actual_type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits_per_sample);
            actual_type->Release();
            if (sample_rate == 0) sample_rate = 44100;
            if (channels == 0) channels = 2;
            const uint32_t frame_bytes = channels * (bits_per_sample / 8);

            // 2. Open selected WASAPI output endpoint (or system default) & let WASAPI AUTOCONVERTPCM resample 44.1k -> 48k natively!
            if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator) {
                cleanup();
                break;
            }
            std::string want_dev;
            {
                std::lock_guard<std::mutex> lk(mu_);
                want_dev = selected_device_id_;
            }
            if (!want_dev.empty()) {
                std::wstring wdev = utf8_to_wide(want_dev);
                (void)enumerator->GetDevice(wdev.c_str(), &device);
            }
            if (!device) {
                (void)enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
            }
            if (!device || FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&audio_client))) || !audio_client) {
                cleanup();
                break;
            }

            WAVEFORMATEX out_fmt{};
            out_fmt.wFormatTag = (bits_per_sample == 32) ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
            out_fmt.nChannels = static_cast<WORD>(channels);
            out_fmt.nSamplesPerSec = sample_rate;
            out_fmt.wBitsPerSample = static_cast<WORD>(bits_per_sample);
            out_fmt.nBlockAlign = static_cast<WORD>(frame_bytes);
            out_fmt.nAvgBytesPerSec = sample_rate * frame_bytes;
            out_fmt.cbSize = 0;

            constexpr DWORD kAutoConvert = 0x80000000u | 0x08000000u; // AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | SRC_DEFAULT_QUALITY
            HRESULT init_hr = audio_client->Initialize(
                AUDCLNT_SHAREMODE_SHARED, kAutoConvert, 1'000'000, 0, &out_fmt, nullptr);
            UINT32 buf_frames = 0;
            if (FAILED(init_hr) ||
                FAILED(audio_client->GetBufferSize(&buf_frames)) || buf_frames == 0 ||
                FAILED(audio_client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render_client))) || !render_client) {
                cleanup();
                break;
            }

            if (resume_pos_sec > 0.1f) {
                PROPVARIANT pos_var;
                PropVariantInit(&pos_var);
                pos_var.vt = VT_I8;
                pos_var.hVal.QuadPart = static_cast<LONGLONG>(resume_pos_sec * 10'000'000.0f);
                (void)reader->SetCurrentPosition(GUID_NULL, pos_var);
                PropVariantClear(&pos_var);
            }

            if (FAILED(audio_client->Start())) {
                cleanup();
                break;
            }
            bool wasapi_running = true;
            AudioPlayer::instance().sync_native_state(resume_pos_sec, track_dur, playing_.load(std::memory_order_acquire));

            // 3. Real-time PCM decode -> volume scale -> WASAPI render loop
            std::vector<float> pcm_scratch;
            while (load_gen_.load(std::memory_order_acquire) == gen &&
                   !device_switch_req_.load(std::memory_order_acquire)) {
                // Handle pause/resume cleanly
                if (!playing_.load(std::memory_order_acquire)) {
                    if (wasapi_running) {
                        audio_client->Stop();
                        wasapi_running = false;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    continue;
                }
                if (!wasapi_running) {
                    audio_client->Start();
                    wasapi_running = true;
                }

                // Handle seek request
                float seek_t = pending_seek_sec_.exchange(-1.0f, std::memory_order_acq_rel);
                if (seek_t >= 0.0f) {
                    PROPVARIANT pos_var;
                    PropVariantInit(&pos_var);
                    pos_var.vt = VT_I8;
                    pos_var.hVal.QuadPart = static_cast<LONGLONG>(seek_t * 10'000'000.0f);
                    if (SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, pos_var))) {
                        audio_client->Stop();
                        audio_client->Reset();
                        audio_client->Start();
                        resume_pos_sec = seek_t;
                        AudioPlayer::instance().sync_native_position(seek_t);
                    }
                    PropVariantClear(&pos_var);
                }

                DWORD flags = 0;
                LONGLONG ts_100ns = 0;
                IMFSample* sample = nullptr;
                HRESULT rhr = reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts_100ns, &sample);
                if (FAILED(rhr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                    if (sample) sample->Release();
                    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) finished_naturally = true;
                    break;
                }
                if (!sample) continue;

                resume_pos_sec = static_cast<float>(std::max<LONGLONG>(0, ts_100ns)) / 10'000'000.0f;
                AudioPlayer::instance().sync_native_position(resume_pos_sec);

                IMFMediaBuffer* buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    BYTE* raw = nullptr;
                    DWORD raw_len = 0;
                    if (SUCCEEDED(buf->Lock(&raw, nullptr, &raw_len)) && raw && raw_len >= frame_bytes) {
                        size_t total_frames = raw_len / frame_bytes;
                        pcm_scratch.resize(total_frames * channels);
                        std::memcpy(pcm_scratch.data(), raw, total_frames * frame_bytes);
                        buf->Unlock();

                        size_t offset_frames = 0;
                        while (offset_frames < total_frames &&
                               load_gen_.load(std::memory_order_acquire) == gen &&
                               !device_switch_req_.load(std::memory_order_acquire)) {
                            if (!playing_.load(std::memory_order_acquire)) {
                                if (wasapi_running) { audio_client->Stop(); wasapi_running = false; }
                                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                                continue;
                            }
                            if (!wasapi_running) { audio_client->Start(); wasapi_running = true; }
                            if (pending_seek_sec_.load(std::memory_order_acquire) >= 0.0f) break;

                            UINT32 padding = 0;
                            if (FAILED(audio_client->GetCurrentPadding(&padding))) break;
                            UINT32 avail = (buf_frames > padding) ? (buf_frames - padding) : 0;
                            if (avail == 0) {
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                continue;
                            }
                            UINT32 chunk = static_cast<UINT32>(std::min<size_t>(avail, total_frames - offset_frames));
                            BYTE* dst = nullptr;
                            if (SUCCEEDED(render_client->GetBuffer(chunk, &dst)) && dst) {
                                float vol = volume_.load(std::memory_order_acquire);
                                const float* src = pcm_scratch.data() + offset_frames * channels;
                                float* out_f = reinterpret_cast<float*>(dst);
                                size_t n_samp = static_cast<size_t>(chunk) * channels;
                                for (size_t i = 0; i < n_samp; ++i) {
                                    out_f[i] = src[i] * vol;
                                }
                                render_client->ReleaseBuffer(chunk, 0);
                                offset_frames += chunk;
                                total_frames_rendered += chunk;
                            } else {
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            }
                        }
                    } else {
                        buf->Unlock();
                    }
                    buf->Release();
                }
                sample->Release();
            }

            cleanup();
            if (!device_switch_req_.load(std::memory_order_acquire)) break;
        }

        MFShutdown();
        // NEVER auto-skip on 0-frame decode errors — only advance to next track after real audio finished playing!
        if (finished_naturally && total_frames_rendered > 0 && resume_pos_sec > 2.0f &&
            load_gen_.load(std::memory_order_acquire) == gen) {
            AudioPlayer::instance().dispatch_remote_next();
        } else if (load_gen_.load(std::memory_order_acquire) == gen) {
            AudioPlayer::instance().sync_native_state(resume_pos_sec, track_dur, false);
        }
    }

    std::mutex mu_;
    std::atomic<uint64_t> load_gen_{0};
    std::atomic<bool> playing_{false};
    std::atomic<float> volume_{0.85f};
    std::atomic<float> pending_seek_sec_{-1.0f};
    std::atomic<bool> device_switch_req_{false};
    std::string selected_device_id_{};
};

static void init_win32_desktop_audio_once() {
    static bool done = false;
    if (done) return;
    done = true;

    AudioPlayer::instance().set_platform_bridge(
        [](const std::string& stream_url, const MediaMetadata& meta) {
            Win32AudioEngine::instance().load_and_play(stream_url, meta);
        },
        [](bool playing) {
            Win32AudioEngine::instance().set_playing(playing);
        },
        [](float pos_sec) {
            Win32AudioEngine::instance().seek(pos_sec);
        },
        [](const MediaMetadata&, const PlaybackState&) {}
    );
    AudioPlayer::instance().set_device_bridge(
        []() { return Win32AudioEngine::instance().list_output_devices(); },
        [](const std::string& id) { return Win32AudioEngine::instance().set_output_device(id); },
        [](float vol) { Win32AudioEngine::instance().set_volume(vol); }
    );
}

static std::optional<DecodedImage> win32_decode_image_rgba(const std::string& path) {
    if (path.empty()) return std::nullopt;
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) return std::nullopt;

    std::wstring wpath = utf8_to_wide(path);
    IWICBitmapDecoder* decoder = nullptr;
    hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) {
        factory->Release();
        return std::nullopt;
    }

    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        decoder->Release();
        factory->Release();
        return std::nullopt;
    }

    IWICFormatConverter* conv = nullptr;
    hr = factory->CreateFormatConverter(&conv);
    std::optional<DecodedImage> result{};
    if (SUCCEEDED(hr) && conv) {
        hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                              WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (SUCCEEDED(hr)) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                DecodedImage img{};
                img.width = static_cast<uint32_t>(w);
                img.height = static_cast<uint32_t>(h);
                img.rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(img.rgba.size()), img.rgba.data()))) {
                    detail::detect_content_crop(img);
                    result = std::move(img);
                }
            }
        }
        conv->Release();
    }
    frame->Release();
    decoder->Release();
    factory->Release();
    return result;
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// Native Win32 Media Foundation Video Engine (HTTP/HTTPS MP4, HLS .m3u8 & local files -> BGRA8 GPU + waveOut audio)
struct Win32HlsSegment {
    std::string url{};
    float start_sec = 0.0f;
    float duration_sec = 0.0f;
};

static bool is_hls_uri(const std::string& uri) {
    std::string low = uri;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.find(".m3u8") != std::string::npos;
}

static std::string resolve_hls_url(const std::string& base, const std::string& rel) {
    if (rel.rfind("http://", 0) == 0 || rel.rfind("https://", 0) == 0) return rel;
    if (!rel.empty() && rel[0] == '/') {
        size_t scheme = base.find("://");
        if (scheme != std::string::npos) {
            size_t slash = base.find('/', scheme + 3);
            std::string origin = (slash != std::string::npos) ? base.substr(0, slash) : base;
            return origin + rel;
        }
    }
    size_t q = base.find('?');
    std::string clean = (q != std::string::npos) ? base.substr(0, q) : base;
    size_t last_slash = clean.rfind('/');
    if (last_slash != std::string::npos) {
        return clean.substr(0, last_slash + 1) + rel;
    }
    return rel;
}

static bool parse_win32_hls(const std::string& playlist_url,
                            std::vector<Win32HlsSegment>& out_segs,
                            std::string& out_init_url,
                            float& out_total_dur,
                            bool& out_is_live,
                            int depth = 0) {
    if (depth > 3) return false;
    auto resp = win32_http_request(playlist_url, {}, nullptr, 15);
    if (resp.status < 200 || resp.status >= 300 || resp.body.empty()) return false;

    std::istringstream iss(resp.body);
    std::string line;
    bool is_master = false;
    long best_bw = -1;
    std::string best_variant{};
    long pending_bw = -1;
    float pending_dur = -1.0f;
    bool has_endlist = false;
    float accum = 0.0f;

    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("#EXT-X-STREAM-INF:", 0) == 0) {
            is_master = true;
            pending_bw = 0;
            size_t pos = line.find("BANDWIDTH=");
            if (pos != std::string::npos) {
                pending_bw = std::strtol(line.c_str() + pos + 10, nullptr, 10);
            }
            continue;
        }
        if (is_master && pending_bw >= 0 && line[0] != '#') {
            // Prefer highest variant up to 6 Mbps (smooth 1080p) or highest available
            if (best_variant.empty() ||
                (pending_bw > best_bw && pending_bw <= 6000000) ||
                (best_bw > 6000000 && pending_bw < best_bw)) {
                best_bw = pending_bw;
                best_variant = resolve_hls_url(playlist_url, line);
            }
            pending_bw = -1;
            continue;
        }
        if (line.rfind("#EXT-X-MAP:", 0) == 0) {
            size_t u = line.find("URI=\"");
            if (u != std::string::npos) {
                size_t e = line.find('"', u + 5);
                if (e != std::string::npos) {
                    out_init_url = resolve_hls_url(playlist_url, line.substr(u + 5, e - (u + 5)));
                }
            }
            continue;
        }
        if (line.rfind("#EXTINF:", 0) == 0) {
            pending_dur = std::strtof(line.c_str() + 8, nullptr);
            if (pending_dur < 0.0f) pending_dur = 0.0f;
            continue;
        }
        if (line.rfind("#EXT-X-ENDLIST", 0) == 0) {
            has_endlist = true;
            continue;
        }
        if (line[0] != '#' && pending_dur >= 0.0f) {
            out_segs.push_back(Win32HlsSegment{
                .url = resolve_hls_url(playlist_url, line),
                .start_sec = accum,
                .duration_sec = pending_dur
            });
            accum += pending_dur;
            pending_dur = -1.0f;
        }
    }

    if (is_master && !best_variant.empty()) {
        out_segs.clear();
        out_init_url.clear();
        return parse_win32_hls(best_variant, out_segs, out_init_url, out_total_dur, out_is_live, depth + 1);
    }
    out_total_dur = accum;
    out_is_live = !has_endlist;
    return !out_segs.empty();
}

class Win32VideoEngine {
public:
    static Win32VideoEngine& instance() {
        static Win32VideoEngine inst{};
        return inst;
    }

    ~Win32VideoEngine() { stop(); }

    void load(const std::string& uri, VideoSourceKind /*kind*/, bool autoplay) {
        stop();
        uint64_t gen = ++gen_;
        playing_.store(autoplay, std::memory_order_release);
        seek_req_.store(-1.0f, std::memory_order_release);
        stop_flag_.store(false, std::memory_order_release);
        worker_ = std::thread([this, uri, gen]() { worker_loop(uri, gen); });
    }

    void set_playing(bool p) { playing_.store(p, std::memory_order_release); }
    void seek(float sec) { seek_req_.store(std::max(0.0f, sec), std::memory_order_release); }
    void set_volume(float v) { volume_.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_release); }
    void set_muted(bool m) { muted_.store(m, std::memory_order_release); }
    void set_looping(bool l) { looping_.store(l, std::memory_order_release); }
    void set_rate(float r) { rate_.store(std::clamp(r, 0.25f, 3.0f), std::memory_order_release); }

    void stop() {
        ++gen_;
        stop_flag_.store(true, std::memory_order_release);
        if (worker_.joinable()) worker_.join();
    }

private:
    void worker_loop(const std::string& uri, uint64_t gen) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);

        if (is_hls_uri(uri)) {
            worker_loop_hls(uri, gen);
            MFShutdown();
            CoUninitialize();
            return;
        }

        IMFAttributes* attrs = nullptr;
        IMFSourceReader* reader = nullptr;
        std::wstring wuri = utf8_to_wide(uri);
        if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
            attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        HRESULT hr = MFCreateSourceReaderFromURL(wuri.c_str(), attrs, &reader);
        if (attrs) attrs->Release();
        if (FAILED(hr) || !reader) {
            VideoPlayer::instance().report_error("Win32 Media Foundation could not open video");
            MFShutdown();
            CoUninitialize();
            return;
        }

        // Discover actual video & audio stream indices so ReadSample(ANY_STREAM) can feed both cleanly
        DWORD video_stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        DWORD audio_stream = UINT32_MAX;
        for (DWORD s = 0; s < 16; ++s) {
            IMFMediaType* nmt = nullptr;
            HRESULT nhr = reader->GetNativeMediaType(s, 0, &nmt);
            if (FAILED(nhr) || !nmt) {
                if (nhr == static_cast<HRESULT>(0xC00D36B3L)) break;
                continue;
            }
            GUID major{};
            if (SUCCEEDED(nmt->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
                if (major == MFMediaType_Video && video_stream == static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM)) {
                    video_stream = s;
                } else if (major == MFMediaType_Audio && audio_stream == UINT32_MAX) {
                    audio_stream = s;
                }
            }
            nmt->Release();
        }

        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(video_stream, TRUE);

        IMFMediaType* out_type = nullptr;
        if (SUCCEEDED(MFCreateMediaType(&out_type)) && out_type) {
            out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            reader->SetCurrentMediaType(video_stream, nullptr, out_type);
            out_type->Release();
        }

        // Configure audio stream -> 16-bit PCM + native Win32 waveOut audio output
        HWAVEOUT hwo = nullptr;
        struct WaveSlot {
            WAVEHDR hdr{};
            std::vector<uint8_t> pcm{};
            bool prepared = false;
        };
        std::vector<WaveSlot> wave_slots(24);
        auto flush_waveout = [&]() {
            if (!hwo) return;
            waveOutReset(hwo);
            for (auto& sl : wave_slots) {
                if (sl.prepared) {
                    waveOutUnprepareHeader(hwo, &sl.hdr, sizeof(WAVEHDR));
                    sl.prepared = false;
                }
            }
        };

        if (audio_stream != UINT32_MAX) {
            IMFMediaType* aout = nullptr;
            bool audio_ok = false;
            if (SUCCEEDED(MFCreateMediaType(&aout)) && aout) {
                aout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                aout->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                aout->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                if (SUCCEEDED(reader->SetCurrentMediaType(audio_stream, nullptr, aout))) {
                    reader->SetStreamSelection(audio_stream, TRUE);
                    IMFMediaType* act = nullptr;
                    if (SUCCEEDED(reader->GetCurrentMediaType(audio_stream, &act)) && act) {
                        UINT32 ch = 2, sr = 48000, bps = 16;
                        act->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                        act->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                        act->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bps);
                        act->Release();
                        if (ch >= 1 && ch <= 8 && sr >= 8000 && sr <= 192000 && bps == 16) {
                            WAVEFORMATEX wfx{};
                            wfx.wFormatTag = WAVE_FORMAT_PCM;
                            wfx.nChannels = static_cast<WORD>(ch);
                            wfx.nSamplesPerSec = sr;
                            wfx.wBitsPerSample = 16;
                            wfx.nBlockAlign = static_cast<WORD>(ch * 2u);
                            wfx.nAvgBytesPerSec = sr * wfx.nBlockAlign;
                            if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
                                audio_ok = true;
                            } else {
                                hwo = nullptr;
                            }
                        }
                    }
                }
                aout->Release();
            }
            if (!audio_ok) {
                reader->SetStreamSelection(audio_stream, FALSE);
                audio_stream = UINT32_MAX;
            }
        }

        uint32_t vw = 0, vh = 0;
        uint32_t coded_w = 0, coded_h = 0;
        float fps = 30.0f;
        float dur_sec = 0.0f;
        LONG default_stride = 0;
        bool is_nv12 = false;

        auto refresh_media_type = [&]() {
            IMFMediaType* ct = nullptr;
            if (SUCCEEDED(reader->GetCurrentMediaType(video_stream, &ct)) && ct) {
                UINT32 fw = 0, fh = 0;
                if (SUCCEEDED(MFGetAttributeSize(ct, MF_MT_FRAME_SIZE, &fw, &fh)) && fw > 0 && fh > 0) {
                    coded_w = fw;
                    coded_h = fh;
                    vw = fw;
                    vh = fh;
                }
                MFVideoArea area{};
                UINT32 area_sz = 0;
                if (SUCCEEDED(ct->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &area_sz)) &&
                    area_sz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                    vw = static_cast<uint32_t>(area.Area.cx);
                    vh = static_cast<uint32_t>(area.Area.cy);
                }
                UINT32 fn = 30, fd = 1;
                if (SUCCEEDED(MFGetAttributeRatio(ct, MF_MT_FRAME_RATE, &fn, &fd)) && fd > 0 && fn > 0) {
                    fps = static_cast<float>(fn) / static_cast<float>(fd);
                }
                GUID subtype{};
                if (SUCCEEDED(ct->GetGUID(MF_MT_SUBTYPE, &subtype))) {
                    is_nv12 = (subtype == MFVideoFormat_NV12);
                }
                UINT32 raw_stride = 0;
                if (SUCCEEDED(ct->GetUINT32(MF_MT_DEFAULT_STRIDE, &raw_stride)) && raw_stride != 0) {
                    default_stride = static_cast<LONG>(raw_stride);
                } else {
                    default_stride = is_nv12 ? static_cast<LONG>(coded_w) : static_cast<LONG>(coded_w * 4u);
                }
                ct->Release();
            }
        };
        refresh_media_type();

        PROPVARIANT pv{};
        PropVariantInit(&pv);
        if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &pv))) {
            if (pv.vt == VT_UI8) dur_sec = static_cast<float>(pv.uhVal.QuadPart) / 1e7f;
            else if (pv.vt == VT_I8) dur_sec = static_cast<float>(pv.hVal.QuadPart) / 1e7f;
        }
        PropVariantClear(&pv);

        VideoPlayer::instance().update_playback_metrics(
            playing_.load(), false, dur_sec <= 0.0f, 0.0f, dur_sec, dur_sec, vw, vh, fps);

        auto base_wall_tp = std::chrono::steady_clock::now();
        double base_pts_sec = -1.0;
        double last_video_pts = -1.0;
        float last_rate = rate_.load(std::memory_order_acquire);
        float last_pos = 0.0f;
        float seek_target_sec = -1.0f;
        bool wave_paused = false;

        while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
            float req_seek = seek_req_.exchange(-1.0f, std::memory_order_acq_rel);
            if (req_seek >= 0.0f) {
                flush_waveout();
                PROPVARIANT spv{};
                spv.vt = VT_I8;
                spv.hVal.QuadPart = static_cast<LONGLONG>(req_seek * 1e7);
                reader->SetCurrentPosition(GUID_NULL, spv);
                seek_target_sec = req_seek;
                last_pos = req_seek;
                base_pts_sec = -1.0;
                last_video_pts = -1.0;
                base_wall_tp = std::chrono::steady_clock::now();
            }

            if (!playing_.load(std::memory_order_acquire)) {
                if (hwo && !wave_paused) {
                    waveOutPause(hwo);
                    wave_paused = true;
                }
                VideoPlayer::instance().update_playback_metrics(false, false, dur_sec <= 0.0f, last_pos, dur_sec, dur_sec, vw, vh, fps);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                base_pts_sec = -1.0;
                base_wall_tp = std::chrono::steady_clock::now();
                continue;
            }
            if (hwo && wave_paused) {
                waveOutRestart(hwo);
                wave_paused = false;
            }

            DWORD actual_stream = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample* sample = nullptr;
            const DWORD read_stream = (audio_stream != UINT32_MAX)
                ? static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM)
                : video_stream;
            hr = reader->ReadSample(read_stream, 0, &actual_stream, &flags, &ts, &sample);
            if (FAILED(hr)) break;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                if (actual_stream == video_stream) refresh_media_type();
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (sample) sample->Release();
                if (actual_stream == video_stream || audio_stream == UINT32_MAX) {
                    if (looping_.load(std::memory_order_acquire)) {
                        flush_waveout();
                        PROPVARIANT spv{};
                        spv.vt = VT_I8;
                        spv.hVal.QuadPart = 0;
                        reader->SetCurrentPosition(GUID_NULL, spv);
                        last_pos = 0.0f;
                        base_pts_sec = -1.0;
                        last_video_pts = -1.0;
                        continue;
                    }
                    playing_.store(false, std::memory_order_release);
                    VideoPlayer::instance().update_playback_metrics(false, false, dur_sec <= 0.0f, dur_sec, dur_sec, dur_sec, vw, vh, fps);
                }
                continue;
            }
            if (!sample) continue;

            double pts_sec = std::max(0.0, static_cast<double>(ts) / 1e7);

            // Handle decoded PCM audio samples -> submit to Win32 waveOut immediately
            if (audio_stream != UINT32_MAX && actual_stream == audio_stream) {
                if (seek_target_sec >= 0.0f && pts_sec + 0.04 < static_cast<double>(seek_target_sec)) {
                    sample->Release();
                    continue;
                }
                if (hwo) {
                    IMFMediaBuffer* abuf = nullptr;
                    if (SUCCEEDED(sample->ConvertToContiguousBuffer(&abuf)) && abuf) {
                        BYTE* ap = nullptr;
                        DWORD alen = 0;
                        if (SUCCEEDED(abuf->Lock(&ap, nullptr, &alen)) && ap && alen > 0) {
                            // Reclaim any finished slots and find a free slot
                            WaveSlot* chosen = nullptr;
                            for (int attempt = 0; attempt < 40 && !chosen && !stop_flag_.load(std::memory_order_acquire); ++attempt) {
                                for (auto& sl : wave_slots) {
                                    if (sl.prepared && (sl.hdr.dwFlags & WHDR_DONE)) {
                                        waveOutUnprepareHeader(hwo, &sl.hdr, sizeof(WAVEHDR));
                                        sl.prepared = false;
                                    }
                                    if (!sl.prepared && !chosen) chosen = &sl;
                                }
                                if (!chosen) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            }
                            if (chosen) {
                                chosen->pcm.resize(alen);
                                std::memcpy(chosen->pcm.data(), ap, alen);
                                float gain = muted_.load(std::memory_order_acquire)
                                    ? 0.0f
                                    : volume_.load(std::memory_order_acquire);
                                if (gain <= 0.001f) {
                                    std::memset(chosen->pcm.data(), 0, alen);
                                } else if (gain < 0.999f) {
                                    auto* s16 = reinterpret_cast<int16_t*>(chosen->pcm.data());
                                    size_t n = alen / 2u;
                                    for (size_t i = 0; i < n; ++i) {
                                        s16[i] = static_cast<int16_t>(static_cast<float>(s16[i]) * gain);
                                    }
                                }
                                std::memset(&chosen->hdr, 0, sizeof(WAVEHDR));
                                chosen->hdr.lpData = reinterpret_cast<LPSTR>(chosen->pcm.data());
                                chosen->hdr.dwBufferLength = alen;
                                if (waveOutPrepareHeader(hwo, &chosen->hdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                                    chosen->prepared = true;
                                    waveOutWrite(hwo, &chosen->hdr, sizeof(WAVEHDR));
                                }
                            }
                            abuf->Unlock();
                        }
                        abuf->Release();
                    }
                }
                sample->Release();
                continue;
            }

            if (actual_stream != video_stream) {
                sample->Release();
                continue;
            }

            // After a keyframe seek, decode forward and drop pre-target frames until reaching seek_target_sec
            if (seek_target_sec >= 0.0f) {
                if (pts_sec + 0.04 < static_cast<double>(seek_target_sec)) {
                    sample->Release();
                    continue;
                }
                seek_target_sec = -1.0f;
                base_pts_sec = pts_sec;
                last_video_pts = pts_sec;
                base_wall_tp = std::chrono::steady_clock::now();
            }

            // Smooth PTS-based presentation pacing (no 2s cutoff bug, no burst catch-up!)
            float cur_rate = std::max(0.25f, rate_.load(std::memory_order_acquire));
            bool discontinuity = (last_video_pts >= 0.0 && std::abs(pts_sec - last_video_pts) > 1.5);
            if (base_pts_sec < 0.0 || std::abs(cur_rate - last_rate) > 0.01f || discontinuity) {
                base_pts_sec = pts_sec;
                base_wall_tp = std::chrono::steady_clock::now();
                last_rate = cur_rate;
            } else {
                double target_wall_sec = (pts_sec - base_pts_sec) / static_cast<double>(cur_rate);
                auto target_tp = base_wall_tp + std::chrono::microseconds(static_cast<int64_t>(target_wall_sec * 1e6));
                auto now = std::chrono::steady_clock::now();
                double delta_sec = std::chrono::duration<double>(target_tp - now).count();
                if (delta_sec < -0.35) {
                    // Network or decode stall: re-anchor cleanly so playback never bursts fast-forward!
                    base_pts_sec = pts_sec;
                    base_wall_tp = now;
                } else if (delta_sec > 0.0 && delta_sec < 1.5) {
                    while (std::chrono::steady_clock::now() < target_tp) {
                        if (stop_flag_.load(std::memory_order_acquire) ||
                            !playing_.load(std::memory_order_acquire) ||
                            seek_req_.load(std::memory_order_acquire) >= 0.0f) {
                            break;
                        }
                        auto rem = target_tp - std::chrono::steady_clock::now();
                        if (rem > std::chrono::milliseconds(8)) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(6));
                        } else if (rem > std::chrono::microseconds(0)) {
                            std::this_thread::sleep_for(rem);
                        }
                    }
                }
            }
            last_video_pts = pts_sec;

            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                IMF2DBuffer* buf2d = nullptr;
                BYTE* scan0 = nullptr;
                LONG pitch = default_stride;
                bool locked2d = false;
                DWORD cur_len = 0;
                if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&buf2d))) && buf2d) {
                    if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) {
                        locked2d = true;
                    } else {
                        buf2d->Release();
                        buf2d = nullptr;
                    }
                }
                if (!locked2d) {
                    if (SUCCEEDED(buf->Lock(&scan0, nullptr, &cur_len)) && scan0) {
                        if (!is_nv12 && coded_h > 0 && cur_len > 0) {
                            LONG inferred = static_cast<LONG>(cur_len / coded_h);
                            if (inferred >= static_cast<LONG>(vw * 4u) &&
                                static_cast<size_t>(std::abs(pitch)) * coded_h != cur_len) {
                                pitch = (pitch < 0) ? -inferred : inferred;
                            }
                        }
                        if (pitch < 0) {
                            // Bottom-up buffer starts at last row when using Lock()
                            scan0 += static_cast<size_t>(coded_h - 1) * static_cast<size_t>(-pitch);
                        }
                    } else {
                        scan0 = nullptr;
                    }
                }
                if (scan0 && vw > 0 && vh > 0) {
                    const size_t row_bytes = static_cast<size_t>(vw) * 4u;
                    const size_t need = row_bytes * static_cast<size_t>(vh);
                    auto frame_buf = std::make_shared<std::vector<uint8_t>>(need);
                    if (is_nv12) {
                        const intptr_t y_stride = (pitch != 0) ? static_cast<intptr_t>(std::abs(pitch)) : static_cast<intptr_t>(coded_w);
                        const uint8_t* y_plane = reinterpret_cast<const uint8_t*>(scan0);
                        const uint8_t* uv_plane = y_plane + static_cast<size_t>(y_stride) * coded_h;
                        uint8_t* dst = frame_buf->data();
                        for (uint32_t y = 0; y < vh; ++y) {
                            const uint8_t* yr = y_plane + static_cast<size_t>(y) * y_stride;
                            const uint8_t* uvr = uv_plane + static_cast<size_t>(y >> 1) * y_stride;
                            uint8_t* dr = dst + static_cast<size_t>(y) * row_bytes;
                            for (uint32_t x = 0; x < vw; ++x) {
                                int Y = static_cast<int>(yr[x]) - 16;
                                int U = static_cast<int>(uvr[(x & ~1u)]) - 128;
                                int V = static_cast<int>(uvr[(x & ~1u) + 1u]) - 128;
                                int C = Y * 298;
                                int R = (C + 409 * V + 128) >> 8;
                                int G = (C - 100 * U - 208 * V + 128) >> 8;
                                int B = (C + 516 * U + 128) >> 8;
                                dr[x * 4u + 0u] = static_cast<uint8_t>(std::clamp(B, 0, 255));
                                dr[x * 4u + 1u] = static_cast<uint8_t>(std::clamp(G, 0, 255));
                                dr[x * 4u + 2u] = static_cast<uint8_t>(std::clamp(R, 0, 255));
                                dr[x * 4u + 3u] = 255;
                            }
                        }
                    } else if (pitch == static_cast<LONG>(row_bytes)) {
                        std::memcpy(frame_buf->data(), scan0, need);
                    } else {
                        for (uint32_t y = 0; y < vh; ++y) {
                            const uint8_t* row = reinterpret_cast<const uint8_t*>(
                                scan0 + static_cast<intptr_t>(y) * static_cast<intptr_t>(pitch));
                            std::memcpy(frame_buf->data() + static_cast<size_t>(y) * row_bytes, row, row_bytes);
                        }
                    }
                    VideoPlayer::instance().push_frame_shared(std::move(frame_buf), vw, vh, VideoPixelFormat::BGRA8);
                }
                if (locked2d && buf2d) {
                    buf2d->Unlock2D();
                    buf2d->Release();
                } else if (scan0) {
                    buf->Unlock();
                }
                buf->Release();
            }
            sample->Release();

            last_pos = static_cast<float>(pts_sec);
            VideoPlayer::instance().update_playback_metrics(true, false, dur_sec <= 0.0f, last_pos, dur_sec, dur_sec, vw, vh, fps);
        }

        flush_waveout();
        if (hwo) {
            waveOutClose(hwo);
            hwo = nullptr;
        }
        reader->Release();
        MFShutdown();
        CoUninitialize();
    }

    void worker_loop_hls(const std::string& uri, uint64_t gen) {
        std::vector<Win32HlsSegment> segs;
        std::string init_url;
        float total_dur = 0.0f;
        bool is_live = false;
        if (!parse_win32_hls(uri, segs, init_url, total_dur, is_live) || segs.empty()) {
            VideoPlayer::instance().report_error("Could not load HLS playlist");
            return;
        }

        std::string init_bytes;
        if (!init_url.empty()) {
            auto r = win32_http_request(init_url, {}, nullptr, 15);
            if (r.status >= 200 && r.status < 300) init_bytes = std::move(r.body);
        }

        std::error_code ec;
        std::filesystem::path tmp_dir = std::filesystem::temp_directory_path(ec) /
            ("pixelzero_hls_" + std::to_string(gen));
        std::filesystem::create_directories(tmp_dir, ec);

        auto download_seg = [tmp_dir, init_bytes](size_t idx, const std::string& seg_url) -> std::string {
            auto r = win32_http_request(seg_url, {}, nullptr, 15);
            if (r.status < 200 || r.status >= 300 || r.body.empty()) return {};
            std::string ext = ".ts";
            if (!init_bytes.empty() || seg_url.find(".m4s") != std::string::npos || seg_url.find(".mp4") != std::string::npos) {
                ext = ".mp4";
            }
            auto p = tmp_dir / ("seg_" + std::to_string(idx) + ext);
            std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
            if (!ofs) return {};
            if (!init_bytes.empty()) ofs.write(init_bytes.data(), static_cast<std::streamsize>(init_bytes.size()));
            ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            ofs.close();
            return p.string();
        };

        HWAVEOUT hwo = nullptr;
        UINT32 hwo_ch = 0, hwo_sr = 0;
        struct WaveSlot {
            WAVEHDR hdr{};
            std::vector<uint8_t> pcm{};
            bool prepared = false;
        };
        std::vector<WaveSlot> wave_slots(24);
        auto flush_waveout = [&]() {
            if (!hwo) return;
            waveOutReset(hwo);
            for (auto& sl : wave_slots) {
                if (sl.prepared) {
                    waveOutUnprepareHeader(hwo, &sl.hdr, sizeof(WAVEHDR));
                    sl.prepared = false;
                }
            }
        };

        size_t seg_idx = 0;
        float pending_local_seek = -1.0f;
        uint32_t vw = 0, vh = 0;
        float fps = 30.0f;
        float last_global_pos = 0.0f;
        bool wave_paused = false;

        std::future<std::string> prefetch_fut;
        size_t prefetch_idx = SIZE_MAX;

        VideoPlayer::instance().update_playback_metrics(
            playing_.load(), true, is_live, 0.0f, total_dur, 0.0f, 0, 0, 30.0f);

        while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
            if (seg_idx >= segs.size()) {
                if (looping_.load(std::memory_order_acquire)) {
                    flush_waveout();
                    seg_idx = 0;
                    pending_local_seek = -1.0f;
                    continue;
                }
                playing_.store(false, std::memory_order_release);
                VideoPlayer::instance().update_playback_metrics(false, false, is_live, total_dur, total_dur, total_dur, vw, vh, fps);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                float req = seek_req_.exchange(-1.0f, std::memory_order_acq_rel);
                if (req >= 0.0f) {
                    flush_waveout();
                    seg_idx = 0;
                    for (size_t i = 0; i < segs.size(); ++i) {
                        if (req >= segs[i].start_sec) seg_idx = i;
                    }
                    pending_local_seek = std::max(0.0f, req - segs[seg_idx].start_sec);
                    playing_.store(true, std::memory_order_release);
                }
                continue;
            }

            std::string seg_path;
            if (prefetch_idx == seg_idx && prefetch_fut.valid()) {
                seg_path = prefetch_fut.get();
                prefetch_idx = SIZE_MAX;
            } else {
                seg_path = download_seg(seg_idx, segs[seg_idx].url);
            }
            if (stop_flag_.load(std::memory_order_acquire) || gen != gen_.load(std::memory_order_acquire)) break;
            if (seg_path.empty()) {
                ++seg_idx;
                continue;
            }

            // Prefetch next segment in background while decoding current segment
            if (seg_idx + 1 < segs.size() && prefetch_idx != seg_idx + 1) {
                prefetch_idx = seg_idx + 1;
                prefetch_fut = std::async(std::launch::async, download_seg, seg_idx + 1, segs[seg_idx + 1].url);
            }

            IMFAttributes* attrs = nullptr;
            IMFSourceReader* reader = nullptr;
            if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
                attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            }
            std::wstring wpath = utf8_to_wide(seg_path);
            HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), attrs, &reader);
            if (attrs) attrs->Release();
            if (FAILED(hr) || !reader) {
                std::filesystem::remove(seg_path, ec);
                ++seg_idx;
                continue;
            }

            DWORD video_stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
            DWORD audio_stream = UINT32_MAX;
            for (DWORD s = 0; s < 16; ++s) {
                IMFMediaType* nmt = nullptr;
                HRESULT nhr = reader->GetNativeMediaType(s, 0, &nmt);
                if (FAILED(nhr) || !nmt) {
                    if (nhr == static_cast<HRESULT>(0xC00D36B3L)) break;
                    continue;
                }
                GUID major{};
                if (SUCCEEDED(nmt->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
                    if (major == MFMediaType_Video && video_stream == static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM)) {
                        video_stream = s;
                    } else if (major == MFMediaType_Audio && audio_stream == UINT32_MAX) {
                        audio_stream = s;
                    }
                }
                nmt->Release();
            }

            reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
            reader->SetStreamSelection(video_stream, TRUE);
            IMFMediaType* out_type = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&out_type)) && out_type) {
                out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
                reader->SetCurrentMediaType(video_stream, nullptr, out_type);
                out_type->Release();
            }

            if (audio_stream != UINT32_MAX) {
                IMFMediaType* aout = nullptr;
                bool aok = false;
                if (SUCCEEDED(MFCreateMediaType(&aout)) && aout) {
                    aout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    aout->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                    aout->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    if (SUCCEEDED(reader->SetCurrentMediaType(audio_stream, nullptr, aout))) {
                        reader->SetStreamSelection(audio_stream, TRUE);
                        IMFMediaType* act = nullptr;
                        if (SUCCEEDED(reader->GetCurrentMediaType(audio_stream, &act)) && act) {
                            UINT32 ch = 2, sr = 48000, bps = 16;
                            act->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                            act->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                            act->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bps);
                            act->Release();
                            if (ch >= 1 && ch <= 8 && sr >= 8000 && sr <= 192000 && bps == 16) {
                                if (!hwo || hwo_ch != ch || hwo_sr != sr) {
                                    flush_waveout();
                                    if (hwo) { waveOutClose(hwo); hwo = nullptr; }
                                    WAVEFORMATEX wfx{};
                                    wfx.wFormatTag = WAVE_FORMAT_PCM;
                                    wfx.nChannels = static_cast<WORD>(ch);
                                    wfx.nSamplesPerSec = sr;
                                    wfx.wBitsPerSample = 16;
                                    wfx.nBlockAlign = static_cast<WORD>(ch * 2u);
                                    wfx.nAvgBytesPerSec = sr * wfx.nBlockAlign;
                                    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
                                        hwo_ch = ch; hwo_sr = sr; aok = true;
                                    }
                                } else {
                                    aok = true;
                                }
                            }
                        }
                    }
                    aout->Release();
                }
                if (!aok) {
                    reader->SetStreamSelection(audio_stream, FALSE);
                    audio_stream = UINT32_MAX;
                }
            }

            uint32_t coded_w = 0, coded_h = 0;
            LONG default_stride = 0;
            bool is_nv12 = false;
            auto refresh_mt = [&]() {
                IMFMediaType* ct = nullptr;
                if (SUCCEEDED(reader->GetCurrentMediaType(video_stream, &ct)) && ct) {
                    UINT32 fw = 0, fh = 0;
                    if (SUCCEEDED(MFGetAttributeSize(ct, MF_MT_FRAME_SIZE, &fw, &fh)) && fw > 0 && fh > 0) {
                        coded_w = fw; coded_h = fh; vw = fw; vh = fh;
                    }
                    MFVideoArea area{}; UINT32 asz = 0;
                    if (SUCCEEDED(ct->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &asz)) &&
                        asz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                        vw = static_cast<uint32_t>(area.Area.cx);
                        vh = static_cast<uint32_t>(area.Area.cy);
                    }
                    UINT32 fn = 30, fd = 1;
                    if (SUCCEEDED(MFGetAttributeRatio(ct, MF_MT_FRAME_RATE, &fn, &fd)) && fd > 0 && fn > 0) {
                        fps = static_cast<float>(fn) / static_cast<float>(fd);
                    }
                    GUID sub{};
                    if (SUCCEEDED(ct->GetGUID(MF_MT_SUBTYPE, &sub))) is_nv12 = (sub == MFVideoFormat_NV12);
                    UINT32 rs = 0;
                    if (SUCCEEDED(ct->GetUINT32(MF_MT_DEFAULT_STRIDE, &rs)) && rs != 0) default_stride = static_cast<LONG>(rs);
                    else default_stride = is_nv12 ? static_cast<LONG>(coded_w) : static_cast<LONG>(coded_w * 4u);
                    ct->Release();
                }
            };
            refresh_mt();

            double seg_base_pts = -1.0;
            double base_pts_sec = -1.0;
            double last_video_pts = -1.0;
            auto base_wall_tp = std::chrono::steady_clock::now();
            float last_rate = rate_.load(std::memory_order_acquire);
            bool jumped = false;

            while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
                float req_seek = seek_req_.exchange(-1.0f, std::memory_order_acq_rel);
                if (req_seek >= 0.0f) {
                    flush_waveout();
                    size_t target_seg = 0;
                    for (size_t i = 0; i < segs.size(); ++i) {
                        if (req_seek >= segs[i].start_sec) target_seg = i;
                    }
                    seg_idx = target_seg;
                    pending_local_seek = std::max(0.0f, req_seek - segs[target_seg].start_sec);
                    jumped = true;
                    break;
                }

                if (!playing_.load(std::memory_order_acquire)) {
                    if (hwo && !wave_paused) { waveOutPause(hwo); wave_paused = true; }
                    VideoPlayer::instance().update_playback_metrics(false, false, is_live, last_global_pos, total_dur,
                        std::min(total_dur, segs[seg_idx].start_sec + segs[seg_idx].duration_sec), vw, vh, fps);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    base_pts_sec = -1.0;
                    base_wall_tp = std::chrono::steady_clock::now();
                    continue;
                }
                if (hwo && wave_paused) { waveOutRestart(hwo); wave_paused = false; }

                DWORD actual_stream = 0, flags = 0;
                LONGLONG ts = 0;
                IMFSample* sample = nullptr;
                const DWORD rstream = (audio_stream != UINT32_MAX)
                    ? static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM) : video_stream;
                hr = reader->ReadSample(rstream, 0, &actual_stream, &flags, &ts, &sample);
                if (FAILED(hr)) break;
                if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                    if (actual_stream == video_stream) refresh_mt();
                }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                    if (sample) sample->Release();
                    if (actual_stream == video_stream || audio_stream == UINT32_MAX) break;
                    continue;
                }
                if (!sample) continue;

                double raw_pts = std::max(0.0, static_cast<double>(ts) / 1e7);
                if (seg_base_pts < 0.0) seg_base_pts = raw_pts;
                double local_pts = std::max(0.0, raw_pts - seg_base_pts);

                if (audio_stream != UINT32_MAX && actual_stream == audio_stream) {
                    if (pending_local_seek >= 0.0f && local_pts + 0.04 < static_cast<double>(pending_local_seek)) {
                        sample->Release(); continue;
                    }
                    if (hwo) {
                        IMFMediaBuffer* abuf = nullptr;
                        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&abuf)) && abuf) {
                            BYTE* ap = nullptr; DWORD alen = 0;
                            if (SUCCEEDED(abuf->Lock(&ap, nullptr, &alen)) && ap && alen > 0) {
                                WaveSlot* chosen = nullptr;
                                for (int att = 0; att < 40 && !chosen && !stop_flag_.load(std::memory_order_acquire); ++att) {
                                    for (auto& sl : wave_slots) {
                                        if (sl.prepared && (sl.hdr.dwFlags & WHDR_DONE)) {
                                            waveOutUnprepareHeader(hwo, &sl.hdr, sizeof(WAVEHDR));
                                            sl.prepared = false;
                                        }
                                        if (!sl.prepared && !chosen) chosen = &sl;
                                    }
                                    if (!chosen) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                }
                                if (chosen) {
                                    chosen->pcm.resize(alen);
                                    std::memcpy(chosen->pcm.data(), ap, alen);
                                    float gain = muted_.load(std::memory_order_acquire) ? 0.0f : volume_.load(std::memory_order_acquire);
                                    if (gain <= 0.001f) std::memset(chosen->pcm.data(), 0, alen);
                                    else if (gain < 0.999f) {
                                        auto* s16 = reinterpret_cast<int16_t*>(chosen->pcm.data());
                                        for (size_t i = 0; i < alen / 2u; ++i) s16[i] = static_cast<int16_t>(static_cast<float>(s16[i]) * gain);
                                    }
                                    std::memset(&chosen->hdr, 0, sizeof(WAVEHDR));
                                    chosen->hdr.lpData = reinterpret_cast<LPSTR>(chosen->pcm.data());
                                    chosen->hdr.dwBufferLength = alen;
                                    if (waveOutPrepareHeader(hwo, &chosen->hdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                                        chosen->prepared = true;
                                        waveOutWrite(hwo, &chosen->hdr, sizeof(WAVEHDR));
                                    }
                                }
                                abuf->Unlock();
                            }
                            abuf->Release();
                        }
                    }
                    sample->Release();
                    continue;
                }

                if (actual_stream != video_stream) { sample->Release(); continue; }
                if (pending_local_seek >= 0.0f) {
                    if (local_pts + 0.04 < static_cast<double>(pending_local_seek)) {
                        sample->Release(); continue;
                    }
                    pending_local_seek = -1.0f;
                    base_pts_sec = local_pts;
                    last_video_pts = local_pts;
                    base_wall_tp = std::chrono::steady_clock::now();
                }

                float cur_rate = std::max(0.25f, rate_.load(std::memory_order_acquire));
                bool disc = (last_video_pts >= 0.0 && std::abs(local_pts - last_video_pts) > 1.5);
                if (base_pts_sec < 0.0 || std::abs(cur_rate - last_rate) > 0.01f || disc) {
                    base_pts_sec = local_pts;
                    base_wall_tp = std::chrono::steady_clock::now();
                    last_rate = cur_rate;
                } else {
                    double target_wall = (local_pts - base_pts_sec) / static_cast<double>(cur_rate);
                    auto target_tp = base_wall_tp + std::chrono::microseconds(static_cast<int64_t>(target_wall * 1e6));
                    auto now = std::chrono::steady_clock::now();
                    double delta = std::chrono::duration<double>(target_tp - now).count();
                    if (delta < -0.35) {
                        base_pts_sec = local_pts;
                        base_wall_tp = now;
                    } else if (delta > 0.0 && delta < 1.5) {
                        while (std::chrono::steady_clock::now() < target_tp) {
                            if (stop_flag_.load(std::memory_order_acquire) || !playing_.load(std::memory_order_acquire) ||
                                seek_req_.load(std::memory_order_acquire) >= 0.0f) break;
                            auto rem = target_tp - std::chrono::steady_clock::now();
                            if (rem > std::chrono::milliseconds(8)) std::this_thread::sleep_for(std::chrono::milliseconds(6));
                            else if (rem > std::chrono::microseconds(0)) std::this_thread::sleep_for(rem);
                        }
                    }
                }
                last_video_pts = local_pts;

                IMFMediaBuffer* buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    IMF2DBuffer* buf2d = nullptr;
                    BYTE* scan0 = nullptr;
                    LONG pitch = default_stride;
                    bool locked2d = false;
                    DWORD cur_len = 0;
                    if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&buf2d))) && buf2d) {
                        if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) locked2d = true;
                        else { buf2d->Release(); buf2d = nullptr; }
                    }
                    if (!locked2d) {
                        if (SUCCEEDED(buf->Lock(&scan0, nullptr, &cur_len)) && scan0) {
                            if (!is_nv12 && coded_h > 0 && cur_len > 0) {
                                LONG inf = static_cast<LONG>(cur_len / coded_h);
                                if (inf >= static_cast<LONG>(vw * 4u) && static_cast<size_t>(std::abs(pitch)) * coded_h != cur_len) {
                                    pitch = (pitch < 0) ? -inf : inf;
                                }
                            }
                            if (pitch < 0) scan0 += static_cast<size_t>(coded_h - 1) * static_cast<size_t>(-pitch);
                        } else scan0 = nullptr;
                    }
                    if (scan0 && vw > 0 && vh > 0) {
                        const size_t row_bytes = static_cast<size_t>(vw) * 4u;
                        const size_t need = row_bytes * static_cast<size_t>(vh);
                        auto frame_buf = std::make_shared<std::vector<uint8_t>>(need);
                        if (is_nv12) {
                            const intptr_t ys = (pitch != 0) ? static_cast<intptr_t>(std::abs(pitch)) : static_cast<intptr_t>(coded_w);
                            const uint8_t* yp = reinterpret_cast<const uint8_t*>(scan0);
                            const uint8_t* uvp = yp + static_cast<size_t>(ys) * coded_h;
                            uint8_t* dst = frame_buf->data();
                            for (uint32_t y = 0; y < vh; ++y) {
                                const uint8_t* yr = yp + static_cast<size_t>(y) * ys;
                                const uint8_t* uvr = uvp + static_cast<size_t>(y >> 1) * ys;
                                uint8_t* dr = dst + static_cast<size_t>(y) * row_bytes;
                                for (uint32_t x = 0; x < vw; ++x) {
                                    int Y = static_cast<int>(yr[x]) - 16;
                                    int U = static_cast<int>(uvr[(x & ~1u)]) - 128;
                                    int V = static_cast<int>(uvr[(x & ~1u) + 1u]) - 128;
                                    int C = Y * 298;
                                    dr[x * 4u + 0u] = static_cast<uint8_t>(std::clamp((C + 516 * U + 128) >> 8, 0, 255));
                                    dr[x * 4u + 1u] = static_cast<uint8_t>(std::clamp((C - 100 * U - 208 * V + 128) >> 8, 0, 255));
                                    dr[x * 4u + 2u] = static_cast<uint8_t>(std::clamp((C + 409 * V + 128) >> 8, 0, 255));
                                    dr[x * 4u + 3u] = 255;
                                }
                            }
                        } else if (pitch == static_cast<LONG>(row_bytes)) {
                            std::memcpy(frame_buf->data(), scan0, need);
                        } else {
                            for (uint32_t y = 0; y < vh; ++y) {
                                const uint8_t* row = reinterpret_cast<const uint8_t*>(scan0 + static_cast<intptr_t>(y) * static_cast<intptr_t>(pitch));
                                std::memcpy(frame_buf->data() + static_cast<size_t>(y) * row_bytes, row, row_bytes);
                            }
                        }
                        VideoPlayer::instance().push_frame_shared(std::move(frame_buf), vw, vh, VideoPixelFormat::BGRA8);
                    }
                    if (locked2d && buf2d) { buf2d->Unlock2D(); buf2d->Release(); }
                    else if (scan0) buf->Unlock();
                    buf->Release();
                }
                sample->Release();

                last_global_pos = std::min(total_dur, segs[seg_idx].start_sec + static_cast<float>(local_pts));
                VideoPlayer::instance().update_playback_metrics(
                    playing_.load(std::memory_order_acquire), false, is_live,
                    last_global_pos, total_dur,
                    std::min(total_dur, segs[seg_idx].start_sec + segs[seg_idx].duration_sec),
                    vw, vh, fps);
            }

            reader->Release();
            std::filesystem::remove(seg_path, ec);
            if (!jumped) ++seg_idx;
        }

        if (prefetch_fut.valid()) {
            std::string p = prefetch_fut.get();
            if (!p.empty()) std::filesystem::remove(p, ec);
        }
        flush_waveout();
        if (hwo) { waveOutClose(hwo); hwo = nullptr; }
        std::filesystem::remove_all(tmp_dir, ec);
    }

    std::atomic<uint64_t> gen_{0};
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> playing_{false};
    std::atomic<bool> muted_{false};
    std::atomic<bool> looping_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<float> rate_{1.0f};
    std::atomic<float> seek_req_{-1.0f};
    std::thread worker_;
};

// Native Win32 System Tray (Shell_NotifyIconW + TrackPopupMenu right-click context menu)
class Win32TrayHost {
public:
    static Win32TrayHost& instance() {
        static Win32TrayHost inst{};
        return inst;
    }

    Status configure(const std::string& tooltip,
                     const std::vector<TrayMenuItem>& items,
                     std::function<void()> on_activate) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            tooltip_ = tooltip;
            items_ = items;
            on_activate_ = std::move(on_activate);
        }
        if (visible_.load(std::memory_order_acquire)) {
            update_tip_on_tray();
        }
        return Status::Ok();
    }

    Status show() {
        ensure_hwnd();
        if (!hwnd_) return Status::Internal("Failed to create tray message window");
        if (visible_.exchange(true, std::memory_order_acq_rel)) {
            update_tip_on_tray();
            return Status::Ok();
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1001;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_APP + 42;
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        nid.hIcon = LoadIconW(hinst, L"IDI_ICON1");
        if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512)); // IDI_APPLICATION
        std::wstring wtip;
        {
            std::lock_guard<std::mutex> lk(mu_);
            wtip = utf8_to_wide(tooltip_.empty() ? "Pixel0 App" : tooltip_);
        }
        wcsncpy_s(nid.szTip, wtip.c_str(), _TRUNCATE);
        if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
            visible_.store(false, std::memory_order_release);
            return Status::Internal("Shell_NotifyIconW(NIM_ADD) failed");
        }
        return Status::Ok();
    }

    void hide() {
        if (!visible_.exchange(false, std::memory_order_acq_rel)) return;
        if (!hwnd_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1001;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }

    [[nodiscard]] bool is_visible() const noexcept {
        return visible_.load(std::memory_order_acquire);
    }

    Status show_notification(const std::string& title, const std::string& body) {
        if (!hwnd_ || !visible_.load(std::memory_order_acquire)) {
            return Status::Unsupported("Tray icon not active for Win32 notification");
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1001;
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = NIIF_INFO;
        std::wstring wt = utf8_to_wide(title.empty() ? "Notification" : title);
        std::wstring wb = utf8_to_wide(body);
        wcsncpy_s(nid.szInfoTitle, wt.c_str(), _TRUNCATE);
        wcsncpy_s(nid.szInfo, wb.c_str(), _TRUNCATE);
        return Shell_NotifyIconW(NIM_MODIFY, &nid) ? Status::Ok() : Status::Internal("Shell_NotifyIconW NIF_INFO failed");
    }

private:
    static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_APP + 42) {
            auto ev = LOWORD(lp);
            if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
                SystemTray::trigger_activate();
                return 0;
            }
            if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                Win32TrayHost::instance().show_context_menu(hwnd);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void ensure_hwnd() {
        if (hwnd_) return;
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = &Win32TrayHost::tray_wnd_proc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"Pixel0TrayMsgWnd";
        RegisterClassW(&wc);
        hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hinst, nullptr);
    }

    void update_tip_on_tray() {
        if (!hwnd_ || !visible_.load(std::memory_order_acquire)) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1001;
        nid.uFlags = NIF_TIP;
        std::wstring wtip;
        {
            std::lock_guard<std::mutex> lk(mu_);
            wtip = utf8_to_wide(tooltip_.empty() ? "Pixel0 App" : tooltip_);
        }
        wcsncpy_s(nid.szTip, wtip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void show_context_menu(HWND hwnd) {
        std::vector<TrayMenuItem> copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            copy = items_;
        }
        if (copy.empty()) return;
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        for (size_t i = 0; i < copy.size(); ++i) {
            if (copy[i].is_separator) {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            } else {
                UINT flags = MF_STRING | (copy[i].enabled ? MF_ENABLED : MF_GRAYED);
                std::wstring wlabel = utf8_to_wide(copy[i].label);
                AppendMenuW(menu, flags, static_cast<UINT_PTR>(i + 1), wlabel.c_str());
            }
        }
        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
        if (chosen >= 1 && chosen <= copy.size()) {
            const auto& item = copy[chosen - 1];
            if (!item.id.empty()) {
                SystemTray::trigger_menu_item(item.id);
            } else if (item.on_click) {
                item.on_click();
            }
        }
    }

    std::mutex mu_;
    std::string tooltip_;
    std::vector<TrayMenuItem> items_;
    std::function<void()> on_activate_;
    std::atomic<bool> visible_{false};
    HWND hwnd_ = nullptr;
};

static void init_win32_native_modules_once() {
    static bool done = false;
    if (done) return;
    done = true;

    // 0. Native System Tray (Shell_NotifyIconW + Right-Click Context Menu)
    SystemTray::set_backend({
        .configure = [](const std::string& tip, const std::vector<TrayMenuItem>& items, std::function<void()> on_act) {
            return Win32TrayHost::instance().configure(tip, items, std::move(on_act));
        },
        .show = []() { return Win32TrayHost::instance().show(); },
        .hide = []() { Win32TrayHost::instance().hide(); },
        .is_visible = []() { return Win32TrayHost::instance().is_visible(); }
    });

    // 0b. Native Win32 Media Foundation VideoPlayer backend
    VideoPlayer::instance().set_platform_bridge({
        .load = [](const std::string& uri, VideoSourceKind kind, bool autoplay) {
            Win32VideoEngine::instance().load(uri, kind, autoplay);
        },
        .set_playing = [](bool p) { Win32VideoEngine::instance().set_playing(p); },
        .seek = [](float sec) { Win32VideoEngine::instance().seek(sec); },
        .set_volume = [](float v) { Win32VideoEngine::instance().set_volume(v); },
        .set_muted = [](bool m) { Win32VideoEngine::instance().set_muted(m); },
        .set_looping = [](bool l) { Win32VideoEngine::instance().set_looping(l); },
        .set_playback_rate = [](float r) { Win32VideoEngine::instance().set_rate(r); },
        .stop = []() { Win32VideoEngine::instance().stop(); }
    });

    // 1. Clipboard (Win32 CF_UNICODETEXT)
    native::Clipboard::set_backend({
        .set_text = [](const std::string& text) -> Status {
            if (!OpenClipboard(nullptr)) return Status::Internal("OpenClipboard failed");
            EmptyClipboard();
            std::wstring w = utf8_to_wide(text);
            HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
            if (!hmem) { CloseClipboard(); return Status::Internal("GlobalAlloc failed"); }
            auto* dst = static_cast<wchar_t*>(GlobalLock(hmem));
            if (dst) {
                std::memcpy(dst, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
                GlobalUnlock(hmem);
            }
            SetClipboardData(CF_UNICODETEXT, hmem);
            CloseClipboard();
            return Status::Ok();
        },
        .get_text = []() -> Result<std::string> {
            if (!OpenClipboard(nullptr)) return Err<std::string>(Status::Internal("OpenClipboard failed"));
            HANDLE h = GetClipboardData(CF_UNICODETEXT);
            std::string out;
            if (h) {
                auto* src = static_cast<const wchar_t*>(GlobalLock(h));
                if (src) { out = wide_to_utf8(std::wstring(src)); GlobalUnlock(h); }
            }
            CloseClipboard();
            return out;
        }
    });

    // 2. UrlLauncher (Win32 ShellExecuteW)
    native::UrlLauncher::set_handler([](const std::string& url) -> Status {
        std::wstring w = utf8_to_wide(url);
        auto rc = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        return rc > 32 ? Status::Ok() : Status::Internal("ShellExecuteW failed");
    });

    // 3. SystemTheme (Windows Registry AppsUseLightTheme)
    native::SystemTheme::set_provider([]() -> native::SystemThemeMode {
        DWORD val = 0, sz = sizeof(val);
        if (RegGetValueW(HKEY_CURRENT_USER,
                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
            return (val == 1) ? native::SystemThemeMode::Light : native::SystemThemeMode::Dark;
        }
        return native::SystemThemeMode::Dark;
    });

    // 4. SecureStorage (Windows DPAPI CryptProtectData / CryptUnprotectData in persistent %LOCALAPPDATA%\Pixel0\data\secure)
    native::SecureStorage::set_backend({
        .write = [](const std::string& key, const std::string& value) -> Status {
            std::error_code ec;
            auto dir = std::filesystem::path(native::FileSystem::app_data_dir()) / "secure";
            std::filesystem::create_directories(dir, ec);
            DATA_BLOB in{static_cast<DWORD>(value.size()), reinterpret_cast<BYTE*>(const_cast<char*>(value.data()))};
            DATA_BLOB out{};
            if (!CryptProtectData(&in, L"Pixel0", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
                return Status::Internal("CryptProtectData failed");
            }
            std::string fname = std::to_string(std::hash<std::string>{}(key)) + ".dpapi";
            std::ofstream ofs(dir / fname, std::ios::binary | std::ios::trunc);
            if (ofs) ofs.write(reinterpret_cast<const char*>(out.pbData), static_cast<std::streamsize>(out.cbData));
            LocalFree(out.pbData);
            return ofs.good() ? Status::Ok() : Status::Internal("Failed writing secure blob");
        },
        .read = [](const std::string& key) -> Result<std::string> {
            auto path = std::filesystem::path(native::FileSystem::app_data_dir()) / "secure" / (std::to_string(std::hash<std::string>{}(key)) + ".dpapi");
            auto bytes = native::FileSystem::read_bytes(path.generic_string());
            if (!bytes.has_value()) return Err<std::string>(bytes.error());
            DATA_BLOB in{static_cast<DWORD>(bytes->size()), bytes->data()};
            DATA_BLOB out{};
            if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
                return Err<std::string>(Status::Internal("CryptUnprotectData failed"));
            }
            std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
            LocalFree(out.pbData);
            return plain;
        },
        .remove = [](const std::string& key) -> Status {
            std::error_code ec;
            auto path = std::filesystem::path(native::FileSystem::app_data_dir()) / "secure" / (std::to_string(std::hash<std::string>{}(key)) + ".dpapi");
            std::filesystem::remove(path, ec);
            return Status::Ok();
        }
    });

    // 4b. Notifications (Win32 tray balloon/toast via Shell_NotifyIconW NIF_INFO)
    native::Notifications::set_backend({
        .show = [](const native::LocalNotification& n) -> Status {
            return Win32TrayHost::instance().show_notification(n.title, n.body);
        }
    });

    // 5. FilePicker (Win32 GetOpenFileNameW / GetSaveFileNameW with multi-select support)
    native::FilePicker::set_backend({
        .pick_files = [](const std::vector<native::FileFilter>& filters, bool allow_multiple) -> Result<std::vector<std::string>> {
            std::vector<wchar_t> buf(allow_multiple ? 65536u : (MAX_PATH * 4u), L'\0');
            std::wstring wfilter;
            if (filters.empty()) {
                wfilter.append(L"All Files");
                wfilter.push_back(L'\0');
                wfilter.append(L"*.*");
                wfilter.push_back(L'\0');
            } else {
                for (const auto& f : filters) {
                    wfilter.append(utf8_to_wide(f.label.empty() ? "Files" : f.label));
                    wfilter.push_back(L'\0');
                    std::string pat;
                    for (size_t i = 0; i < f.extensions.size(); ++i) {
                        if (i > 0) pat += ";";
                        pat += "*." + f.extensions[i];
                    }
                    if (pat.empty()) pat = "*.*";
                    wfilter.append(utf8_to_wide(pat));
                    wfilter.push_back(L'\0');
                }
                wfilter.append(L"All Files");
                wfilter.push_back(L'\0');
                wfilter.append(L"*.*");
                wfilter.push_back(L'\0');
            }
            wfilter.push_back(L'\0');

            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFile = buf.data();
            ofn.nMaxFile = static_cast<DWORD>(buf.size());
            ofn.lpstrFilter = wfilter.c_str();
            ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
            if (allow_multiple) ofn.Flags |= OFN_ALLOWMULTISELECT;
            if (!GetOpenFileNameW(&ofn)) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));

            std::vector<std::string> out;
            const wchar_t* p = buf.data();
            std::wstring first(p);
            p += first.size() + 1;
            if (!allow_multiple || *p == L'\0') {
                if (!first.empty()) out.push_back(wide_to_utf8(first));
            } else {
                std::filesystem::path dir(first);
                while (*p != L'\0') {
                    std::wstring fname(p);
                    out.push_back(wide_to_utf8((dir / fname).wstring()));
                    p += fname.size() + 1;
                }
            }
            if (out.empty()) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
            return out;
        },
        .save_file = [](const std::string& suggested, const std::vector<native::FileFilter>&) -> Result<std::string> {
            wchar_t buf[MAX_PATH * 4]{};
            std::wstring wsug = utf8_to_wide(suggested);
            wcsncpy_s(buf, wsug.c_str(), std::size(buf) - 1);
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFile = buf;
            ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
            ofn.lpstrFilter = L"All Files\0*.*\0";
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            if (!GetSaveFileNameW(&ofn)) return Err<std::string>(Status::Cancelled("Cancelled"));
            return wide_to_utf8(std::wstring(buf));
        },
        .pick_directory = []() -> Result<std::string> {
            (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            IFileOpenDialog* dlg = nullptr;
            HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg));
            if (FAILED(hr) || !dlg) return Err<std::string>(Status::Internal("Folder dialog unavailable"));
            DWORD opts = 0;
            if (SUCCEEDED(dlg->GetOptions(&opts))) {
                dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
            }
            hr = dlg->Show(nullptr);
            if (FAILED(hr)) {
                dlg->Release();
                return Err<std::string>(Status::Cancelled("Cancelled"));
            }
            IShellItem* item = nullptr;
            std::string chosen;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    chosen = wide_to_utf8(std::wstring(path));
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dlg->Release();
            if (chosen.empty()) return Err<std::string>(Status::Cancelled("Cancelled"));
            return chosen;
        }
    });
}

static void init_win32_desktop_net_once() {
    init_win32_desktop_audio_once();
    init_win32_native_modules_once();
    static bool done = false;
    if (done) return;
    done = true;
    CacheManager::instance().set_image_decoder(win32_decode_image_rgba);
    std::string cdir = CacheManager::instance().cache_dir();
    if (cdir.empty()) {
        cdir = native::FileSystem::app_cache_dir();
    }
    CacheManager::instance().configure(
        cdir,
        [](const std::string& url, const std::string& dst_path) -> bool {
            auto r = win32_http_request(url, {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64)"}, nullptr, 15);
            if (r.status < 200 || r.status >= 300 || r.body.empty()) return false;
            std::ofstream ofs(dst_path, std::ios::binary | std::ios::trunc);
            if (!ofs) return false;
            ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            return ofs.good();
        },
        [](const std::string& url) -> std::string {
            auto r = win32_http_request(url, {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64)"}, nullptr, 15);
            return (r.status >= 200 && r.status < 300) ? r.body : std::string{};
        },
        win32_http_request);
}

} // namespace

void init_native_desktop_bridges() {
    init_win32_desktop_net_once();
}

NativeWindow extract_native_window_handle(GLFWwindow* win) {
    init_win32_desktop_net_once();
    NativeWindow nw{};
    if (!win) return nw;
    nw.type = NativeWindowHandleType::Win32;
    nw.native_window = static_cast<void*>(glfwGetWin32Window(win));
    nw.native_display = static_cast<void*>(GetModuleHandleW(nullptr));
    nw.backend_handle = static_cast<void*>(win);
    return nw;
}

namespace {
WNDPROC g_orig_wndproc = nullptr;
bool g_borderless_resizable = false;

bool is_borderless_fullscreen(HWND hwnd) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;
    return rc.left <= mi.rcMonitor.left && rc.top <= mi.rcMonitor.top &&
           rc.right >= mi.rcMonitor.right && rc.bottom >= mi.rcMonitor.bottom;
}

LRESULT CALLBACK pz_borderless_resize_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCALCSIZE && wp == TRUE && g_borderless_resizable) {
        // Keep full client area with zero white OS border while preserving native WS_THICKFRAME 8-way resize!
        if (IsZoomed(hwnd)) {
            auto* ncp = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
            int pad = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            ncp->rgrc[0].left   += pad;
            ncp->rgrc[0].top    += pad;
            ncp->rgrc[0].right  -= pad;
            ncp->rgrc[0].bottom -= pad;
        }
        return 0;
    }
    if (msg == WM_NCHITTEST && g_borderless_resizable && !IsZoomed(hwnd) && !is_borderless_fullscreen(hwnd)) {
        POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        RECT rc{};
        GetWindowRect(hwnd, &rc);
        constexpr LONG kEdge = 8;
        constexpr LONG kCorner = 14;
        const bool left   = (pt.x >= rc.left   && pt.x < rc.left + kEdge);
        const bool right  = (pt.x <= rc.right  && pt.x > rc.right - kEdge);
        const bool top    = (pt.y >= rc.top    && pt.y < rc.top + kEdge);
        const bool bottom = (pt.y <= rc.bottom && pt.y > rc.bottom - kEdge);
        const bool c_left   = (pt.x >= rc.left   && pt.x < rc.left + kCorner);
        const bool c_right  = (pt.x <= rc.right  && pt.x > rc.right - kCorner);
        const bool c_top    = (pt.y >= rc.top    && pt.y < rc.top + kCorner);
        const bool c_bottom = (pt.y <= rc.bottom && pt.y > rc.bottom - kCorner);
        if ((top && c_left)   || (left && c_top))     return HTTOPLEFT;
        if ((top && c_right)  || (right && c_top))    return HTTOPRIGHT;
        if ((bottom && c_left)|| (left && c_bottom))  return HTBOTTOMLEFT;
        if ((bottom && c_right)||(right && c_bottom)) return HTBOTTOMRIGHT;
        if (left)            return HTLEFT;
        if (right)           return HTRIGHT;
        if (top)             return HTTOP;
        if (bottom)          return HTBOTTOM;
    }
    return g_orig_wndproc ? CallWindowProcW(g_orig_wndproc, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

void apply_native_window_decorations(GLFWwindow* win, bool dark_titlebar) {
    if (!win) return;
    HWND hwnd = glfwGetWin32Window(win);
    if (!hwnd) return;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Windows 10 20H1+ & Windows 11)
    BOOL dark = dark_titlebar ? TRUE : FALSE;
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    (void)DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));

    // Apply embedded app.rc icon (IDI_ICON1) to both titlebar and taskbar regardless of working directory
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    if (HICON hIcon = LoadIconW(hinst, L"IDI_ICON1")) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hIcon));
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIcon));
    }

    // Enable native 8-way edge/corner resizing on undecorated (CustomDefault titlebar) windows when resizable=true
    const bool is_decorated = (glfwGetWindowAttrib(win, GLFW_DECORATED) == GLFW_TRUE);
    const bool is_resizable = (glfwGetWindowAttrib(win, GLFW_RESIZABLE) == GLFW_TRUE);
    g_borderless_resizable = (!is_decorated && is_resizable);
    if (g_borderless_resizable) {
        if (!g_orig_wndproc) {
            g_orig_wndproc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&pz_borderless_resize_wndproc)));
        }
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        style |= (WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX);
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

Status start_native_window_drag(GLFWwindow* win) {
    if (!win) return Status::InvalidArgument("Window is null");
    HWND hwnd = glfwGetWin32Window(win);
    if (!hwnd) return Status::Internal("HWND unavailable");
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return Status::Ok();
}

WindowServerKind detect_native_window_server() {
    return WindowServerKind::Win32;
}

// ===========================================================================
// Windows 11 Native Share Sheet (WinRT windows.shareTarget) reader
// Dynamically loads combase.dll so unpackaged launches have zero extra deps.
// ===========================================================================
namespace {
struct PzHString__ { int unused; };
using PzHSTRING = PzHString__*;

struct PzIInspectable : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG*, IID**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(PzHSTRING*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int*) = 0;
};

struct PzIAppInstanceStatics : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_RecommendedInstance(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetActivatedEventArgs(IUnknown**) = 0;
};

struct PzIShareOperation : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Data(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_QuickLinkId(PzHSTRING*) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveThisQuickLink() = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportStarted() = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportDataRetrieved() = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportSubmittedBackgroundTask() = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportCompletedWithQuickLink(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportCompleted() = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportError(PzHSTRING) = 0;
};

struct PzIShareTargetActivatedEventArgs : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_ShareOperation(PzIShareOperation**) = 0;
};

struct PzIDataPackageView : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Properties(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_RequestedOperation(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReportOperationCompleted(int) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AvailableFormats(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE Contains(PzHSTRING, unsigned char*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDataAsync(PzHSTRING, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTextAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCustomTextAsync(PzHSTRING, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUriAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetHtmlFormatAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResourceMapAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRtfAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBitmapAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStorageItemsAsync(IUnknown**) = 0;
};

struct PzIAsyncInfo : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(unsigned int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

struct PzIAsyncOp : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(IUnknown**) = 0;
};

struct PzIVectorView : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(unsigned int, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(unsigned int*) = 0;
};

struct PzIStorageItem : public PzIInspectable {
    virtual HRESULT STDMETHODCALLTYPE RenameAsync1(PzHSTRING, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE RenameAsync2(PzHSTRING, int, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE DeleteAsync1(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE DeleteAsync2(int, IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBasicPropertiesAsync(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Name(PzHSTRING*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Path(PzHSTRING*) = 0;
};
} // namespace

std::vector<std::string> collect_winrt_share_target_files() {
    std::vector<std::string> out;
    HMODULE combase = LoadLibraryW(L"combase.dll");
    if (!combase) return out;

    using FnRoInit = HRESULT(WINAPI*)(int);
    using FnRoGetFactory = HRESULT(WINAPI*)(PzHSTRING, REFIID, void**);
    using FnWinCreateStr = HRESULT(WINAPI*)(LPCWSTR, UINT32, PzHSTRING*);
    using FnWinDelStr = HRESULT(WINAPI*)(PzHSTRING);
    using FnWinGetRaw = PCWSTR(WINAPI*)(PzHSTRING, UINT32*);

    auto pRoInit = reinterpret_cast<FnRoInit>(GetProcAddress(combase, "RoInitialize"));
    auto pRoGetFactory = reinterpret_cast<FnRoGetFactory>(GetProcAddress(combase, "RoGetActivationFactory"));
    auto pCreateStr = reinterpret_cast<FnWinCreateStr>(GetProcAddress(combase, "WindowsCreateString"));
    auto pDelStr = reinterpret_cast<FnWinDelStr>(GetProcAddress(combase, "WindowsDeleteString"));
    auto pGetRaw = reinterpret_cast<FnWinGetRaw>(GetProcAddress(combase, "WindowsGetStringRawBuffer"));
    if (!pRoInit || !pRoGetFactory || !pCreateStr || !pDelStr || !pGetRaw) return out;

    (void)pRoInit(1); // RO_INIT_MULTITHREADED

    const wchar_t* kAppInst = L"Windows.ApplicationModel.AppInstance";
    PzHSTRING hClass = nullptr;
    if (FAILED(pCreateStr(kAppInst, static_cast<UINT32>(wcslen(kAppInst)), &hClass))) return out;

    static const GUID kIidAppInstStatics = {0x9d11e77f, 0x9ea6, 0x47af, {0xa6, 0xec, 0x46, 0x78, 0x4c, 0x5b, 0xa2, 0x54}};
    static const GUID kIidShareTargetArgs = {0x4bdaf9c8, 0xcdb2, 0x4acb, {0xbf, 0xc3, 0x66, 0x48, 0x56, 0x33, 0x78, 0xec}};
    static const GUID kIidDataPkgView = {0x7b840471, 0x5900, 0x4d85, {0xa9, 0x0b, 0x10, 0xcb, 0x85, 0xfe, 0x35, 0x52}};
    static const GUID kIidAsyncInfo = {0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
    static const GUID kIidStorageItem = {0x4207a996, 0xca2f, 0x42f7, {0xbd, 0xe8, 0x8b, 0x10, 0x45, 0x7a, 0x7f, 0x30}};

    PzIAppInstanceStatics* statics = nullptr;
    HRESULT hr = pRoGetFactory(hClass, kIidAppInstStatics, reinterpret_cast<void**>(&statics));
    pDelStr(hClass);
    if (FAILED(hr) || !statics) return out;

    IUnknown* rawArgs = nullptr;
    if (SUCCEEDED(statics->GetActivatedEventArgs(&rawArgs)) && rawArgs) {
        PzIShareTargetActivatedEventArgs* shareArgs = nullptr;
        if (SUCCEEDED(rawArgs->QueryInterface(kIidShareTargetArgs, reinterpret_cast<void**>(&shareArgs))) && shareArgs) {
            PzIShareOperation* op = nullptr;
            if (SUCCEEDED(shareArgs->get_ShareOperation(&op)) && op) {
                (void)op->ReportStarted();
                IUnknown* rawData = nullptr;
                if (SUCCEEDED(op->get_Data(&rawData)) && rawData) {
                    PzIDataPackageView* view = nullptr;
                    if (SUCCEEDED(rawData->QueryInterface(kIidDataPkgView, reinterpret_cast<void**>(&view))) && view) {
                        IUnknown* rawAsync = nullptr;
                        if (SUCCEEDED(view->GetStorageItemsAsync(&rawAsync)) && rawAsync) {
                            PzIAsyncInfo* ainfo = nullptr;
                            if (SUCCEEDED(rawAsync->QueryInterface(kIidAsyncInfo, reinterpret_cast<void**>(&ainfo))) && ainfo) {
                                int st = 0;
                                for (int i = 0; i < 400; ++i) {
                                    if (FAILED(ainfo->get_Status(&st)) || st != 0) break;
                                    Sleep(10);
                                }
                                if (st == 1) { // Completed
                                    auto* aop = static_cast<PzIAsyncOp*>(rawAsync);
                                    IUnknown* rawVec = nullptr;
                                    if (SUCCEEDED(aop->GetResults(&rawVec)) && rawVec) {
                                        auto* vec = static_cast<PzIVectorView*>(rawVec);
                                        unsigned int cnt = 0;
                                        if (SUCCEEDED(vec->get_Size(&cnt))) {
                                            for (unsigned int idx = 0; idx < cnt; ++idx) {
                                                IUnknown* rawItem = nullptr;
                                                if (SUCCEEDED(vec->GetAt(idx, &rawItem)) && rawItem) {
                                                    PzIStorageItem* sitem = nullptr;
                                                    if (SUCCEEDED(rawItem->QueryInterface(kIidStorageItem, reinterpret_cast<void**>(&sitem))) && sitem) {
                                                        PzHSTRING hPath = nullptr;
                                                        if (SUCCEEDED(sitem->get_Path(&hPath)) && hPath) {
                                                            UINT32 wlen = 0;
                                                            PCWSTR wptr = pGetRaw(hPath, &wlen);
                                                            if (wptr && wlen > 0) {
                                                                int n = WideCharToMultiByte(CP_UTF8, 0, wptr, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
                                                                if (n > 0) {
                                                                    std::string u8(static_cast<size_t>(n), '\0');
                                                                    WideCharToMultiByte(CP_UTF8, 0, wptr, static_cast<int>(wlen), u8.data(), n, nullptr, nullptr);
                                                                    out.push_back(std::move(u8));
                                                                }
                                                            }
                                                            pDelStr(hPath);
                                                        }
                                                        sitem->Release();
                                                    }
                                                    rawItem->Release();
                                                }
                                            }
                                        }
                                        rawVec->Release();
                                    }
                                }
                                ainfo->Release();
                            }
                            rawAsync->Release();
                        }
                        view->Release();
                    }
                    rawData->Release();
                }
                (void)op->ReportDataRetrieved();
                (void)op->ReportCompleted();
                op->Release();
            }
            shareArgs->Release();
        }
        rawArgs->Release();
    }
    statics->Release();
    return out;
}

} // namespace pixelzero::platform

#endif // _WIN32 && PIXELZERO_HAS_GLFW
