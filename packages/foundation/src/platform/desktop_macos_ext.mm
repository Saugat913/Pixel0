#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__APPLE__) && defined(PIXELZERO_HAS_GLFW)
#include <TargetConditionals.h>
#if !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)

#define GLFW_INCLUDE_NONE
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#import <AVFoundation/AVFoundation.h>
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <CoreMedia/CoreMedia.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

@interface PixelZeroMacOpenDocsHandler : NSObject
- (void)handleOpenDocumentsEvent:(NSAppleEventDescriptor*)event withReplyEvent:(NSAppleEventDescriptor*)replyEvent;
@end

@implementation PixelZeroMacOpenDocsHandler
- (void)handleOpenDocumentsEvent:(NSAppleEventDescriptor*)event withReplyEvent:(NSAppleEventDescriptor*)replyEvent {
    (void)replyEvent;
    NSAppleEventDescriptor* listDesc = [event paramDescriptorForKeyword:keyDirectObject];
    if (!listDesc) return;
    std::vector<std::string> paths;
    NSInteger count = listDesc.numberOfItems;
    if (count == 0) {
        NSString* s = listDesc.stringValue;
        if (s) {
            NSURL* u = [NSURL URLWithString:s];
            if (u && u.isFileURL && u.path) paths.emplace_back([u.path UTF8String]);
        }
    } else {
        for (NSInteger i = 1; i <= count; ++i) {
            NSAppleEventDescriptor* item = [listDesc descriptorAtIndex:i];
            NSString* s = item ? item.stringValue : nil;
            if (!s) continue;
            NSURL* u = [NSURL URLWithString:s];
            if (u && u.isFileURL && u.path) paths.emplace_back([u.path UTF8String]);
        }
    }
    if (!paths.empty()) {
        pixelzero::native::Share::dispatch_incoming_files(paths);
        [NSApp activateIgnoringOtherApps:YES];
    }
}
@end

@interface PixelZeroMacTrayTarget : NSObject
@property (nonatomic, copy) void (^activateHandler)(void);
- (void)onMenuItemClicked:(NSMenuItem*)sender;
@end

static std::vector<pixelzero::TrayMenuItem> g_mac_tray_items;
static NSStatusItem* g_mac_status_item = nil;
static PixelZeroMacTrayTarget* g_mac_tray_target = nil;
static std::string g_mac_tray_tooltip = "PixelZero";
static AVPlayer* g_mac_avplayer = nil;
static id g_mac_time_obs = nil;
static id g_mac_end_obs = nil;
static std::atomic<uint64_t> g_mac_audio_gen{0};

@implementation PixelZeroMacTrayTarget
- (void)onMenuItemClicked:(NSMenuItem*)sender {
    NSInteger idx = sender.tag;
    if (idx >= 0 && static_cast<size_t>(idx) < g_mac_tray_items.size()) {
        auto cb = g_mac_tray_items[static_cast<size_t>(idx)].on_click;
        if (cb) cb();
    }
}
@end

static PixelZeroMacOpenDocsHandler* g_mac_open_docs_handler = nil;

namespace pixelzero::platform {

namespace {

static std::optional<DecodedImage> macos_decode_image_rgba(const std::string& path) {
    if (path.empty()) return std::nullopt;
    @autoreleasepool {
        NSString* nspath = [NSString stringWithUTF8String:path.c_str()];
        NSURL* url = [NSURL fileURLWithPath:nspath];
        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
        if (!src) return std::nullopt;
        CGImageRef cg = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
        CFRelease(src);
        if (!cg) return std::nullopt;
        size_t w = CGImageGetWidth(cg);
        size_t h = CGImageGetHeight(cg);
        if (w == 0 || h == 0 || w > 4096 || h > 4096) { CGImageRelease(cg); return std::nullopt; }
        DecodedImage img{};
        img.width = static_cast<uint32_t>(w);
        img.height = static_cast<uint32_t>(h);
        img.rgba.resize(w * h * 4);
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(img.rgba.data(), w, h, 8, w * 4, cs,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(cs);
        if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, static_cast<CGFloat>(w), static_cast<CGFloat>(h)), cg);
            CGContextRelease(ctx);
            detail::detect_content_crop(img);
            CGImageRelease(cg);
            return img;
        }
        CGImageRelease(cg);
        return std::nullopt;
    }
}

static HttpRawResponse macos_http_request(const std::string& url,
                                          const std::vector<std::string>& headers,
                                          const std::string* post_body,
                                          long timeout_s) {
    HttpRawResponse out{};
    @autoreleasepool {
        NSString* nsurl = [NSString stringWithUTF8String:url.c_str()];
        NSURL* u = [NSURL URLWithString:nsurl];
        if (!u) return out;
        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:u
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:(timeout_s > 0 ? timeout_s : 15)];
        req.HTTPMethod = post_body ? @"POST" : @"GET";
        for (const auto& h : headers) {
            auto colon = h.find(':');
            if (colon == std::string::npos) continue;
            std::string k = h.substr(0, colon);
            size_t vs = colon + 1;
            while (vs < h.size() && (h[vs] == ' ' || h[vs] == '\t')) ++vs;
            std::string v = h.substr(vs);
            [req setValue:[NSString stringWithUTF8String:v.c_str()]
       forHTTPHeaderField:[NSString stringWithUTF8String:k.c_str()]];
        }
        if (post_body) {
            req.HTTPBody = [NSData dataWithBytes:post_body->data() length:post_body->size()];
        }
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSData* rdata = nil;
        __block NSURLResponse* rresp = nil;
        NSURLSessionDataTask* task = [[NSURLSession sharedSession] dataTaskWithRequest:req
            completionHandler:^(NSData* data, NSURLResponse* resp, NSError*) {
                rdata = data; rresp = resp;
                dispatch_semaphore_signal(sem);
            }];
        [task resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)((timeout_s > 0 ? timeout_s : 15) * NSEC_PER_SEC)));
        if ([rresp isKindOfClass:[NSHTTPURLResponse class]]) {
            out.status = static_cast<long>(((NSHTTPURLResponse*)rresp).statusCode);
        }
        if (rdata && rdata.length > 0) {
            out.body.assign(static_cast<const char*>(rdata.bytes), rdata.length);
        }
    }
    return out;
}

static void init_macos_native_bridges_once() {
    static bool done = false;
    if (done) return;
    done = true;

    // Receive Finder "Open With" / Dock drag-and-drop / macOS Share open-document AppleEvents
    g_mac_open_docs_handler = [[PixelZeroMacOpenDocsHandler alloc] init];
    [[NSAppleEventManager sharedAppleEventManager]
        setEventHandler:g_mac_open_docs_handler
            andSelector:@selector(handleOpenDocumentsEvent:withReplyEvent:)
          forEventClass:kCoreEventClass
             andEventID:kAEOpenDocuments];

    native::Clipboard::set_backend({
        .set_text = [](const std::string& text) -> Status {
            @autoreleasepool {
                NSPasteboard* pb = [NSPasteboard generalPasteboard];
                [pb clearContents];
                [pb setString:[NSString stringWithUTF8String:text.c_str()] forType:NSPasteboardTypeString];
            }
            return Status::Ok();
        },
        .get_text = []() -> Result<std::string> {
            @autoreleasepool {
                NSString* s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
                return s ? std::string([s UTF8String]) : std::string{};
            }
        }
    });

    native::UrlLauncher::set_handler([](const std::string& url) -> Status {
        @autoreleasepool {
            NSURL* u = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
            if (!u) return Status::InvalidArgument("Invalid URL");
            return [[NSWorkspace sharedWorkspace] openURL:u] ? Status::Ok() : Status::Internal("NSWorkspace openURL failed");
        }
    });

    native::SystemTheme::set_provider([]() -> native::SystemThemeMode {
        @autoreleasepool {
            NSAppearanceName name = [NSApp.effectiveAppearance bestMatchFromAppearancesWithNames:@[
                NSAppearanceNameDarkAqua, NSAppearanceNameAqua]];
            return [name isEqualToString:NSAppearanceNameAqua]
                ? native::SystemThemeMode::Light : native::SystemThemeMode::Dark;
        }
    });

    native::FilePicker::set_backend({
        .pick_files = [](const std::vector<native::FileFilter>&, bool allow_multiple) -> Result<std::vector<std::string>> {
            __block std::vector<std::string> out;
            void (^runPanel)(void) = ^{
                @autoreleasepool {
                    NSOpenPanel* panel = [NSOpenPanel openPanel];
                    panel.canChooseFiles = YES;
                    panel.canChooseDirectories = NO;
                    panel.allowsMultipleSelection = allow_multiple ? YES : NO;
                    panel.resolvesAliases = YES;
                    if ([panel runModal] == NSModalResponseOK) {
                        for (NSURL* u in panel.URLs) {
                            if (u.path) out.emplace_back([u.path UTF8String]);
                        }
                    }
                }
            };
            if ([NSThread isMainThread]) {
                runPanel();
            } else {
                dispatch_sync(dispatch_get_main_queue(), runPanel);
            }
            return out;
        },
        .pick_directory = []() -> Result<std::string> {
            __block std::string chosen;
            void (^runPanel)(void) = ^{
                @autoreleasepool {
                    NSOpenPanel* panel = [NSOpenPanel openPanel];
                    panel.canChooseFiles = NO;
                    panel.canChooseDirectories = YES;
                    panel.canCreateDirectories = YES;
                    panel.allowsMultipleSelection = NO;
                    if ([panel runModal] == NSModalResponseOK && panel.URL && panel.URL.path) {
                        chosen = std::string([panel.URL.path UTF8String]);
                    }
                }
            };
            if ([NSThread isMainThread]) {
                runPanel();
            } else {
                dispatch_sync(dispatch_get_main_queue(), runPanel);
            }
            return chosen;
        },
    });

    native::DeviceInfo::set_provider([]() -> native::DeviceInfoData {
        native::DeviceInfoData info{};
        info.platform = TargetPlatform::MacOS;
        info.os_name = "macOS";
        info.cpu_arch = "arm64";
        info.is_physical_device = true;
        @autoreleasepool {
            NSProcessInfo* pi = [NSProcessInfo processInfo];
            info.os_version = pi.operatingSystemVersionString
                ? std::string([pi.operatingSystemVersionString UTF8String]) : "macOS";
            info.device_model = pi.hostName ? std::string([pi.hostName UTF8String]) : "Mac";
        }
        return info;
    });

    // Native macOS Top Menu Bar Tray (NSStatusItem)
    SystemTray::set_backend({
        .configure = [](const std::string& tooltip, const std::vector<TrayMenuItem>& items, std::function<void()> on_activate) -> Status {
            g_mac_tray_tooltip = tooltip;
            g_mac_tray_items = items;
            void (^setup)(void) = ^{
                if (!g_mac_tray_target) g_mac_tray_target = [[PixelZeroMacTrayTarget alloc] init];
                g_mac_tray_target.activateHandler = ^{
                    if (on_activate) on_activate();
                    [NSApp activateIgnoringOtherApps:YES];
                };
                if (g_mac_status_item) {
                    NSMenu* menu = [[NSMenu alloc] init];
                    for (size_t i = 0; i < g_mac_tray_items.size(); ++i) {
                        const auto& it = g_mac_tray_items[i];
                        if (it.is_separator) {
                            [menu addItem:[NSMenuItem separatorItem]];
                        } else {
                            NSString* title = [NSString stringWithUTF8String:it.label.c_str()] ?: @"";
                            NSMenuItem* mi = [[NSMenuItem alloc] initWithTitle:title
                                                                        action:@selector(onMenuItemClicked:)
                                                                 keyEquivalent:@""];
                            mi.target = g_mac_tray_target;
                            mi.tag = static_cast<NSInteger>(i);
                            mi.enabled = it.enabled ? YES : NO;
                            [menu addItem:mi];
                        }
                    }
                    g_mac_status_item.menu = menu;
                    if (g_mac_status_item.button) {
                        g_mac_status_item.button.toolTip = [NSString stringWithUTF8String:g_mac_tray_tooltip.c_str()];
                    }
                }
            };
            if ([NSThread isMainThread]) setup();
            else dispatch_sync(dispatch_get_main_queue(), setup);
            return Status::Ok();
        },
        .show = []() -> Status {
            void (^doShow)(void) = ^{
                @autoreleasepool {
                    if (!g_mac_tray_target) g_mac_tray_target = [[PixelZeroMacTrayTarget alloc] init];
                    if (!g_mac_status_item) {
                        g_mac_status_item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
                        if (g_mac_status_item.button) {
                            NSImage* iconImg = nil;
                            NSString* resLogo = [[NSBundle mainBundle] pathForResource:@"logo" ofType:@"png"];
                            if (resLogo) {
                                iconImg = [[NSImage alloc] initWithContentsOfFile:resLogo];
                            }
                            if (!iconImg) {
                                iconImg = [[NSApp applicationIconImage] copy];
                            }
                            if (!iconImg) {
                                iconImg = [NSImage imageWithSystemSymbolName:@"square.stack.3d.up" accessibilityDescription:@"App"];
                            }
                            if (iconImg) {
                                iconImg.size = NSMakeSize(18, 18);
                                g_mac_status_item.button.image = iconImg;
                            } else {
                                g_mac_status_item.button.title = @"●";
                            }
                            g_mac_status_item.button.toolTip = [NSString stringWithUTF8String:g_mac_tray_tooltip.c_str()];
                        }
                    }
                    NSMenu* menu = [[NSMenu alloc] init];
                    for (size_t i = 0; i < g_mac_tray_items.size(); ++i) {
                        const auto& it = g_mac_tray_items[i];
                        if (it.is_separator) {
                            [menu addItem:[NSMenuItem separatorItem]];
                        } else {
                            NSString* title = [NSString stringWithUTF8String:it.label.c_str()] ?: @"";
                            NSMenuItem* mi = [[NSMenuItem alloc] initWithTitle:title
                                                                        action:@selector(onMenuItemClicked:)
                                                                 keyEquivalent:@""];
                            mi.target = g_mac_tray_target;
                            mi.tag = static_cast<NSInteger>(i);
                            mi.enabled = it.enabled ? YES : NO;
                            [menu addItem:mi];
                        }
                    }
                    g_mac_status_item.menu = menu;
                }
            };
            if ([NSThread isMainThread]) doShow();
            else dispatch_async(dispatch_get_main_queue(), doShow);
            return Status::Ok();
        },
        .hide = []() {
            void (^doHide)(void) = ^{
                if (g_mac_status_item) {
                    [[NSStatusBar systemStatusBar] removeStatusItem:g_mac_status_item];
                    g_mac_status_item = nil;
                }
            };
            if ([NSThread isMainThread]) doHide();
            else dispatch_async(dispatch_get_main_queue(), doHide);
        },
        .is_visible = []() -> bool {
            return g_mac_status_item != nil;
        }
    });

    CacheManager::instance().set_image_decoder(macos_decode_image_rgba);
    std::string cdir = CacheManager::instance().cache_dir();
    if (cdir.empty()) cdir = native::FileSystem::app_cache_dir();
    CacheManager::instance().configure(
        cdir,
        [](const std::string& url, const std::string& dst) -> bool {
            auto r = macos_http_request(url, {"User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X)"}, nullptr, 15);
            if (r.status < 200 || r.status >= 300 || r.body.empty()) return false;
            std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
            if (!ofs) return false;
            ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            return ofs.good();
        },
        [](const std::string& url) -> std::string {
            auto r = macos_http_request(url, {"User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X)"}, nullptr, 15);
            return (r.status >= 200 && r.status < 300) ? r.body : std::string{};
        },
        macos_http_request);

    // Native macOS AVFoundation AudioPlayer bridge (streaming + local file + volume + seek)
    native::Notifications::set_backend({
        .show = [](const native::LocalNotification& n) -> Status {
            auto esc = [](const std::string& s) {
                std::string out;
                for (char c : s) {
                    if (c == '\\' || c == '"') out.push_back('\\');
                    if (c != '\n' && c != '\r') out.push_back(c);
                }
                return out;
            };
            std::string cmd = "osascript -e 'display notification \"" + esc(n.body) +
                              "\" with title \"" + esc(n.title.empty() ? "Pixel0" : n.title) +
                              "\"' >/dev/null 2>&1 &";
            return std::system(cmd.c_str()) == 0 ? Status::Ok() : Status::Internal("osascript notification failed");
        }
    });

    // Native macOS AVPlayer + AVPlayerItemVideoOutput (HTTP MP4, native HLS .m3u8, File, Asset)
    static AVPlayer* g_mac_vid_player = nil;
    static AVPlayerItemVideoOutput* g_mac_vid_output = nil;
    static dispatch_source_t g_mac_vid_timer = nil;
    static std::atomic<bool> g_mac_vid_looping{false};
    static std::atomic<bool> g_mac_vid_seeking{false};
    static std::atomic<float> g_mac_vid_rate{1.0f};
    static std::vector<uint8_t> g_mac_vid_rgba;

    VideoPlayer::instance().set_platform_bridge({
        .load = [](const std::string& uri, VideoSourceKind kind, bool autoplay) {
            dispatch_async(dispatch_get_main_queue(), ^{
                @autoreleasepool {
                    if (g_mac_vid_timer) { dispatch_source_cancel(g_mac_vid_timer); g_mac_vid_timer = nil; }
                    if (g_mac_vid_player) { [g_mac_vid_player pause]; g_mac_vid_player = nil; }
                    g_mac_vid_output = nil;

                    NSURL* nsurl = nil;
                    NSString* nsstr = [NSString stringWithUTF8String:uri.c_str()];
                    if (kind == VideoSourceKind::Network) {
                        nsurl = [NSURL URLWithString:nsstr];
                    } else if (kind == VideoSourceKind::Asset) {
                        NSString* p = [[NSBundle mainBundle].resourcePath stringByAppendingPathComponent:nsstr];
                        nsurl = [NSURL fileURLWithPath:p];
                    } else {
                        nsurl = [NSURL fileURLWithPath:nsstr];
                    }
                    if (!nsurl) { VideoPlayer::instance().report_error("Invalid video URL"); return; }

                    AVPlayerItem* item = [AVPlayerItem playerItemWithURL:nsurl];
                    NSDictionary* attrs = @{ (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA) };
                    g_mac_vid_output = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:attrs];
                    [item addOutput:g_mac_vid_output];
                    g_mac_vid_player = [AVPlayer playerWithPlayerItem:item];
                    if (autoplay) {
                        [g_mac_vid_player play];
                        g_mac_vid_player.rate = g_mac_vid_rate.load();
                    }

                    g_mac_vid_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
                    dispatch_source_set_timer(g_mac_vid_timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / 60, NSEC_PER_MSEC * 2);
                    dispatch_source_set_event_handler(g_mac_vid_timer, ^{
                        @autoreleasepool {
                            if (!g_mac_vid_player || !g_mac_vid_output) return;
                            AVPlayerItem* cur = g_mac_vid_player.currentItem;
                            if (!cur) return;
                            CMTime t = [g_mac_vid_output itemTimeForHostTime:CACurrentMediaTime()];
                            if (!g_mac_vid_seeking.load(std::memory_order_acquire) &&
                                [g_mac_vid_output hasNewPixelBufferForItemTime:t]) {
                                CVPixelBufferRef pb = [g_mac_vid_output copyPixelBufferForItemTime:t itemTimeForDisplay:nil];
                                if (pb) {
                                    CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                                    uint32_t w = static_cast<uint32_t>(CVPixelBufferGetWidth(pb));
                                    uint32_t h = static_cast<uint32_t>(CVPixelBufferGetHeight(pb));
                                    size_t stride = CVPixelBufferGetBytesPerRow(pb);
                                    const uint8_t* src = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pb));
                                    if (src && w > 0 && h > 0) {
                                        g_mac_vid_rgba.resize(static_cast<size_t>(w) * h * 4u);
                                        for (uint32_t y = 0; y < h; ++y) {
                                            const uint8_t* row = src + y * stride;
                                            uint8_t* dst = g_mac_vid_rgba.data() + static_cast<size_t>(y) * w * 4u;
                                            for (uint32_t x = 0; x < w; ++x) {
                                                dst[x*4+0] = row[x*4+2];
                                                dst[x*4+1] = row[x*4+1];
                                                dst[x*4+2] = row[x*4+0];
                                                dst[x*4+3] = 255;
                                            }
                                        }
                                        VideoPlayer::instance().push_frame_rgba(g_mac_vid_rgba.data(), w, h);
                                    }
                                    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                                    CVPixelBufferRelease(pb);
                                }
                            }
                            float pos = static_cast<float>(CMTimeGetSeconds(g_mac_vid_player.currentTime));
                            double durD = CMTimeGetSeconds(cur.duration);
                            bool isLive = isnan(durD) || isinf(durD) || durD <= 0.0;
                            float dur = isLive ? 0.0f : static_cast<float>(durD);
                            CGSize ps = cur.presentationSize;
                            if (!isLive && dur > 0.1f && pos >= dur - 0.05f && g_mac_vid_looping.load()) {
                                [g_mac_vid_player seekToTime:kCMTimeZero];
                                [g_mac_vid_player play];
                            }
                            VideoPlayer::instance().update_playback_metrics(
                                g_mac_vid_player.rate > 0.01f, cur.playbackBufferEmpty, isLive,
                                isnan(pos) ? 0.0f : pos, dur, dur,
                                static_cast<uint32_t>(std::max(0.0, ps.width)),
                                static_cast<uint32_t>(std::max(0.0, ps.height)), 60.0f);
                        }
                    });
                    dispatch_resume(g_mac_vid_timer);
                }
            });
        },
        .set_playing = [](bool p) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!g_mac_vid_player) return;
                if (p) { [g_mac_vid_player play]; g_mac_vid_player.rate = g_mac_vid_rate.load(); }
                else { [g_mac_vid_player pause]; }
            });
        },
        .seek = [](float sec) {
            g_mac_vid_seeking.store(true, std::memory_order_release);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_mac_vid_player) {
                    [g_mac_vid_player seekToTime:CMTimeMakeWithSeconds(sec, 600)
                                 toleranceBefore:kCMTimeZero
                                  toleranceAfter:kCMTimeZero
                               completionHandler:^(BOOL) {
                                   g_mac_vid_seeking.store(false, std::memory_order_release);
                               }];
                } else {
                    g_mac_vid_seeking.store(false, std::memory_order_release);
                }
            });
        },
        .set_volume = [](float v) { dispatch_async(dispatch_get_main_queue(), ^{ if (g_mac_vid_player) g_mac_vid_player.volume = v; }); },
        .set_muted = [](bool m) { dispatch_async(dispatch_get_main_queue(), ^{ if (g_mac_vid_player) g_mac_vid_player.muted = m; }); },
        .set_looping = [](bool l) { g_mac_vid_looping.store(l); },
        .set_playback_rate = [](float r) {
            g_mac_vid_rate.store(r);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_mac_vid_player && g_mac_vid_player.rate > 0.01f) g_mac_vid_player.rate = r;
            });
        },
        .stop = []() {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_mac_vid_timer) { dispatch_source_cancel(g_mac_vid_timer); g_mac_vid_timer = nil; }
                if (g_mac_vid_player) { [g_mac_vid_player pause]; g_mac_vid_player = nil; }
                g_mac_vid_output = nil;
            });
        }
    });

    AudioPlayer::instance().set_platform_bridge(
        [](const std::string& stream_url, const MediaMetadata& meta) {
            uint64_t gen = g_mac_audio_gen.fetch_add(1) + 1;
            if (stream_url.empty()) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (g_mac_avplayer) [g_mac_avplayer pause];
                });
                return;
            }
            std::string url_copy = stream_url;
            float meta_dur = meta.duration_sec;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_mac_audio_gen.load() != gen) return;
                @autoreleasepool {
                    if (g_mac_end_obs) {
                        [[NSNotificationCenter defaultCenter] removeObserver:g_mac_end_obs];
                        g_mac_end_obs = nil;
                    }
                    if (g_mac_avplayer && g_mac_time_obs) {
                        [g_mac_avplayer removeTimeObserver:g_mac_time_obs];
                        g_mac_time_obs = nil;
                    }
                    NSURL* u = nil;
                    if (url_copy.rfind("http://", 0) == 0 || url_copy.rfind("https://", 0) == 0) {
                        u = [NSURL URLWithString:[NSString stringWithUTF8String:url_copy.c_str()]];
                    } else {
                        u = [NSURL fileURLWithPath:[NSString stringWithUTF8String:url_copy.c_str()]];
                    }
                    if (!u) return;
                    NSDictionary* opts = @{
                        @"AVURLAssetHTTPHeaderFieldsKey": @{
                            @"User-Agent": @"Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)"
                        }
                    };
                    AVURLAsset* asset = [AVURLAsset URLAssetWithURL:u options:opts];
                    AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:asset];
                    if (!g_mac_avplayer) {
                        g_mac_avplayer = [AVPlayer playerWithPlayerItem:item];
                    } else {
                        [g_mac_avplayer replaceCurrentItemWithPlayerItem:item];
                    }
                    g_mac_avplayer.volume = AudioPlayer::instance().state().volume;
                    [g_mac_avplayer play];
                    AudioPlayer::instance().sync_native_state(0.0f, meta_dur > 1.0f ? meta_dur : 180.0f, true);

                    g_mac_end_obs = [[NSNotificationCenter defaultCenter]
                        addObserverForName:AVPlayerItemDidPlayToEndTimeNotification
                                    object:item
                                     queue:[NSOperationQueue mainQueue]
                                usingBlock:^(NSNotification*) {
                                    if (g_mac_audio_gen.load() == gen) {
                                        AudioPlayer::instance().dispatch_remote_next();
                                    }
                                }];
                    g_mac_time_obs = [g_mac_avplayer
                        addPeriodicTimeObserverForInterval:CMTimeMakeWithSeconds(0.5, NSEC_PER_SEC)
                                                     queue:dispatch_get_main_queue()
                                                usingBlock:^(CMTime t) {
                                                    if (g_mac_audio_gen.load() != gen || !g_mac_avplayer) return;
                                                    double pos = CMTimeGetSeconds(t);
                                                    if (std::isfinite(pos) && pos >= 0.0) {
                                                        AudioPlayer::instance().sync_native_position(static_cast<float>(pos));
                                                    }
                                                }];
                }
            });
        },
        [](bool playing) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!g_mac_avplayer) return;
                if (playing) [g_mac_avplayer play];
                else [g_mac_avplayer pause];
            });
        },
        [](float pos_sec) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!g_mac_avplayer) return;
                CMTime t = CMTimeMakeWithSeconds(pos_sec, NSEC_PER_SEC);
                [g_mac_avplayer seekToTime:t toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
            });
        },
        [](const MediaMetadata&, const PlaybackState&) {}
    );

    AudioPlayer::instance().set_device_bridge(
        []() -> std::vector<AudioOutputDevice> {
            return {AudioOutputDevice{.id = "default", .name = "macOS Default Output", .is_default = true}};
        },
        [](const std::string&) -> bool { return true; },
        [](float vol) {
            float v = std::clamp(vol, 0.0f, 1.0f);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_mac_avplayer) g_mac_avplayer.volume = v;
            });
        }
    );
}

} // namespace

void init_native_desktop_bridges() {
    init_macos_native_bridges_once();
}

NativeWindow extract_native_window_handle(GLFWwindow* win) {
    init_macos_native_bridges_once();
    NativeWindow nw{};
    if (!win) return nw;
    NSWindow* nsWin = glfwGetCocoaWindow(win);
    nw.type = NativeWindowHandleType::Cocoa;
    nw.native_window = (__bridge void*)nsWin;
    nw.backend_handle = static_cast<void*>(win);

    if (nsWin && nsWin.contentView) {
        NSView* view = nsWin.contentView;
        view.wantsLayer = YES;
        CAMetalLayer* layer = nil;
        if ([view.layer isKindOfClass:[CAMetalLayer class]]) {
            layer = (CAMetalLayer*)view.layer;
        } else {
            layer = [CAMetalLayer layer];
            layer.device = MTLCreateSystemDefaultDevice();
            layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            layer.framebufferOnly = NO;
            layer.contentsScale = nsWin.backingScaleFactor > 0.0 ? nsWin.backingScaleFactor : 2.0;
            view.layer = layer;
        }
        nw.metal_layer = (__bridge void*)layer;
    }
    return nw;
}

void apply_native_window_decorations(GLFWwindow* win, bool dark_titlebar) {
    if (!win) return;
    NSWindow* nsWin = glfwGetCocoaWindow(win);
    if (!nsWin) return;
    if (dark_titlebar) {
        nsWin.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    } else {
        nsWin.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    }
    // GLFW strips NSWindowStyleMaskResizable on undecorated (CustomDefault titlebar) windows;
    // re-apply it when resizable=true so native macOS 8-edge/corner window resizing works!
    if (glfwGetWindowAttrib(win, GLFW_RESIZABLE) == GLFW_TRUE) {
        nsWin.styleMask |= NSWindowStyleMaskResizable;
    } else {
        nsWin.styleMask &= ~NSWindowStyleMaskResizable;
    }
}

Status start_native_window_drag(GLFWwindow* win) {
    if (!win) return Status::InvalidArgument("Window is null");
    NSWindow* nsWin = glfwGetCocoaWindow(win);
    if (!nsWin) return Status::Internal("NSWindow unavailable");
    NSEvent* ev = [NSApp currentEvent];
    if (ev) {
        [nsWin performWindowDragWithEvent:ev];
        return Status::Ok();
    }
    return Status::Unsupported("No active NSEvent for window drag");
}

WindowServerKind detect_native_window_server() {
    return WindowServerKind::Cocoa;
}

} // namespace pixelzero::platform

#endif // !TARGET_OS_IPHONE
#endif // __APPLE__ && PIXELZERO_HAS_GLFW
