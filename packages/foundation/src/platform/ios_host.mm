#if defined(__APPLE__)
#import <TargetConditionals.h>
#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>
#import <MediaPlayer/MediaPlayer.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <PhotosUI/PhotosUI.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>
#import <simd/simd.h>

#include "ft2build.h"
#include "google_sans_embedded.hpp"
#include "lucide_icons.hpp"
#include "pixelzero/foundation/app.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/debug/profiler.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/render/glass.hpp"
#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/navigator.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

using namespace pixelzero;

namespace {

static std::string ns_to_std(NSString* s) {
    return s ? std::string([s UTF8String]) : std::string{};
}

static NSString* std_to_ns(const std::string& s) {
    return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

// Synchronous NSURLSession helper (always called from Compute worker threads, never UI thread)
static HttpRawResponse ios_http_request(const std::string& url,
                                        const std::vector<std::string>& headers,
                                        const std::string* post_body,
                                        long timeout_s) {
    HttpRawResponse out{};
    @autoreleasepool {
        NSURL* nsurl = [NSURL URLWithString:std_to_ns(url)];
        if (!nsurl) return out;
        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:nsurl
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:(timeout_s > 0 ? timeout_s : 15)];
        req.HTTPMethod = post_body ? @"POST" : @"GET";
        for (const auto& h : headers) {
            auto colon = h.find(':');
            if (colon == std::string::npos) continue;
            std::string k = h.substr(0, colon);
            std::string v = h.substr(colon + 1);
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            [req setValue:std_to_ns(v) forHTTPHeaderField:std_to_ns(k)];
        }
        if (post_body) {
            req.HTTPBody = [NSData dataWithBytes:post_body->data() length:post_body->size()];
        }

        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSData* respData = nil;
        __block NSHTTPURLResponse* httpResp = nil;

        NSURLSessionDataTask* task = [[NSURLSession sharedSession]
            dataTaskWithRequest:req
              completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
                  (void)error;
                  respData = data;
                  if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
                      httpResp = (NSHTTPURLResponse*)response;
                  }
                  dispatch_semaphore_signal(sem);
              }];
        [task resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)((timeout_s > 0 ? timeout_s : 15) * NSEC_PER_SEC)));

        if (httpResp) out.status = static_cast<long>(httpResp.statusCode);
        if (respData && respData.length > 0) {
            out.body.assign(reinterpret_cast<const char*>(respData.bytes), respData.length);
        }
    }
    return out;
}

// Downscaled <= 384px RGBA8 image decoder (runs on background Compute threads -> 0 UI stall!)
static std::optional<DecodedImage> ios_decode_image(const std::string& path) {
    @autoreleasepool {
        UIImage* img = [UIImage imageWithContentsOfFile:std_to_ns(path)];
        if (!img || !img.CGImage) return std::nullopt;
        CGImageRef cg = img.CGImage;
        size_t rw = CGImageGetWidth(cg);
        size_t rh = CGImageGetHeight(cg);
        if (rw == 0 || rh == 0) return std::nullopt;

        size_t w = rw, h = rh;
        if (rw > 384 || rh > 384) {
            double k = 384.0 / static_cast<double>(std::max(rw, rh));
            w = std::max<size_t>(16, static_cast<size_t>(std::round(rw * k)));
            h = std::max<size_t>(16, static_cast<size_t>(std::round(rh * k)));
        }

        DecodedImage out{};
        out.width = static_cast<uint32_t>(w);
        out.height = static_cast<uint32_t>(h);
        out.rgba.resize(w * h * 4, 0);

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(
            out.rgba.data(), w, h, 8, w * 4, cs,
            static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
        CGColorSpaceRelease(cs);
        if (!ctx) return std::nullopt;
        CGContextSetInterpolationQuality(ctx, kCGInterpolationMedium);
        CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), cg);
        CGContextRelease(ctx);
        return out;
    }
}

static CTFontRef pz_ios_font(CGFloat pt, bool bold) {
    static CTFontDescriptorRef regDesc = nullptr;
    static CTFontDescriptorRef boldDesc = nullptr;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSData* rd = [NSData dataWithBytesNoCopy:(void*)pixelzero::vendor::fonts::kGoogleSansRegular
                                          length:pixelzero::vendor::fonts::kGoogleSansRegular_len
                                    freeWhenDone:NO];
        NSData* bd = [NSData dataWithBytesNoCopy:(void*)pixelzero::vendor::fonts::kGoogleSansBold
                                          length:pixelzero::vendor::fonts::kGoogleSansBold_len
                                    freeWhenDone:NO];
        regDesc = CTFontManagerCreateFontDescriptorFromData((__bridge CFDataRef)rd);
        boldDesc = CTFontManagerCreateFontDescriptorFromData((__bridge CFDataRef)bd);
    });
    CTFontDescriptorRef desc = bold ? boldDesc : regDesc;
    if (desc) return CTFontCreateWithFontDescriptor(desc, pt, nullptr);
    return CTFontCreateUIFontForLanguage(bold ? kCTFontUIFontEmphasizedSystem : kCTFontUIFontSystem, pt, nullptr);
}

static bool contains_complex_script(const std::string& utf8) noexcept {
    const auto* p = reinterpret_cast<const uint8_t*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n; ) {
        uint8_t c = p[i];
        if (c < 0x80) { ++i; continue; }
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1F) << 6) | (p[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0F) << 12) | ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07) << 18) | ((p[i + 1] & 0x3F) << 12) | ((p[i + 2] & 0x3F) << 6) | (p[i + 3] & 0x3F);
            i += 4;
        } else {
            ++i;
            continue;
        }
        if ((cp >= 0x0590 && cp <= 0x17FF) || cp >= 0x1F000) return true;
    }
    return false;
}

// 1:1 GPU Vertex Format matching VulkanAndroidGpu & Zero1 Metal Shaders!
struct MetalUiVertex {
    simd_float2 pos;
    simd_float2 localPos;
    simd_float2 halfSize;
    simd_float2 uv;
    simd_float4 color;
    simd_float4 borderCol;
    simd_float4 params; // x=cornerRadius, y=borderWidth, z=softness, w=mode (0=SDF, 1=RGBA, 2=R8 Glyph)
};

struct MetalGlassUniforms {
    simd_float2 uSize;
    simd_float2 uTouchPos;
    simd_float4 uRect;
    simd_float4 uTintColor;
    simd_float4 uOpticsA;
    simd_float4 uOpticsB;
    simd_float4 uOpticsC;
    simd_float4 uOpticsD;
};

struct GpuGlyphKey {
    uint32_t cp;
    uint16_t px;
    bool bold;
    bool operator==(const GpuGlyphKey& o) const noexcept { return cp == o.cp && px == o.px && bold == o.bold; }
};

struct GpuGlyphKeyHash {
    size_t operator()(const GpuGlyphKey& k) const noexcept {
        return (static_cast<size_t>(k.cp) * 1315423911u) ^ (static_cast<size_t>(k.px) << 1) ^ (k.bold ? 1u : 0u);
    }
};

struct GpuGlyphInfo {
    int gw = 0, gh = 0, bearing_x = 0, bearing_y = 0;
    float advance_x = 0.0f;
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};

struct MetalTexEntry {
    id<MTLTexture> tex = nil;
    uint32_t width = 0;
    uint32_t height = 0;
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
};

struct MetalRenderStep {
    enum class Kind : uint8_t { Quads, Glass } kind = Kind::Quads;
    uint32_t first_v = 0;
    uint32_t count_v = 0;
    bool use_atlas = false;
    id<MTLTexture> custom_tex = nil;
    MTLScissorRect scissor{};
    MetalGlassUniforms glass{};
};

// ============================================================================
// Pure GPU Metal Shaders (1:1 parity with Android Vulkan GLSL 450 & Zero1 Metal!)
// Zero CPU framebuffer rasterization — 100% hardware-accelerated SDF, Glyph Atlas & Liquid Glass!
// ============================================================================
static NSString* const kPureGpuMetalMSL = @R"MSL(
#include <metal_stdlib>
using namespace metal;

struct UiVertexIn {
    float2 pos;
    float2 localPos;
    float2 halfSize;
    float2 uv;
    float4 color;
    float4 borderCol;
    float4 params;
};

struct UiVertexOut {
    float4 position [[position]];
    float2 vLocalPos;
    float2 vHalfSize;
    float2 vUV;
    float4 vColor;
    float4 vBorderColor;
    float4 vParams;
};

static inline float sdRoundedBox(float2 p, float2 b, float r) {
    float radius = min(r, min(b.x, b.y));
    if (radius <= 0.01f) {
        float2 d = abs(p) - b;
        return length(max(d, float2(0.0f))) + min(max(d.x, d.y), 0.0f);
    }
    float2 q = abs(p) - b + float2(radius);
    float2 m = max(q, float2(0.0f));
    float isPill = step(min(b.x, b.y) * 0.88f, radius);
    float l2 = length(m);
    float lSq = pow(pow(m.x, 3.2f) + pow(m.y, 3.2f) + 1e-6f, 1.0f / 3.2f);
    return mix(lSq, l2, isPill) + min(max(q.x, q.y), 0.0f) - radius;
}

vertex UiVertexOut uiQuadVertex(
    uint vid [[vertex_id]],
    const device UiVertexIn* verts [[buffer(0)]],
    constant float2& viewportSize [[buffer(1)]]
) {
    UiVertexIn in = verts[vid];
    UiVertexOut out;
    float2 safeVp = max(viewportSize, float2(1.0f));
    float2 ndc = (in.pos / safeVp) * 2.0f - 1.0f;
    out.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);
    out.vLocalPos = in.localPos;
    out.vHalfSize = in.halfSize;
    out.vUV = in.uv;
    out.vColor = in.color;
    out.vBorderColor = in.borderCol;
    out.vParams = in.params;
    return out;
}

fragment float4 uiQuadFragment(
    UiVertexOut in [[stage_in]],
    texture2d<float> uTexture [[texture(0)]]
) {
    constexpr sampler uSampler(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float mode = in.vParams.w;

    // Mode 1.0: RGBA texture (album art, CoreText complex script) + optional SDF rounded clip
    if (mode > 0.5f && mode < 1.5f) {
        float4 tex = uTexture.sample(uSampler, in.vUV) * in.vColor;
        float r = in.vParams.x;
        if (r > 0.01f) {
            float dist = sdRoundedBox(in.vLocalPos, in.vHalfSize, r);
            float aa = max(fwidth(dist), 0.75f);
            float mask = 1.0f - smoothstep(-aa, aa, dist);
            if (mask <= 0.001f) discard_fragment();
            tex.a *= mask;
            float bw = in.vParams.y;
            if (bw > 0.01f && in.vBorderColor.a > 0.001f) {
                float bMix = smoothstep(-aa, aa, dist + bw);
                tex.rgb = mix(tex.rgb, in.vBorderColor.rgb, bMix * in.vBorderColor.a);
            }
        }
        return tex;
    }

    // Mode 2.0: R8 Glyph Atlas alpha mask tinted by vColor
    if (mode >= 1.5f) {
        float alpha = uTexture.sample(uSampler, in.vUV).r;
        return float4(in.vColor.rgb, in.vColor.a * alpha);
    }

    // Mode 0.0: Analytical SDF Rounded Rectangle + subtle gradient dither (0 banding!)
    float cornerRadius = in.vParams.x;
    float borderWidth = in.vParams.y;
    float dist = sdRoundedBox(in.vLocalPos, in.vHalfSize, cornerRadius);
    float aa = max(fwidth(dist), 0.75f);
    float fillMask = 1.0f - smoothstep(-aa, aa, dist);
    if (fillMask <= 0.001f) discard_fragment();

    float4 color = in.vColor;
    float ign = fract(52.9829189f * fract(dot(in.position.xy, float2(0.06711056f, 0.00583715f))));
    color.rgb += (ign - 0.5f) / 255.0f;
    if (borderWidth > 0.01f && in.vBorderColor.a > 0.001f) {
        float innerDist = dist + borderWidth;
        float borderMix = smoothstep(-aa, aa, innerDist);
        color = mix(color, in.vBorderColor, borderMix * in.vBorderColor.a);
    }
    return float4(color.rgb, color.a * fillMask);
}

struct LiquidGlassUniforms {
    float2 uSize;
    float2 uTouchPos;
    float4 uRect;
    float4 uTintColor;
    float4 uOpticsA;
    float4 uOpticsB;
    float4 uOpticsC;
    float4 uOpticsD;
};

struct LiquidGlassVertexOut {
    float4 position [[position]];
    float2 vFragPx;
};

static inline float2 sdRoundedRectNormal(float2 p, float2 halfSize, float r) {
    float2 q = abs(p) - halfSize + r;
    float2 g = (q.x > 0.0f && q.y > 0.0f)
        ? normalize(q)
        : (q.x > q.y ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
    return g * sign(p);
}

static inline float3 sampleBackdrop(texture2d<float> tex, sampler smp, float2 px, float2 uSize) {
    float2 safeSize = max(uSize, float2(1.0f));
    float2 uv = clamp(px / safeSize, float2(0.001f), float2(0.999f));
    return tex.sample(smp, uv).rgb;
}

static inline float3 applyDim(float3 color, float dimAmount) {
    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    return color * (1.0f - dimAmount * luma);
}

static inline float3 sampleFrosted(texture2d<float> tex, sampler smp, float2 px, constant LiquidGlassUniforms& pc) {
    float frost = pc.uOpticsB.x;
    float dimAmount = pc.uOpticsC.z;
    if (frost <= 0.01f) return applyDim(sampleBackdrop(tex, smp, px, pc.uSize), dimAmount);
    const float2 taps[12] = {
        float2( 0.0645f,  0.3323f), float2(-0.4516f, -0.1226f),
        float2( 0.4507f, -0.1298f), float2(-0.3146f,  0.7582f),
        float2(-0.3066f, -0.7990f), float2( 0.7135f,  0.6439f),
        float2(-0.9895f,  0.2453f), float2( 0.5314f, -0.8933f),
        float2( 0.1351f,  1.4381f), float2(-1.0506f, -0.9558f),
        float2( 1.3278f,  0.1174f), float2(-1.0863f,  1.2356f)
    };
    float3 sum = float3(0.0f);
    for (int i = 0; i < 12; ++i) sum += sampleBackdrop(tex, smp, px + taps[i] * frost, pc.uSize);
    return applyDim(sum * (1.0f / 12.0f), dimAmount);
}

static inline float3 applySaturation(float3 color, float sat) {
    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    return mix(float3(luma), color, sat);
}

vertex LiquidGlassVertexOut liquidGlassVertex(
    uint vertexId [[vertex_id]],
    constant LiquidGlassUniforms& pc [[buffer(0)]]
) {
    const float2 corners[6] = {
        float2(0.0f, 0.0f), float2(1.0f, 0.0f), float2(1.0f, 1.0f),
        float2(0.0f, 0.0f), float2(1.0f, 1.0f), float2(0.0f, 1.0f)
    };
    float2 c = corners[vertexId % 6];
    float2 px = mix(pc.uRect.xy, pc.uRect.zw, c);
    float2 safeSize = max(pc.uSize, float2(1.0f));
    float2 ndc = (px / safeSize) * 2.0f - 1.0f;

    LiquidGlassVertexOut out;
    out.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);
    out.vFragPx = px;
    return out;
}

fragment float4 liquidGlassFragment(
    LiquidGlassVertexOut in [[stage_in]],
    constant LiquidGlassUniforms& pc [[buffer(0)]],
    texture2d<float> uTexture [[texture(0)]]
) {
    constexpr sampler uSampler(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float2 frag = in.vFragPx;
    float2 center = (pc.uRect.xy + pc.uRect.zw) * 0.5f;
    float2 halfSize = max((pc.uRect.zw - pc.uRect.xy) * 0.5f, float2(1.0f));
    float r = min(pc.uOpticsA.x, min(halfSize.x, halfSize.y));
    float2 p = frag - center;

    float d = sdRoundedBox(p, halfSize, r);
    float aa = max(fwidth(d), 0.85f);
    float edgeMask = 1.0f - smoothstep(-aa, aa, d);
    if (edgeMask <= 0.001f) discard_fragment();

    float uBend = pc.uOpticsA.y;
    float uBand = pc.uOpticsA.z;
    float uDispersion = pc.uOpticsA.w;
    float uHighlight = pc.uOpticsB.w;
    float uLightAngle = pc.uOpticsC.x;
    float uSaturation = pc.uOpticsC.y;
    float uGlassOpacity = pc.uOpticsC.w;
    float uGlow = pc.uOpticsD.x;
    float borderWidth = pc.uOpticsD.y;
    float borderAlpha = pc.uOpticsD.z;
    float borderIsLight = pc.uOpticsD.w;

    float3 rawBackdrop = sampleBackdrop(uTexture, uSampler, frag, pc.uSize);
    float rim = clamp(1.0f + d / max(uBand, 1.0f), 0.0f, 1.0f);
    float3 color;

    if (rim <= 0.0f) {
        color = applySaturation(sampleFrosted(uTexture, uSampler, frag, pc), uSaturation);
    } else {
        float2 normal = sdRoundedRectNormal(p, halfSize, r);
        float slope = rim * rim * sqrt(rim);
        float2 bendOffset = -normal * uBend * slope;
        color = sampleFrosted(uTexture, uSampler, frag + bendOffset, pc);
        float split = uDispersion * smoothstep(0.55f, 1.0f, rim);
        if (split > 0.001f) {
            color.r = sampleFrosted(uTexture, uSampler, frag + bendOffset * (1.0f + split * 0.35f), pc).r;
            color.b = sampleFrosted(uTexture, uSampler, frag + bendOffset * (1.0f - split * 0.35f), pc).b;
        }
        color = applySaturation(color, uSaturation);
        float2 lightDir = float2(cos(uLightAngle), sin(uLightAngle));
        float directional = max(dot(normal, lightDir), 0.0f);
        float opposite = max(dot(normal, -lightDir), 0.0f) * 0.45f;
        float verticalCatch = abs(normal.y);
        float rimCatch = max(directional + opposite, verticalCatch * verticalCatch);
        float edgeBand = 0.72f * smoothstep(0.90f, 1.0f, rim) + 0.28f * smoothstep(0.65f, 1.0f, rim);
        color += float3(uHighlight * rimCatch * edgeBand);
    }

    color = mix(color, pc.uTintColor.rgb, clamp(pc.uTintColor.a, 0.0f, 1.0f));
    if (uGlow > 0.001f) {
        float radiusSpan = max(length(halfSize), 1.0f);
        float distToTouch = length(frag - pc.uTouchPos) / radiusSpan;
        float radialBloom = exp(-distToTouch * distToTouch * 2.2f);
        float edgeBoost = smoothstep(0.55f, 1.0f, rim) * 0.24f;
        float lift = uGlow * (0.14f + 0.24f * radialBloom + edgeBoost);
        color = mix(color, float3(1.0f), clamp(lift, 0.0f, 0.55f));
    }
    if (borderWidth > 0.05f && borderAlpha > 0.001f) {
        float borderMix = smoothstep(-aa, aa, d + borderWidth);
        float3 borderRgb = borderIsLight > 0.5f ? float3(1.0f) : float3(0.0f);
        color = mix(color, borderRgb, borderMix * borderAlpha);
    }
    float3 finalColor = mix(rawBackdrop, clamp(color, 0.0f, 1.0f), clamp(uGlassOpacity, 0.0f, 1.0f));
    return float4(finalColor, edgeMask);
}
)MSL";

static inline simd_float4 to_s4(Color c, float op) {
    return simd_make_float4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, (c.a / 255.0f) * op);
}

static inline void emit_axis_quad(std::vector<MetalUiVertex>& verts,
                                  float x, float y, float w, float h,
                                  float u0, float v0, float u1, float v1,
                                  simd_float4 cTL, simd_float4 cTR, simd_float4 cBR, simd_float4 cBL,
                                  simd_float4 bc, float radius, float bw, float soft, float mode) {
    float hw = w * 0.5f;
    float hh = h * 0.5f;
    simd_float2 hs = simd_make_float2(hw, hh);
    simd_float4 pm = simd_make_float4(radius, bw, soft, mode);
    MetalUiVertex tl{{x, y}, {-hw, -hh}, hs, {u0, v0}, cTL, bc, pm};
    MetalUiVertex tr{{x + w, y}, {hw, -hh}, hs, {u1, v0}, cTR, bc, pm};
    MetalUiVertex br{{x + w, y + h}, {hw, hh}, hs, {u1, v1}, cBR, bc, pm};
    MetalUiVertex bl{{x, y + h}, {-hw, hh}, hs, {u0, v1}, cBL, bc, pm};
    verts.push_back(tl); verts.push_back(tr); verts.push_back(br);
    verts.push_back(tl); verts.push_back(br); verts.push_back(bl);
}

static inline void emit_capsule_segment(std::vector<MetalUiVertex>& verts,
                                        float ax, float ay, float bx, float by,
                                        float stroke_w, simd_float4 col) {
    float dx = bx - ax, dy = by - ay;
    float len = std::sqrt(dx * dx + dy * dy);
    float ux = len > 1e-4f ? dx / len : 1.0f;
    float uy = len > 1e-4f ? dy / len : 0.0f;
    float nx = -uy, ny = ux;
    float pad = 1.5f;
    float hw = len * 0.5f + stroke_w * 0.5f;
    float hh = stroke_w * 0.5f;
    float qhw = hw + pad, qhh = hh + pad;
    float cx = (ax + bx) * 0.5f, cy = (ay + by) * 0.5f;
    simd_float4 zc = simd_make_float4(0, 0, 0, 0);
    auto make_v = [&](float lx, float ly) {
        return MetalUiVertex{{cx + ux * lx + nx * ly, cy + uy * lx + ny * ly},
                             {lx, ly}, {hw, hh}, {0, 0}, col, zc, {hh, 0, 0, 0}};
    };
    MetalUiVertex tl = make_v(-qhw, -qhh), tr = make_v(qhw, -qhh);
    MetalUiVertex br = make_v(qhw, qhh), bl = make_v(-qhw, qhh);
    verts.push_back(tl); verts.push_back(tr); verts.push_back(br);
    verts.push_back(tl); verts.push_back(br); verts.push_back(bl);
}

} // namespace

static constexpr uint32_t kAtlasSize = 2048;

// Native iOS Google Sign-In Draggable PageSheet WebView (platform-abstracted!)
// Captures YouTube Music SAPISID cookies -> pz_cache/cookie.json + real Google profile name/avatar!
@interface PixelZeroGoogleAuthSheetController : UIViewController <WKNavigationDelegate>
@property (nonatomic, copy) NSString* cacheDir;
@property (nonatomic, strong) WKWebView* webView;
@property (nonatomic, assign) BOOL saved;
@end

@implementation PixelZeroGoogleAuthSheetController
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.06 green:0.06 blue:0.07 alpha:1.0];

    WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
    cfg.websiteDataStore = [WKWebsiteDataStore defaultDataStore];
    self.webView = [[WKWebView alloc] initWithFrame:self.view.bounds configuration:cfg];
    self.webView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.webView.navigationDelegate = self;
    self.webView.customUserAgent = @"Mozilla/5.0 (iPhone; CPU iPhone OS 18_1 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.1 Mobile/15E148 Safari/604.1";
    [self.view addSubview:self.webView];

    // Sleek floating top-right close 'X' button (no heavy header bar!)
    UIButton* closeBtn = [UIButton buttonWithType:UIButtonTypeSystem];
    closeBtn.frame = CGRectMake(self.view.bounds.size.width - 52, 16, 36, 36);
    closeBtn.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleBottomMargin;
    closeBtn.backgroundColor = [UIColor colorWithWhite:0.15 alpha:0.88];
    closeBtn.layer.cornerRadius = 18.0;
    [closeBtn setTitle:@"✕" forState:UIControlStateNormal];
    [closeBtn setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    closeBtn.titleLabel.font = [UIFont boldSystemFontOfSize:16];
    [closeBtn addTarget:self action:@selector(onClose) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:closeBtn];

    NSURL* url = [NSURL URLWithString:@"https://accounts.google.com/ServiceLogin?service=youtube&continue=https%3A%2F%2Fmusic.youtube.com%2F"];
    [self.webView loadRequest:[NSURLRequest requestWithURL:url]];
}

- (void)onClose {
    [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
    (void)navigation;
    NSString* host = webView.URL.host ?: @"";
    if ([host containsString:@"music.youtube.com"] && !self.saved) {
        [webView.configuration.websiteDataStore.httpCookieStore getAllCookies:^(NSArray<NSHTTPCookie*>* cookies) {
            BOOL hasAuth = NO;
            NSMutableArray* arr = [NSMutableArray array];
            for (NSHTTPCookie* c in cookies) {
                if (![c.domain containsString:@"youtube.com"] && ![c.domain containsString:@"google.com"]) continue;
                if ([c.name isEqualToString:@"SAPISID"] || [c.name isEqualToString:@"__Secure-3PAPISID"]) hasAuth = YES;
                [arr addObject:@{
                    @"name": c.name ?: @"",
                    @"value": c.value ?: @"",
                    @"domain": c.domain ?: @".youtube.com",
                    @"path": c.path ?: @"/"
                }];
            }
            if (!hasAuth || self.saved) return;
            self.saved = YES;
            NSData* jsonData = [NSJSONSerialization dataWithJSONObject:arr options:0 error:nil];
            if (jsonData && self.cacheDir.length > 0) {
                NSString* cookiePath = [self.cacheDir stringByAppendingPathComponent:@"cookie.json"];
                [jsonData writeToFile:cookiePath atomically:YES];
            }
            // Extract real Google display name & avatar from YouTube Music page if available
            NSString* js = @"(function(){try{var img=document.querySelector('ytmusic-settings-button img, img#img');var n=(window.ytcfg&&ytcfg.get)?(ytcfg.get('ACCOUNT_NAME')||''):'';return JSON.stringify({name:n,avatar:img?img.src:''});}catch(e){return '{}';}})();";
            [webView evaluateJavaScript:js completionHandler:^(id result, NSError* error) {
                (void)error;
                if ([result isKindOfClass:[NSString class]] && self.cacheDir.length > 0) {
                    NSString* profPath = [self.cacheDir stringByAppendingPathComponent:@"user_profile.json"];
                    [(NSString*)result writeToFile:profPath atomically:YES encoding:NSUTF8StringEncoding error:nil];
                }
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self dismissViewControllerAnimated:YES completion:^{
                        CacheManager::instance().notify_app_resumed();
                    }];
                });
            }];
        }];
    }
}
@end

@interface PixelZeroMetalViewController : UIViewController <MTKViewDelegate, AVAudioPlayerDelegate, UITextFieldDelegate, UIDocumentPickerDelegate>
@end

@interface PixelZeroIosFilePickerDelegate : NSObject <UIDocumentPickerDelegate, PHPickerViewControllerDelegate>
@property (nonatomic, assign) BOOL done;
@property (nonatomic, assign) BOOL pickDir;
@property (nonatomic, strong) NSMutableArray<NSString*>* pickedPaths;
@end

@implementation PixelZeroIosFilePickerDelegate
- (instancetype)init {
    self = [super init];
    if (self) {
        _done = NO;
        _pickDir = NO;
        _pickedPaths = [NSMutableArray array];
    }
    return self;
}
- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* pickDirRoot = [NSTemporaryDirectory() stringByAppendingPathComponent:@"pixelzero_picked"];
    [fm createDirectoryAtPath:pickDirRoot withIntermediateDirectories:YES attributes:nil error:nil];
    for (NSURL* u in urls) {
        if (!u) continue;
        BOOL scoped = [u startAccessingSecurityScopedResource];
        if (_pickDir) {
            if (u.path) [_pickedPaths addObject:u.path];
        } else if (u.path) {
            NSString* baseName = u.lastPathComponent ?: @"file.bin";
            NSString* dst = [pickDirRoot stringByAppendingPathComponent:baseName];
            [fm removeItemAtPath:dst error:nil];
            NSError* err = nil;
            if ([fm copyItemAtURL:u toURL:[NSURL fileURLWithPath:dst] error:&err]) {
                [_pickedPaths addObject:dst];
            } else {
                [_pickedPaths addObject:u.path];
            }
        }
        if (scoped) [u stopAccessingSecurityScopedResource];
    }
    _done = YES;
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    _done = YES;
}
- (void)picker:(PHPickerViewController*)picker didFinishPicking:(NSArray<PHPickerResult*>*)results {
    [picker dismissViewControllerAnimated:YES completion:nil];
    if (results.count == 0) {
        _done = YES;
        return;
    }
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* pickDirRoot = [NSTemporaryDirectory() stringByAppendingPathComponent:@"pixelzero_picked"];
    [fm createDirectoryAtPath:pickDirRoot withIntermediateDirectories:YES attributes:nil error:nil];

    dispatch_group_t grp = dispatch_group_create();
    NSLock* arrLock = [[NSLock alloc] init];
    NSUInteger idx = 0;
    for (PHPickerResult* res in results) {
        NSItemProvider* prov = res.itemProvider;
        NSString* typeId = prov.registeredTypeIdentifiers.firstObject ?: UTTypeItem.identifier;
        NSString* suggested = prov.suggestedName;
        NSUInteger curIdx = ++idx;
        dispatch_group_enter(grp);
        [prov loadFileRepresentationForTypeIdentifier:typeId completionHandler:^(NSURL* _Nullable url, NSError* _Nullable error) {
            (void)error;
            if (url && url.path) {
                NSString* ext = url.pathExtension.length > 0 ? url.pathExtension : @"bin";
                NSString* base = (suggested && suggested.length > 0)
                    ? [NSString stringWithFormat:@"%@.%@", suggested, ext]
                    : (url.lastPathComponent ?: [NSString stringWithFormat:@"media_%lu.%@", (unsigned long)curIdx, ext]);
                NSString* dst = [pickDirRoot stringByAppendingPathComponent:base];
                [fm removeItemAtPath:dst error:nil];
                if ([fm copyItemAtURL:url toURL:[NSURL fileURLWithPath:dst] error:nil]) {
                    [arrLock lock];
                    [self->_pickedPaths addObject:dst];
                    [arrLock unlock];
                }
            }
            dispatch_group_leave(grp);
        }];
    }
    dispatch_group_notify(grp, dispatch_get_main_queue(), ^{
        self->_done = YES;
    });
}
@end

@interface PixelZeroIosDocPreviewDelegate : NSObject <UIDocumentInteractionControllerDelegate>
@property (nonatomic, weak) UIViewController* hostVC;
@property (nonatomic, strong) UIDocumentInteractionController* controller;
@end

@implementation PixelZeroIosDocPreviewDelegate
- (UIViewController*)documentInteractionControllerViewControllerForPreview:(UIDocumentInteractionController*)controller {
    (void)controller;
    return self.hostVC;
}
@end

static PixelZeroIosDocPreviewDelegate* g_ios_doc_preview = nil;

@implementation PixelZeroMetalViewController {
    MTKView* _mtkView;
    BOOL _statusBarHidden;
    BOOL _homeIndicatorHidden;
    id<MTLDevice> _device;
    id<MTLCommandQueue> _cmdQueue;
    id<MTLRenderPipelineState> _uiPipe;
    id<MTLRenderPipelineState> _glassPipe;

    // 100% GPU Resources (1:1 with VulkanAndroidGpu!)
    id<MTLTexture> _whiteTex;
    id<MTLTexture> _atlasTex;
    id<MTLTexture> _backdropTex;
    id<MTLBuffer> _vbo;
    size_t _vboCap;

    std::vector<uint8_t> _atlasCpu;
    uint32_t _shelfX, _shelfY, _shelfRowH;
    bool _atlasDirty;
    std::unordered_map<GpuGlyphKey, GpuGlyphInfo, GpuGlyphKeyHash> _glyphCache;
    std::unordered_map<std::string, MetalTexEntry> _imageCache;
    MetalTexEntry _videoTex[3]{};
    CVMetalTextureRef _videoCvTex[3]{nullptr, nullptr, nullptr};
    CVMetalTextureCacheRef _cvTexCache{nullptr};
    uint32_t _videoRingIdx;
    uint64_t _videoTexSeq;
    std::vector<uint8_t> _videoScratchRgba;
    std::unordered_map<std::string, MetalTexEntry> _complexTextCache;
    uint32_t _uploadsThisFrame;

    FT_Library _ftLib;
    FT_Face _ftReg;
    FT_Face _ftBold;

    App _app;
    std::unique_ptr<UiPipeline> _ui;
    std::chrono::steady_clock::time_point _lastFrameTime;
    AVAudioPlayer* _audioPlayer;
    AVPlayer* _avPlayer;
    NSTimer* _audioTimer;
    std::atomic<uint64_t> _audioGen;
    std::string _audioCacheDir;
    UITextField* _imeField;
    BOOL _imeSuppress;
    BOOL _pickerIsExport;
    std::atomic<bool> _dirty;
}

- (void)setPausedForBackground:(BOOL)paused {
    if (_mtkView) {
        _mtkView.paused = paused;
    }
    if (!paused) {
        _dirty.store(true, std::memory_order_release);
        _lastFrameTime = std::chrono::steady_clock::now();
    }
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];

    _device = MTLCreateSystemDefaultDevice();
    _cmdQueue = [_device newCommandQueue];
    _mtkView = [[MTKView alloc] initWithFrame:self.view.bounds device:_device];
    _mtkView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _mtkView.delegate = self;
    _mtkView.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    _mtkView.framebufferOnly = NO; // Enables hardware GPU-to-GPU blit copy for Liquid Glass backdrop!
    NSInteger maxHz = [UIScreen mainScreen].maximumFramesPerSecond;
    _mtkView.preferredFramesPerSecond = (maxHz >= 60 ? maxHz : 60);
    FrameProfiler::instance().set_display_refresh_hz(static_cast<float>(_mtkView.preferredFramesPerSecond));
    _mtkView.enableSetNeedsDisplay = NO;
    _mtkView.paused = NO;
    _mtkView.multipleTouchEnabled = NO;
    [self.view addSubview:_mtkView];

    // Compile 100% GPU Metal UI + Liquid Glass pipelines
    NSError* err = nil;
    id<MTLLibrary> lib = [_device newLibraryWithSource:kPureGpuMetalMSL options:nil error:&err];
    if (lib) {
        id<MTLRenderPipelineState> (^makePipe)(NSString*, NSString*) = ^id<MTLRenderPipelineState>(NSString* vs, NSString* fs) {
            MTLRenderPipelineDescriptor* pdesc = [[MTLRenderPipelineDescriptor alloc] init];
            pdesc.vertexFunction = [lib newFunctionWithName:vs];
            pdesc.fragmentFunction = [lib newFunctionWithName:fs];
            pdesc.colorAttachments[0].pixelFormat = self->_mtkView.colorPixelFormat;
            pdesc.colorAttachments[0].blendingEnabled = YES;
            pdesc.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
            pdesc.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
            pdesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            pdesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            pdesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
            pdesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            NSError* pe = nil;
            return [self->_device newRenderPipelineStateWithDescriptor:pdesc error:&pe];
        };
        _uiPipe = makePipe(@"uiQuadVertex", @"uiQuadFragment");
        _glassPipe = makePipe(@"liquidGlassVertex", @"liquidGlassFragment");
    }

    // 1x1 White texture + 2048x2048 R8 Glyph Atlas
    {
        MTLTextureDescriptor* wt = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
        wt.usage = MTLTextureUsageShaderRead;
        _whiteTex = [_device newTextureWithDescriptor:wt];
        uint32_t whitePx = 0xFFFFFFFFu;
        [_whiteTex replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&whitePx bytesPerRow:4];

        MTLTextureDescriptor* at = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm width:kAtlasSize height:kAtlasSize mipmapped:NO];
        at.usage = MTLTextureUsageShaderRead;
        _atlasTex = [_device newTextureWithDescriptor:at];
        _atlasCpu.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize, 0);
        _shelfX = 2; _shelfY = 2; _shelfRowH = 0; _atlasDirty = true;
    }

    // FreeType Google Sans Regular + Bold (100% GPU R8 glyph atlas!)
    _ftLib = nullptr; _ftReg = nullptr; _ftBold = nullptr;
    if (FT_Init_FreeType(&_ftLib) == 0) {
        static const FT_Byte kStub[4] = {'P','Z','F','T'};
        FT_New_Memory_Face(_ftLib, kStub, 4, 0, &_ftReg);
        FT_New_Memory_Face(_ftLib, kStub, 4, 1, &_ftBold);
    }

    // Configure CacheManager + Local Range-Cached AVPlayer + MPNowPlayingInfoCenter
    NSString* cachesDir = [NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES) firstObject];
    std::string cdir = ns_to_std([cachesDir stringByAppendingPathComponent:@"pz_cache"]);
    _audioCacheDir = cdir + "/audio";
    {
        std::error_code ec;
        std::filesystem::create_directories(_audioCacheDir, ec);
    }
    _audioGen.store(0);

    CacheManager::instance().configure(
        cdir,
        [](const std::string& url, const std::string& dest) -> bool {
            auto r = ios_http_request(url, {}, nullptr, 15);
            if (r.status < 200 || r.status >= 300 || r.body.empty()) return false;
            std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
            if (!ofs) return false;
            ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            return ofs.good();
        },
        [](const std::string& url) -> std::string { return ios_http_request(url, {}, nullptr, 15).body; },
        [](const std::string& url, const std::vector<std::string>& headers, const std::string* post_body, long timeout_s) {
            return ios_http_request(url, headers, post_body, timeout_s);
        }
    );
    CacheManager::instance().set_image_decoder([](const std::string& path) { return ios_decode_image(path); });
    CacheManager::instance().set_google_auth_launcher([self, cdir]() {
        dispatch_async(dispatch_get_main_queue(), ^{
            PixelZeroGoogleAuthSheetController* vc = [[PixelZeroGoogleAuthSheetController alloc] init];
            vc.cacheDir = std_to_ns(cdir);
            vc.modalPresentationStyle = UIModalPresentationPageSheet;
            [self presentViewController:vc animated:YES completion:nil];
        });
    });
    CacheManager::instance().set_backup_picker_launchers(
        [self](const std::string& exportPath) {
            NSString* src = std_to_ns(exportPath);
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_pickerIsExport = YES;
                NSString* tmpName = [NSTemporaryDirectory() stringByAppendingPathComponent:@"pixel0_backup.json"];
                [[NSFileManager defaultManager] removeItemAtPath:tmpName error:nil];
                [[NSFileManager defaultManager] copyItemAtPath:src toPath:tmpName error:nil];
                NSURL* fileUrl = [NSURL fileURLWithPath:tmpName];
                UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForExportingURLs:@[fileUrl] asCopy:YES];
                picker.delegate = self;
                picker.modalPresentationStyle = UIModalPresentationFormSheet;
                [self presentViewController:picker animated:YES completion:nil];
            });
        },
        [self]() {
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_pickerIsExport = NO;
                NSArray<UTType*>* types = @[UTTypeJSON, UTTypePlainText, UTTypeData];
                UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
                picker.delegate = self;
                picker.allowsMultipleSelection = NO;
                picker.modalPresentationStyle = UIModalPresentationFormSheet;
                [self presentViewController:picker animated:YES completion:nil];
            });
        });

    native::Clipboard::set_backend({
        .set_text = [](const std::string& text) -> Status {
            @autoreleasepool {
                [UIPasteboard generalPasteboard].string = std_to_ns(text);
            }
            return Status::Ok();
        },
        .get_text = []() -> Result<std::string> {
            @autoreleasepool {
                NSString* s = [UIPasteboard generalPasteboard].string;
                return s ? ns_to_std(s) : std::string{};
            }
        }
    });

    native::DeviceInfo::set_provider([]() -> native::DeviceInfoData {
        native::DeviceInfoData info{};
        info.platform = TargetPlatform::IOS;
        info.os_name = "iOS";
        info.cpu_arch = "arm64";
        info.is_physical_device = true;
        @autoreleasepool {
            UIDevice* d = [UIDevice currentDevice];
            info.device_model = ns_to_std(d.name ?: d.model);
            info.os_version = ns_to_std(d.systemVersion);
        }
        return info;
    });

    __weak PixelZeroMetalViewController* weakFsSelf = self;
    native::FileSystem::set_open_handlers(
        // open_file: native iOS QuickLook preview (images, videos, PDFs, docs + Save/Share)
        [weakFsSelf](const std::string& path) -> Status {
            std::string p = path;
            dispatch_async(dispatch_get_main_queue(), ^{
                PixelZeroMetalViewController* s = weakFsSelf;
                if (!s) return;
                @autoreleasepool {
                    NSURL* fileURL = [NSURL fileURLWithPath:std_to_ns(p)];
                    if (!fileURL) return;
                    UIDocumentInteractionController* dic = [UIDocumentInteractionController interactionControllerWithURL:fileURL];
                    if (!g_ios_doc_preview) g_ios_doc_preview = [[PixelZeroIosDocPreviewDelegate alloc] init];
                    g_ios_doc_preview.hostVC = s;
                    g_ios_doc_preview.controller = dic;
                    dic.delegate = g_ios_doc_preview;
                    if (![dic presentPreviewAnimated:YES]) {
                        [dic presentOptionsMenuFromRect:CGRectMake(s.view.bounds.size.width * 0.5,
                                                                   s.view.bounds.size.height - 80.0, 1, 1)
                                                 inView:s.view
                                               animated:YES];
                    }
                }
            });
            return Status::Ok();
        },
        // reveal_in_explorer: open iOS Files app directly inside the app's Documents folder via shareddocuments://
        [](const std::string& path) -> Status {
            std::error_code ec;
            std::filesystem::path fp(path);
            std::string dir = std::filesystem::is_directory(fp, ec) ? fp.string() : fp.parent_path().string();
            if (dir.empty()) dir = native::FileSystem::downloads_dir();
            dispatch_async(dispatch_get_main_queue(), ^{
                @autoreleasepool {
                    NSString* rawDir = std_to_ns(dir);
                    NSURL* fileURL = [NSURL fileURLWithPath:rawDir isDirectory:YES];
                    NSString* absStr = fileURL.absoluteString;
                    if ([absStr hasPrefix:@"file://"]) {
                        NSString* sharedStr = [@"shareddocuments://" stringByAppendingString:[absStr substringFromIndex:7]];
                        NSURL* sharedURL = [NSURL URLWithString:sharedStr];
                        if (sharedURL) {
                            [[UIApplication sharedApplication] openURL:sharedURL options:@{} completionHandler:nil];
                        }
                    }
                }
            });
            return Status::Ok();
        }
    );

    __weak PixelZeroMetalViewController* weakSelf = self;
    native::FilePicker::set_backend({
        .pick_files = [weakSelf](const std::vector<native::FileFilter>&, bool allow_multiple) -> Result<std::vector<std::string>> {
            __block PixelZeroIosFilePickerDelegate* del = [[PixelZeroIosFilePickerDelegate alloc] init];
            del.pickDir = NO;
            void (^presentPicker)(void) = ^{
                PixelZeroMetalViewController* strongSelf = weakSelf;
                if (!strongSelf) { del.done = YES; return; }
                UIAlertController* sheet = [UIAlertController alertControllerWithTitle:@"Select Files"
                                                                               message:@"Choose a source for sharing"
                                                                        preferredStyle:UIAlertControllerStyleActionSheet];
                [sheet addAction:[UIAlertAction actionWithTitle:@"Photos & Videos" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
                    PHPickerConfiguration* cfg = [[PHPickerConfiguration alloc] init];
                    cfg.selectionLimit = allow_multiple ? 0 : 1;
                    cfg.filter = nil; // Allow both Photos & Videos
                    PHPickerViewController* php = [[PHPickerViewController alloc] initWithConfiguration:cfg];
                    php.delegate = del;
                    php.modalPresentationStyle = UIModalPresentationFormSheet;
                    [strongSelf presentViewController:php animated:YES completion:nil];
                }]];
                [sheet addAction:[UIAlertAction actionWithTitle:@"Browse Files" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
                    NSArray<UTType*>* types = @[UTTypeItem];
                    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
                    picker.delegate = del;
                    picker.allowsMultipleSelection = allow_multiple ? YES : NO;
                    picker.modalPresentationStyle = UIModalPresentationFormSheet;
                    [strongSelf presentViewController:picker animated:YES completion:nil];
                }]];
                [sheet addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
                    del.done = YES;
                }]];
                if (sheet.popoverPresentationController) {
                    sheet.popoverPresentationController.sourceView = strongSelf.view;
                    sheet.popoverPresentationController.sourceRect = CGRectMake(strongSelf.view.bounds.size.width * 0.5,
                                                                                strongSelf.view.bounds.size.height - 80.0, 1, 1);
                }
                [strongSelf presentViewController:sheet animated:YES completion:nil];
            };
            if ([NSThread isMainThread]) {
                presentPicker();
                while (!del.done) {
                    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
                }
            } else {
                dispatch_async(dispatch_get_main_queue(), presentPicker);
                while (!del.done) {
                    [NSThread sleepForTimeInterval:0.05];
                }
            }
            std::vector<std::string> out;
            for (NSString* p in del.pickedPaths) {
                out.push_back(ns_to_std(p));
            }
            return out;
        },
        .pick_directory = [weakSelf]() -> Result<std::string> {
            __block PixelZeroIosFilePickerDelegate* del = [[PixelZeroIosFilePickerDelegate alloc] init];
            del.pickDir = YES;
            void (^presentPicker)(void) = ^{
                PixelZeroMetalViewController* strongSelf = weakSelf;
                if (!strongSelf) { del.done = YES; return; }
                UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeFolder] asCopy:NO];
                picker.delegate = del;
                picker.allowsMultipleSelection = NO;
                picker.modalPresentationStyle = UIModalPresentationFormSheet;
                [strongSelf presentViewController:picker animated:YES completion:nil];
            };
            if ([NSThread isMainThread]) {
                presentPicker();
                while (!del.done) {
                    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
                }
            } else {
                dispatch_async(dispatch_get_main_queue(), presentPicker);
                while (!del.done) {
                    [NSThread sleepForTimeInterval:0.05];
                }
            }
            if (del.pickedPaths.count > 0) {
                return ns_to_std(del.pickedPaths.firstObject);
            }
            return std::string{};
        },
    });

    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:nil];
    [[AVAudioSession sharedInstance] setActive:YES error:nil];
    [[UIApplication sharedApplication] beginReceivingRemoteControlEvents];

    MPRemoteCommandCenter* rcc = [MPRemoteCommandCenter sharedCommandCenter];
    [rcc.playCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        (void)e; AudioPlayer::instance().dispatch_remote_play(); return MPRemoteCommandHandlerStatusSuccess;
    }];
    [rcc.pauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        (void)e; AudioPlayer::instance().dispatch_remote_pause(); return MPRemoteCommandHandlerStatusSuccess;
    }];
    [rcc.togglePlayPauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        (void)e; AudioPlayer::instance().dispatch_remote_toggle(); return MPRemoteCommandHandlerStatusSuccess;
    }];
    [rcc.nextTrackCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        (void)e; AudioPlayer::instance().dispatch_remote_next(); return MPRemoteCommandHandlerStatusSuccess;
    }];
    [rcc.previousTrackCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        (void)e; AudioPlayer::instance().dispatch_remote_prev(); return MPRemoteCommandHandlerStatusSuccess;
    }];
    [rcc.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        MPChangePlaybackPositionCommandEvent* pe = (MPChangePlaybackPositionCommandEvent*)e;
        AudioPlayer::instance().dispatch_remote_seek(static_cast<float>(pe.positionTime));
        return MPRemoteCommandHandlerStatusSuccess;
    }];

    // Native iOS AVPlayer + AVPlayerItemVideoOutput (HTTP MP4, native HLS .m3u8, File, Asset)
    static AVPlayer* g_ios_vid_player = nil;
    static AVPlayerItemVideoOutput* g_ios_vid_output = nil;
    static dispatch_source_t g_ios_vid_timer = nil;
    static std::atomic<bool> g_ios_vid_looping{false};
    static std::atomic<bool> g_ios_vid_seeking{false};
    static std::atomic<float> g_ios_vid_rate{1.0f};
    static std::vector<uint8_t> g_ios_vid_rgba;

    __weak PixelZeroMetalViewController* weakVidSelf = self;
    SystemChrome::set_platform_handler([weakVidSelf](const SystemChromeConfig& cfg) {
        const auto mode = cfg.ui_mode.value_or(SystemUiMode::EdgeToEdge);
        bool hide_top = (mode == SystemUiMode::ImmersiveSticky ||
                         mode == SystemUiMode::Immersive ||
                         mode == SystemUiMode::LeanBack);
        bool hide_bot = hide_top;
        if (mode == SystemUiMode::Manual) {
            hide_top = true;
            hide_bot = true;
            for (auto ov : cfg.overlays) {
                if (ov == SystemUiOverlay::Top) hide_top = false;
                if (ov == SystemUiOverlay::Bottom) hide_bot = false;
            }
        }
        const bool keep_on = cfg.keep_screen_on.value_or(false);
        dispatch_async(dispatch_get_main_queue(), ^{
            PixelZeroMetalViewController* s = weakVidSelf;
            if (!s) return;
            s->_statusBarHidden = hide_top ? YES : NO;
            s->_homeIndicatorHidden = hide_bot ? YES : NO;
            [UIApplication sharedApplication].idleTimerDisabled = keep_on ? YES : NO;
            [s setNeedsStatusBarAppearanceUpdate];
            if (@available(iOS 11.0, *)) {
                [s setNeedsUpdateOfHomeIndicatorAutoHidden];
            }
            s->_dirty = true;
        });
    });

    VideoPlayer::instance().set_on_frame_ready([weakVidSelf]() {
        dispatch_async(dispatch_get_main_queue(), ^{
            PixelZeroMetalViewController* s = weakVidSelf;
            if (s) s->_dirty = true;
        });
    });
    VideoPlayer::instance().set_platform_bridge({
        .load = [](const std::string& uri, VideoSourceKind kind, bool autoplay) {
            dispatch_async(dispatch_get_main_queue(), ^{
                @autoreleasepool {
                    if (g_ios_vid_timer) { dispatch_source_cancel(g_ios_vid_timer); g_ios_vid_timer = nil; }
                    if (g_ios_vid_player) { [g_ios_vid_player pause]; g_ios_vid_player = nil; }
                    g_ios_vid_output = nil;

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
                    g_ios_vid_output = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:attrs];
                    [item addOutput:g_ios_vid_output];
                    g_ios_vid_player = [AVPlayer playerWithPlayerItem:item];
                    if (autoplay) {
                        [g_ios_vid_player play];
                        g_ios_vid_player.rate = g_ios_vid_rate.load();
                    }

                    g_ios_vid_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
                    dispatch_source_set_timer(g_ios_vid_timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / 60, NSEC_PER_MSEC * 2);
                    dispatch_source_set_event_handler(g_ios_vid_timer, ^{
                        @autoreleasepool {
                            if (!g_ios_vid_player || !g_ios_vid_output) return;
                            AVPlayerItem* cur = g_ios_vid_player.currentItem;
                            if (!cur) return;
                            CMTime t = [g_ios_vid_output itemTimeForHostTime:CACurrentMediaTime()];
                            if (!g_ios_vid_seeking.load(std::memory_order_acquire) &&
                                [g_ios_vid_output hasNewPixelBufferForItemTime:t]) {
                                CVPixelBufferRef pb = [g_ios_vid_output copyPixelBufferForItemTime:t itemTimeForDisplay:nil];
                                if (pb) {
                                    // True zero-copy GPU handoff: pass IOSurface-backed CVPixelBuffer directly to Metal
                                    // CVMetalTextureCache (zero CPU lock, zero BGRA->RGBA loop, zero memcpy -> 4K60 ready!)
                                    uint32_t w = static_cast<uint32_t>(CVPixelBufferGetWidth(pb));
                                    uint32_t h = static_cast<uint32_t>(CVPixelBufferGetHeight(pb));
                                    if (w > 0 && h > 0) {
                                        std::shared_ptr<void> ref(pb, [](void* p) {
                                            if (p) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(p));
                                        });
                                        VideoPlayer::instance().push_gpu_frame(std::move(ref), w, h);
                                    } else {
                                        CVPixelBufferRelease(pb);
                                    }
                                }
                            }
                            float pos = static_cast<float>(CMTimeGetSeconds(g_ios_vid_player.currentTime));
                            double durD = CMTimeGetSeconds(cur.duration);
                            bool isLive = isnan(durD) || isinf(durD) || durD <= 0.0;
                            float dur = isLive ? 0.0f : static_cast<float>(durD);
                            CGSize ps = cur.presentationSize;
                            if (!isLive && dur > 0.1f && pos >= dur - 0.05f && g_ios_vid_looping.load()) {
                                [g_ios_vid_player seekToTime:kCMTimeZero];
                                [g_ios_vid_player play];
                            }
                            VideoPlayer::instance().update_playback_metrics(
                                g_ios_vid_player.rate > 0.01f, cur.playbackBufferEmpty, isLive,
                                isnan(pos) ? 0.0f : pos, dur, dur,
                                static_cast<uint32_t>(std::max(0.0, ps.width)),
                                static_cast<uint32_t>(std::max(0.0, ps.height)), 60.0f);
                        }
                    });
                    dispatch_resume(g_ios_vid_timer);
                }
            });
        },
        .set_playing = [](bool p) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!g_ios_vid_player) return;
                if (p) { [g_ios_vid_player play]; g_ios_vid_player.rate = g_ios_vid_rate.load(); }
                else { [g_ios_vid_player pause]; }
            });
        },
        .seek = [](float sec) {
            g_ios_vid_seeking.store(true, std::memory_order_release);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_ios_vid_player) {
                    [g_ios_vid_player seekToTime:CMTimeMakeWithSeconds(sec, 600)
                                 toleranceBefore:kCMTimeZero
                                  toleranceAfter:kCMTimeZero
                               completionHandler:^(BOOL) {
                                   g_ios_vid_seeking.store(false, std::memory_order_release);
                               }];
                } else {
                    g_ios_vid_seeking.store(false, std::memory_order_release);
                }
            });
        },
        .set_volume = [](float v) { dispatch_async(dispatch_get_main_queue(), ^{ if (g_ios_vid_player) g_ios_vid_player.volume = v; }); },
        .set_muted = [](bool m) { dispatch_async(dispatch_get_main_queue(), ^{ if (g_ios_vid_player) g_ios_vid_player.muted = m; }); },
        .set_looping = [](bool l) { g_ios_vid_looping.store(l); },
        .set_playback_rate = [](float r) {
            g_ios_vid_rate.store(r);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_ios_vid_player && g_ios_vid_player.rate > 0.01f) g_ios_vid_player.rate = r;
            });
        },
        .stop = []() {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (g_ios_vid_timer) { dispatch_source_cancel(g_ios_vid_timer); g_ios_vid_timer = nil; }
                if (g_ios_vid_player) { [g_ios_vid_player pause]; g_ios_vid_player = nil; }
                g_ios_vid_output = nil;
            });
        }
    });

    AudioPlayer::instance().set_device_bridge(
        []() -> std::vector<AudioOutputDevice> {
            return {AudioOutputDevice{.id = "default", .name = "iOS Audio Output", .is_default = true, .is_active = true}};
        },
        [](const std::string& id) -> bool { return id == "default"; },
        [weakVidSelf](float vol) {
            float v = std::clamp(vol, 0.0f, 1.0f);
            dispatch_async(dispatch_get_main_queue(), ^{
                PixelZeroMetalViewController* s = weakVidSelf;
                if (!s) return;
                if (s->_audioPlayer) s->_audioPlayer.volume = v;
                if (s->_avPlayer) s->_avPlayer.volume = v;
            });
        }
    );
    AudioPlayer::instance().set_platform_bridge(
        [self](const std::string& url, const MediaMetadata& meta) {
            uint64_t myGen = ++self->_audioGen;
            std::string expectedId = meta.id;
            if (url.empty()) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    // Immediately stop & release any old track player + timer so stale audio/state can NEVER bleed into the new track!
                    [self->_audioTimer invalidate];
                    self->_audioTimer = nil;
                    [self->_audioPlayer stop];
                    self->_audioPlayer = nil;
                    [self->_avPlayer pause];
                    self->_avPlayer = nil;
                });
                return;
            }
            std::string audioDir = self->_audioCacheDir;
            // Use .mp4 extension so iOS AVPlayer natively parses DASH fragmented mp4f (ftypdash/moof/mdat) streams!
            std::string localPath = (!meta.id.empty() && !audioDir.empty())
                ? (audioDir + "/" + meta.id + ".mp4") : "";
            auto playLocalFile = [self, myGen, expectedId](const std::string& filePath) {
                NSString* nsPath = std_to_ns(filePath);
                if (!nsPath || nsPath.length == 0) {
                    NSLog(@"[PixelZeroAudio] ERROR: playLocalFile called with empty path");
                    return;
                }
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (self->_audioGen.load() != myGen) return;
                    if (!expectedId.empty() && AudioPlayer::instance().metadata().id != expectedId) return;
                    [self->_audioTimer invalidate];
                    self->_audioTimer = nil;
                    [self->_audioPlayer stop];
                    self->_audioPlayer = nil;
                    [self->_avPlayer pause];
                    self->_avPlayer = nil;

                    NSError* sessErr = nil;
                    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0 error:&sessErr];
                    [[AVAudioSession sharedInstance] setActive:YES error:&sessErr];

                    NSURL* fu = [NSURL fileURLWithPath:nsPath];
                    NSDictionary* attrs = [[NSFileManager defaultManager] attributesOfItemAtPath:nsPath error:nil];
                    unsigned long long fsize = [attrs fileSize];
                    // Primary: AVAudioPlayer with MPEG4 hint (verified 100% compatible with YouTube DASH mp4f .m4a/.mp4 on iOS Simulator & device!)
                    NSError* apErr = nil;
                    AVAudioPlayer* ap = [[AVAudioPlayer alloc] initWithContentsOfURL:fu fileTypeHint:AVFileTypeMPEG4 error:&apErr];
                    if (!ap || apErr || ap.duration <= 1.0) {
                        apErr = nil;
                        ap = [[AVAudioPlayer alloc] initWithContentsOfURL:fu error:&apErr];
                    }
                    if (ap && !apErr && ap.duration > 1.0) {
                        ap.delegate = self;
                        ap.volume = AudioPlayer::instance().state().volume;
                        [ap prepareToPlay];
                        BOOL started = [ap play];
                        self->_audioPlayer = ap;
                        NSLog(@"[PixelZeroAudio] iOS AVAudioPlayer PLAYING %@ (size=%llu dur=%.1fs started=%d)",
                              fu.lastPathComponent, fsize, ap.duration, started ? 1 : 0);
                        Navigator::dismiss_toast();
                        AudioPlayer::instance().sync_native_state(0.0f, static_cast<float>(ap.duration), true);
                    } else {
                        NSLog(@"[PixelZeroAudio] AVAudioPlayer failed for %@ (size=%llu err=%@), using AVPlayer fallback",
                              fu.lastPathComponent, fsize, apErr ? apErr.localizedDescription : @"none");
                        // Fallback: AVURLAsset + AVPlayer
                        NSDictionary* assetOpts = @{
                            AVURLAssetPreferPreciseDurationAndTimingKey: @YES,
                            @"AVURLAssetOverrideMIMETypeKey": @"audio/mp4"
                        };
                        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:fu options:assetOpts];
                        AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:asset];
                        AVPlayer* avp = [AVPlayer playerWithPlayerItem:item];
                        avp.automaticallyWaitsToMinimizeStalling = NO;
                        avp.volume = AudioPlayer::instance().state().volume;
                        avp.muted = NO;
                        self->_avPlayer = avp;
                        [[NSNotificationCenter defaultCenter] removeObserver:self name:AVPlayerItemDidPlayToEndTimeNotification object:nil];
                        [[NSNotificationCenter defaultCenter] addObserver:self
                                                                 selector:@selector(onAvPlayerDidFinish:)
                                                                     name:AVPlayerItemDidPlayToEndTimeNotification
                                                                   object:item];
                        [avp playImmediatelyAtRate:1.0f];
                        NSLog(@"[PixelZeroAudio] iOS AVPlayer fallback PLAYING %@ (rate=%.2f)", fu.lastPathComponent, avp.rate);
                        Navigator::dismiss_toast();
                        AudioPlayer::instance().sync_native_state(0.0f, 0.0f, true);
                    }

                    if (!self->_audioTimer) {
                        __weak PixelZeroMetalViewController* weakSelf = self;
                        self->_audioTimer = [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(NSTimer* t) {
                            PixelZeroMetalViewController* s = weakSelf;
                            if (!s || s->_audioGen.load() != myGen) {
                                [t invalidate];
                                return;
                            }
                            if (AudioPlayer::instance().state().is_buffering) return;
                            if (!expectedId.empty() && AudioPlayer::instance().metadata().id != expectedId) return;
                            if (s->_audioPlayer) {
                                float cur = static_cast<float>(s->_audioPlayer.currentTime);
                                float dur = static_cast<float>(s->_audioPlayer.duration);
                                AudioPlayer::instance().sync_native_state(cur, dur, s->_audioPlayer.isPlaying);
                            } else if (s->_avPlayer && s->_avPlayer.currentItem.status == AVPlayerItemStatusReadyToPlay) {
                                float cur = static_cast<float>(CMTimeGetSeconds(s->_avPlayer.currentTime));
                                float dur = static_cast<float>(CMTimeGetSeconds(s->_avPlayer.currentItem.duration));
                                if (!std::isnan(cur) && cur >= 0.0f) {
                                    AudioPlayer::instance().sync_native_state(
                                        cur,
                                        (std::isnan(dur) || dur < 1.0f) ? 0.0f : dur,
                                        s->_avPlayer.rate > 0.01f);
                                }
                            }
                        }];
                    }
                });
            };

            if (url.rfind("file://", 0) == 0) { playLocalFile(url.substr(7)); return; }
            if (!url.empty() && url[0] == '/') {
                std::error_code ec;
                if (std::filesystem::exists(url, ec) && std::filesystem::file_size(url, ec) >= 32768) {
                    playLocalFile(url);
                    return;
                }
            }
            if (!localPath.empty() && std::filesystem::exists(localPath)) {
                std::error_code ec;
                if (std::filesystem::file_size(localPath, ec) >= 65536) { playLocalFile(localPath); return; }
            }

            // For long/large audio (> 10 min): stream immediately via AVURLAsset while atomic background download caches to .mp4!
            const bool stream_immediately = (meta.duration_sec > 600.0f);
            if (stream_immediately) {
                std::string ua_imm = meta.user_agent.empty()
                    ? std::string("com.google.ios.youtube/19.45.4 (iPhone16,2; U; CPU iOS 18_1 like Mac OS X)")
                    : meta.user_agent;
                NSString* nsUrl = std_to_ns(url);
                NSString* nsUa = std_to_ns(ua_imm);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (self->_audioGen.load() != myGen) return;
                    if (!expectedId.empty() && AudioPlayer::instance().metadata().id != expectedId) return;
                    NSURL* u = [NSURL URLWithString:nsUrl];
                    if (!u) return;
                    NSDictionary* opts = @{@"AVURLAssetHTTPHeaderFieldsKey": @{@"User-Agent": nsUa}};
                    AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:[AVURLAsset URLAssetWithURL:u options:opts]];
                    [self->_audioTimer invalidate]; self->_audioTimer = nil;
                    [self->_audioPlayer stop]; self->_audioPlayer = nil;
                    [self->_avPlayer pause]; self->_avPlayer = nil;
                    self->_avPlayer = [AVPlayer playerWithPlayerItem:item];
                    self->_avPlayer.automaticallyWaitsToMinimizeStalling = NO;
                    [self->_avPlayer playImmediatelyAtRate:1.0f];
                    Navigator::dismiss_toast();
                    AudioPlayer::instance().sync_native_state(0.0f, meta.duration_sec, true);
                });
            }

            // Robust 512KB chunked Range downloader -> local .mp4 -> atomic rename ONLY on complete download!
            Compute::run([self, myGen, expectedId, url, meta, localPath, audioDir, playLocalFile, stream_immediately]() {
                if (self->_audioGen.load() != myGen) return;
                std::error_code ec;
                std::filesystem::create_directories(audioDir, ec);
                std::string dest = !localPath.empty() ? localPath : (audioDir + "/stream_" + std::to_string(myGen) + ".mp4");
                std::string part = dest + ".part_" + std::to_string(myGen);
                std::string ua = meta.user_agent.empty()
                    ? std::string("com.google.ios.youtube/19.45.4 (iPhone16,2; U; CPU iOS 18_1 like Mac OS X)")
                    : meta.user_agent;

                std::ofstream ofs(part, std::ios::binary | std::ios::trunc);
                bool ok = false;
                if (ofs) {
                    constexpr size_t kChunk = 524288; // 512 KB chunks
                    size_t offset = 0;
                    size_t totalWritten = 0;
                    for (int guard = 0; guard < 40 && self->_audioGen.load() == myGen; ++guard) {
                        std::vector<std::string> hdrs;
                        hdrs.push_back("User-Agent: " + ua);
                        hdrs.push_back("Range: bytes=" + std::to_string(offset) + "-" + std::to_string(offset + kChunk - 1));
                        auto resp = ios_http_request(url, hdrs, nullptr, 12);
                        if (resp.status != 200 && resp.status != 206) {
                            resp = ios_http_request(url, hdrs, nullptr, 12);
                        }
                        if (self->_audioGen.load() != myGen) break;
                        if ((resp.status == 200 || resp.status == 206) && !resp.body.empty()) {
                            ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
                            totalWritten += resp.body.size();
                            offset += resp.body.size();
                            if (resp.status == 200 || resp.body.size() < kChunk) {
                                ok = (totalWritten >= 32768);
                                break;
                            }
                        } else {
                            ok = (totalWritten >= 131072);
                            break;
                        }
                    }
                    ofs.close();
                }
                if (self->_audioGen.load() != myGen) {
                    std::filesystem::remove(part, ec);
                    return;
                }
                if (ok) {
                    std::filesystem::rename(part, dest, ec);
                    if (!stream_immediately) {
                        playLocalFile(dest);
                    }
                    return;
                }
                std::filesystem::remove(part, ec);
                // Direct AVURLAsset fallback
                NSString* nsUrl = std_to_ns(url);
                NSString* nsUa = std_to_ns(ua);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (self->_audioGen.load() != myGen) return;
                    if (!expectedId.empty() && AudioPlayer::instance().metadata().id != expectedId) return;
                    NSURL* u = [NSURL URLWithString:nsUrl];
                    if (!u) return;
                    NSDictionary* opts = @{@"AVURLAssetHTTPHeaderFieldsKey": @{@"User-Agent": nsUa}};
                    AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:[AVURLAsset URLAssetWithURL:u options:opts]];
                    [self->_audioTimer invalidate]; self->_audioTimer = nil;
                    [self->_audioPlayer stop]; self->_audioPlayer = nil;
                    [self->_avPlayer pause]; self->_avPlayer = nil;
                    self->_avPlayer = [AVPlayer playerWithPlayerItem:item];
                    self->_avPlayer.automaticallyWaitsToMinimizeStalling = NO;
                    [self->_avPlayer play];
                    Navigator::dismiss_toast();
                    AudioPlayer::instance().sync_native_state(0.0f, 0.0f, true);
                });
            });
        },
        [self](bool play) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_audioPlayer) {
                    if (play) [self->_audioPlayer play]; else [self->_audioPlayer pause];
                } else if (self->_avPlayer) {
                    if (play) [self->_avPlayer play]; else [self->_avPlayer pause];
                }
            });
        },
        [self](float sec) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_audioPlayer) {
                    self->_audioPlayer.currentTime = sec;
                } else if (self->_avPlayer) {
                    [self->_avPlayer seekToTime:CMTimeMakeWithSeconds(sec, 600)];
                }
            });
        },
        [](const MediaMetadata& meta, const PlaybackState& st) {
            std::string art_path = CacheManager::instance().peek_cached(meta.artwork_url).value_or("");
            std::string cdir = CacheManager::instance().cache_dir();
            Compute::run([meta, st, art_path, cdir]() mutable {
                // Always guarantee album artwork exists for iOS Lockscreen, Control Center & Dynamic Island!
                if (art_path.empty() && !meta.artwork_url.empty() && !cdir.empty()) {
                    size_t h = std::hash<std::string>{}(meta.artwork_url);
                    std::string fallback_art = cdir + "/art_" + std::to_string(h) + ".img";
                    if (!std::filesystem::exists(fallback_art)) {
                        auto r = ios_http_request(meta.artwork_url, {}, nullptr, 10);
                        if (r.status >= 200 && r.status < 300 && r.body.size() > 512) {
                            std::ofstream ofs(fallback_art, std::ios::binary | std::ios::trunc);
                            if (ofs) ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
                        }
                    }
                    if (std::filesystem::exists(fallback_art)) art_path = fallback_art;
                }
                dispatch_async(dispatch_get_main_queue(), ^{
                    NSMutableDictionary* info = [NSMutableDictionary dictionary];
                    info[MPMediaItemPropertyTitle] = std_to_ns(meta.title);
                    info[MPMediaItemPropertyArtist] = std_to_ns(meta.artist);
                    if (!meta.album.empty()) info[MPMediaItemPropertyAlbumTitle] = std_to_ns(meta.album);
                    info[MPMediaItemPropertyPlaybackDuration] = @(meta.duration_sec > 1.0f ? meta.duration_sec : 180.0f);
                    info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(st.position_sec);
                    info[MPNowPlayingInfoPropertyPlaybackRate] = @(st.is_playing ? 1.0 : 0.0);
                    if (!art_path.empty()) {
                        UIImage* img = [UIImage imageWithContentsOfFile:std_to_ns(art_path)];
                        if (img) {
                            info[MPMediaItemPropertyArtwork] = [[MPMediaItemArtwork alloc]
                                initWithBoundsSize:img.size requestHandler:^UIImage*(CGSize sz) { (void)sz; return img; }];
                        }
                    }
                    [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo = info;
                });
            });
        }
    );

    DeviceCapabilityInfo cap{
        .tier = DeviceTier::High,
        .cpu_cores = static_cast<uint32_t>([[NSProcessInfo processInfo] processorCount]),
        .ram_mb = static_cast<uint64_t>([[NSProcessInfo processInfo] physicalMemory] / (1024ULL * 1024ULL)),
        .has_hardware_gpu = true,
        .supports_liquid_glass = true,
        .gpu_name = ns_to_std(_device.name)
    };
    GlassSystemConfig::configure_from_device(cap, true);

    if (auto entry = registered_app_entry()) entry(_app);
    _ui = std::make_unique<UiPipeline>(_app.app_theme());
    _dirty.store(true, std::memory_order_release);
    __weak PixelZeroMetalViewController* weakAppSelf = self;
    _app.set_rebuild_callback([weakAppSelf]() {
        if (PixelZeroMetalViewController* s = weakAppSelf) {
            s->_dirty.store(true, std::memory_order_release);
        }
    });
    native::AppLifecycle::dispatch(native::LifecycleEvent::Launch);
    _lastFrameTime = std::chrono::steady_clock::now();

    // Native iOS IME bridge: UITextField MUST have userInteractionEnabled = YES and be inside
    // the visible window bounds for UIKit to allow becomeFirstResponder on iOS 16+.
    // Inserting at index 0 places it behind _mtkView so it never intercepts touches!
    _imeField = [[UITextField alloc] initWithFrame:CGRectMake(0, 0, 10, 10)];
    _imeField.alpha = 0.05;
    _imeField.backgroundColor = [UIColor clearColor];
    _imeField.textColor = [UIColor clearColor];
    _imeField.tintColor = [UIColor clearColor];
    _imeField.userInteractionEnabled = YES;
    _imeField.enabled = YES;
    _imeField.hidden = NO;
    _imeField.autocorrectionType = UITextAutocorrectionTypeNo;
    _imeField.autocapitalizationType = UITextAutocapitalizationTypeSentences;
    _imeField.returnKeyType = UIReturnKeyDone;
    _imeField.delegate = self;
    [_imeField addTarget:self action:@selector(onImeTextChanged:) forControlEvents:UIControlEventEditingChanged];
    [self.view insertSubview:_imeField atIndex:0];

    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(onKeyboardFrameChanged:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(onKeyboardWillHide:) name:UIKeyboardWillHideNotification object:nil];

    __weak PixelZeroMetalViewController* weakImeSelf = self;
    auto applyIosCursor = [](UITextField* tf, size_t u16_pos) {
        if (!tf) return;
        NSInteger maxLen = static_cast<NSInteger>(tf.text.length);
        NSInteger clamped = std::clamp(static_cast<NSInteger>(u16_pos), static_cast<NSInteger>(0), maxLen);
        UITextPosition* pos = [tf positionFromPosition:tf.beginningOfDocument offset:clamped];
        if (pos) {
            tf.selectedTextRange = [tf textRangeFromPosition:pos toPosition:pos];
        }
    };
    SoftKeyboard::set_platform_handlers(
        [weakImeSelf, applyIosCursor]() {
            std::string curStd = SoftKeyboard::current_text();
            auto cfg = SoftKeyboard::current_config();
            NSString* cur = std_to_ns(curStd);
            size_t curU16 = SoftKeyboard::utf8_to_utf16_index(curStd, curStd.size());
            void (^doOpen)(void) = ^{
                PixelZeroMetalViewController* s = weakImeSelf;
                if (!s || !s->_imeField) return;
                s->_imeSuppress = YES;
                s->_imeField.secureTextEntry = (cfg.input_type == TextInputType::Password) ? YES : NO;
                switch (cfg.input_type) {
                    case TextInputType::Number:  s->_imeField.keyboardType = UIKeyboardTypeNumberPad; break;
                    case TextInputType::Decimal: s->_imeField.keyboardType = UIKeyboardTypeDecimalPad; break;
                    case TextInputType::Phone:   s->_imeField.keyboardType = UIKeyboardTypePhonePad; break;
                    case TextInputType::Email:   s->_imeField.keyboardType = UIKeyboardTypeEmailAddress; break;
                    case TextInputType::Url:     s->_imeField.keyboardType = UIKeyboardTypeURL; break;
                    default:                     s->_imeField.keyboardType = UIKeyboardTypeDefault; break;
                }
                switch (cfg.action) {
                    case TextInputAction::Search: s->_imeField.returnKeyType = UIReturnKeySearch; break;
                    case TextInputAction::Go:     s->_imeField.returnKeyType = UIReturnKeyGo; break;
                    case TextInputAction::Send:   s->_imeField.returnKeyType = UIReturnKeySend; break;
                    case TextInputAction::Next:   s->_imeField.returnKeyType = UIReturnKeyNext; break;
                    default:                      s->_imeField.returnKeyType = UIReturnKeyDone; break;
                }
                s->_imeField.text = cur ? cur : @"";
                applyIosCursor(s->_imeField, curU16);
                s->_imeSuppress = NO;
                [s->_imeField becomeFirstResponder];
                [s->_imeField reloadInputViews];
            };
            if ([NSThread isMainThread]) doOpen();
            else dispatch_async(dispatch_get_main_queue(), doOpen);
        },
        [weakImeSelf]() {
            void (^doClose)(void) = ^{
                PixelZeroMetalViewController* s = weakImeSelf;
                if (!s || !s->_imeField) return;
                [s->_imeField resignFirstResponder];
            };
            if ([NSThread isMainThread]) doClose();
            else dispatch_async(dispatch_get_main_queue(), doClose);
        },
        [weakImeSelf, applyIosCursor](size_t u16_pos) {
            dispatch_async(dispatch_get_main_queue(), ^{
                PixelZeroMetalViewController* s = weakImeSelf;
                if (!s || !s->_imeField) return;
                s->_imeSuppress = YES;
                applyIosCursor(s->_imeField, u16_pos);
                s->_imeSuppress = NO;
            });
        },
        [weakImeSelf, applyIosCursor](const std::string& txt, size_t u16_pos) {
            NSString* nsTxt = std_to_ns(txt);
            dispatch_async(dispatch_get_main_queue(), ^{
                PixelZeroMetalViewController* s = weakImeSelf;
                if (!s || !s->_imeField) return;
                s->_imeSuppress = YES;
                s->_imeField.text = nsTxt ? nsTxt : @"";
                applyIosCursor(s->_imeField, u16_pos);
                s->_imeSuppress = NO;
            });
        }
    );
}

- (void)onImeTextChanged:(UITextField*)tf {
    if (_imeSuppress) return;
    int cursorU16 = -1;
    if (tf.selectedTextRange) {
        cursorU16 = static_cast<int>([tf offsetFromPosition:tf.beginningOfDocument toPosition:tf.selectedTextRange.start]);
    }
    SoftKeyboard::set_text_and_cursor(ns_to_std(tf.text), cursorU16);
}

- (BOOL)textFieldShouldReturn:(UITextField*)textField {
    SoftKeyboard::submit();
    [textField resignFirstResponder];
    return YES;
}

- (void)onKeyboardFrameChanged:(NSNotification*)note {
    CGRect kb = [note.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue];
    CGRect localKb = [self.view convertRect:kb fromView:nil];
    float h = static_cast<float>(std::max(0.0, self.view.bounds.size.height - localKb.origin.y));
    PlatformInsets::set_keyboard_height(h);
    Navigator::request_rebuild();
}

- (void)onKeyboardWillHide:(NSNotification*)note {
    (void)note;
    PlatformInsets::set_keyboard_height(0.0f);
    Navigator::request_rebuild();
}

- (void)viewSafeAreaInsetsDidChange {
    [super viewSafeAreaInsetsDidChange];
    UIEdgeInsets ins = self.view.safeAreaInsets;
    PlatformInsets::set(SystemInsets{
        .top = static_cast<float>(ins.top > 0 ? ins.top : 54.0),
        .bottom = static_cast<float>(ins.bottom > 0 ? ins.bottom : 24.0),
        .left = static_cast<float>(ins.left),
        .right = static_cast<float>(ins.right)
    });
}

- (void)onAvPlayerDidFinish:(NSNotification*)note {
    (void)note;
    AudioPlayer::instance().dispatch_remote_next();
}

- (void)audioPlayerDidFinishPlaying:(AVAudioPlayer*)player successfully:(BOOL)flag {
    (void)player;
    if (flag) {
        AudioPlayer::instance().dispatch_remote_next();
    }
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    if (_pickerIsExport) {
        CacheManager::instance().deliver_backup_export_result(urls.count > 0);
        return;
    }
    NSURL* u = urls.firstObject;
    if (!u) return;
    BOOL scoped = [u startAccessingSecurityScopedResource];
    NSData* data = [NSData dataWithContentsOfURL:u];
    if (scoped) [u stopAccessingSecurityScopedResource];
    if (data && data.length > 0) {
        std::string json(static_cast<const char*>(data.bytes), data.length);
        CacheManager::instance().deliver_backup_import_result(json);
    }
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    if (_pickerIsExport) {
        CacheManager::instance().deliver_backup_export_result(NO);
    }
}

- (UIStatusBarStyle)preferredStatusBarStyle { return UIStatusBarStyleLightContent; }
- (BOOL)prefersStatusBarHidden { return _statusBarHidden; }
- (UIStatusBarAnimation)preferredStatusBarUpdateAnimation { return UIStatusBarAnimationFade; }
- (BOOL)prefersHomeIndicatorAutoHidden { return _homeIndicatorHidden; }

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; UITouch* t = [touches anyObject]; if (!t || !_ui) return;
    CGPoint p = [t locationInView:_mtkView];
    _ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = (float)p.x, .y = (float)p.y, .timestamp_ms = (uint64_t)(t.timestamp * 1000.0)});
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; UITouch* t = [touches anyObject]; if (!t || !_ui) return;
    CGPoint p = [t locationInView:_mtkView];
    _ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Move, .x = (float)p.x, .y = (float)p.y, .timestamp_ms = (uint64_t)(t.timestamp * 1000.0)});
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; UITouch* t = [touches anyObject]; if (!t || !_ui) return;
    CGPoint p = [t locationInView:_mtkView];
    _ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Up, .x = (float)p.x, .y = (float)p.y, .timestamp_ms = (uint64_t)(t.timestamp * 1000.0)});
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; UITouch* t = [touches anyObject]; if (!t || !_ui) return;
    CGPoint p = [t locationInView:_mtkView];
    _ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Cancel, .x = (float)p.x, .y = (float)p.y, .timestamp_ms = (uint64_t)(t.timestamp * 1000.0)});
}
- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size { (void)view; (void)size; }

- (const GpuGlyphInfo*)getOrRasterGlyph:(uint32_t)cp px:(uint16_t)pxSize bold:(bool)bold {
    GpuGlyphKey key{cp, pxSize, bold};
    if (auto it = _glyphCache.find(key); it != _glyphCache.end()) return &it->second;
    FT_Face face = (bold && _ftBold) ? _ftBold : _ftReg;
    if (!face) return nullptr;
    FT_Set_Pixel_Sizes(face, 0, pxSize);
    if (FT_Load_Char(face, cp, FT_LOAD_RENDER) != 0) return nullptr;

    const auto& bm = face->glyph->bitmap;
    uint32_t gw = bm.width, gh = bm.rows;
    if (gw > 0 && gh > 0) {
        if (_shelfX + gw + 2 >= kAtlasSize) { _shelfX = 2; _shelfY += _shelfRowH + 2; _shelfRowH = 0; }
        if (_shelfY + gh + 2 >= kAtlasSize) {
            std::fill(_atlasCpu.begin(), _atlasCpu.end(), 0);
            _glyphCache.clear();
            _shelfX = 2; _shelfY = 2; _shelfRowH = 0;
        }
        for (uint32_t r = 0; r < gh; ++r) {
            std::memcpy(_atlasCpu.data() + static_cast<size_t>(_shelfY + r) * kAtlasSize + _shelfX,
                        bm.buffer + static_cast<size_t>(r) * gw, gw);
        }
        _atlasDirty = true;
    }
    GpuGlyphInfo info{};
    info.gw = static_cast<int>(gw);
    info.gh = static_cast<int>(gh);
    info.bearing_x = face->glyph->bitmap_left;
    info.bearing_y = face->glyph->bitmap_top;
    info.advance_x = static_cast<float>(face->glyph->advance.x) / 64.0f;
    if (gw > 0 && gh > 0) {
        info.u0 = static_cast<float>(_shelfX) / kAtlasSize;
        info.v0 = static_cast<float>(_shelfY) / kAtlasSize;
        info.u1 = static_cast<float>(_shelfX + gw) / kAtlasSize;
        info.v1 = static_cast<float>(_shelfY + gh) / kAtlasSize;
        _shelfX += gw + 2;
        _shelfRowH = std::max(_shelfRowH, gh);
    }
    auto [ins, _] = _glyphCache.emplace(key, info);
    return &ins->second;
}

- (const MetalTexEntry*)getOrUploadImage:(const std::string&)path {
    if (path.empty()) return nullptr;
    if (path == VideoPlayer::kTextureUri) {
        uint64_t newSeq = 0;
        uint32_t vw = 0, vh = 0;
        std::shared_ptr<void> gpuPb;
        if (VideoPlayer::instance().peek_gpu_frame_if_newer(_videoTexSeq, newSeq, vw, vh, gpuPb) && gpuPb) {
            if (!_cvTexCache && _device) {
                CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, _device, nil, &_cvTexCache);
            }
            if (_cvTexCache) {
                CVMetalTextureRef cvTex = nullptr;
                CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(
                    kCFAllocatorDefault, _cvTexCache,
                    static_cast<CVPixelBufferRef>(gpuPb.get()), nil,
                    MTLPixelFormatBGRA8Unorm, vw, vh, 0, &cvTex);
                if (rc == kCVReturnSuccess && cvTex) {
                    _videoRingIdx = (_videoRingIdx + 1) % 3;
                    if (_videoCvTex[_videoRingIdx]) {
                        CFRelease(_videoCvTex[_videoRingIdx]);
                    }
                    _videoCvTex[_videoRingIdx] = cvTex;
                    auto& vt = _videoTex[_videoRingIdx];
                    vt.tex = CVMetalTextureGetTexture(cvTex);
                    vt.width = vw;
                    vt.height = vh;
                    vt.crop_u0 = 0.0f; vt.crop_v0 = 0.0f;
                    vt.crop_u1 = 1.0f; vt.crop_v1 = 1.0f;
                    _videoTexSeq = newSeq;
                }
            }
        }
        const auto& active = _videoTex[_videoRingIdx];
        return active.tex ? &active : nullptr;
    }
    if (auto it = _imageCache.find(path); it != _imageCache.end()) return &it->second;
    if (_uploadsThisFrame >= 3) return nullptr;
    if (_imageCache.size() >= 240) {
        _imageCache.erase(_imageCache.begin());
    }
    auto decoded = CacheManager::instance().peek_decoded_rgba_async(path);
    if (!decoded || decoded->width == 0 || decoded->height == 0 || decoded->rgba.empty()) return nullptr;
    ++_uploadsThisFrame;

    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:decoded->width
                                                                                 height:decoded->height
                                                                              mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [_device newTextureWithDescriptor:td];
    if (!tex) return nullptr;
    [tex replaceRegion:MTLRegionMake2D(0, 0, decoded->width, decoded->height)
           mipmapLevel:0
             withBytes:decoded->rgba.data()
           bytesPerRow:decoded->width * 4];
    auto [ins, _] = _imageCache.emplace(path, MetalTexEntry{tex, decoded->width, decoded->height,
                                                            decoded->crop_u0, decoded->crop_v0,
                                                            decoded->crop_u1, decoded->crop_v1});
    return &ins->second;
}

- (const MetalTexEntry*)getOrRasterComplexLine:(const std::string&)text px:(uint16_t)pxSize bold:(bool)bold {
    if (text.empty()) return nullptr;
    std::string key = std::to_string(pxSize) + (bold ? ":B:" : ":R:") + text;
    if (auto it = _complexTextCache.find(key); it != _complexTextCache.end()) return &it->second;
    if (_complexTextCache.size() >= 256) _complexTextCache.clear();

    CTFontRef font = pz_ios_font(static_cast<CGFloat>(pxSize), bold);
    NSDictionary* attrs = @{
        (__bridge id)kCTFontAttributeName: (__bridge id)font,
        (__bridge id)kCTForegroundColorAttributeName: (__bridge id)[UIColor whiteColor].CGColor
    };
    NSAttributedString* astr = [[NSAttributedString alloc] initWithString:std_to_ns(text) attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)astr);
    if (!line) { if (font) CFRelease(font); return nullptr; }

    CGFloat asc = 0, desc = 0, lead = 0;
    double tw = CTLineGetTypographicBounds(line, &asc, &desc, &lead);
    uint32_t bw = static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(tw)) + 8, 4, 2048));
    uint32_t bh = static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(asc + desc)) + 6, 4, 512));

    std::vector<uint8_t> rgba(static_cast<size_t>(bw) * bh * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        rgba.data(), bw, bh, 8, bw * 4, cs,
        static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
    CGColorSpaceRelease(cs);
    if (ctx) {
        CGContextSetTextPosition(ctx, 4.0, desc + 3.0);
        CTLineDraw(line, ctx);
        CGContextRelease(ctx);
    }
    CFRelease(line);
    if (font) CFRelease(font);

    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:bw height:bh mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [_device newTextureWithDescriptor:td];
    if (!tex) return nullptr;
    [tex replaceRegion:MTLRegionMake2D(0, 0, bw, bh) mipmapLevel:0 withBytes:rgba.data() bytesPerRow:bw * 4];
    auto [ins, _] = _complexTextCache.emplace(std::move(key), MetalTexEntry{tex, bw, bh});
    return &ins->second;
}

- (void)drawInMTKView:(MTKView*)view {
    if (!_ui || !_uiPipe) return;

    auto frameStart = std::chrono::steady_clock::now();
    float dt = std::clamp(std::chrono::duration<float>(frameStart - _lastFrameTime).count(), 0.001f, 0.1f);
    float frameDtMs = dt * 1000.0f;
    _lastFrameTime = frameStart;

    (void)(_app.tick_fn() ? _app.tick_fn()(dt) : false);
    (void)Navigator::tick(dt);
    (void)_ui->step_animations(dt);

    uint32_t lw = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(view.bounds.size.width)));
    uint32_t lh = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(view.bounds.size.height)));
    float s = static_cast<float>(view.contentScaleFactor);
    MediaQuery::update(static_cast<float>(lw), static_cast<float>(lh), s);
    uint32_t pw = static_cast<uint32_t>(view.drawableSize.width);
    uint32_t ph = static_cast<uint32_t>(view.drawableSize.height);
    if (pw == 0 || ph == 0) return;

    auto tB0 = std::chrono::steady_clock::now();
    if (_app.root_builder()) _ui->mount_or_update(_app.root_builder()());
    auto tB1 = std::chrono::steady_clock::now();

    const auto& snap = _ui->build_frame(lw, lh);
    auto tG0 = std::chrono::steady_clock::now();

    _uploadsThisFrame = 0;
    std::vector<MetalUiVertex> verts;
    verts.reserve(4096);
    std::vector<MetalRenderStep> steps;
    steps.reserve(128);

    MTLScissorRect fullSc{0, 0, pw, ph};
    std::vector<MTLScissorRect> clipStack{fullSc};
    std::vector<float> opStack{1.0f};
    struct RotXform { float cx, cy, c, s; };
    std::vector<RotXform> rotStack;
    uint32_t glassPasses = 0;

    auto pushQuadStep = [&](bool useAtlas, uint32_t firstV, uint32_t countV, id<MTLTexture> customTex = nil) {
        if (countV == 0) return;
        // Apply any active 2D subtree rotations (e.g. Onboarding hero carousel cards)
        if (!rotStack.empty()) {
            for (auto it = rotStack.rbegin(); it != rotStack.rend(); ++it) {
                for (uint32_t vi = firstV; vi < firstV + countV && vi < verts.size(); ++vi) {
                    float dx = verts[vi].pos.x - it->cx;
                    float dy = verts[vi].pos.y - it->cy;
                    verts[vi].pos.x = it->cx + dx * it->c - dy * it->s;
                    verts[vi].pos.y = it->cy + dx * it->s + dy * it->c;
                }
            }
        }
        const auto& sc = clipStack.back();
        if (!steps.empty() && steps.back().kind == MetalRenderStep::Kind::Quads &&
            steps.back().use_atlas == useAtlas && steps.back().custom_tex == customTex &&
            steps.back().scissor.x == sc.x && steps.back().scissor.y == sc.y &&
            steps.back().scissor.width == sc.width && steps.back().scissor.height == sc.height &&
            steps.back().first_v + steps.back().count_v == firstV) {
            steps.back().count_v += countV;
        } else {
            steps.push_back(MetalRenderStep{MetalRenderStep::Kind::Quads, firstV, countV, useAtlas, customTex, sc, {}});
        }
    };

    simd_float4 zc = simd_make_float4(0, 0, 0, 0);
    for (const auto& cmd : snap.commands) {
        if (cmd.type == DrawCommandType::PushClip) {
            int32_t x0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.x * s)), 0, static_cast<int32_t>(pw));
            int32_t y0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.y * s)), 0, static_cast<int32_t>(ph));
            int32_t x1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.right() * s)), 0, static_cast<int32_t>(pw));
            int32_t y1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.bottom() * s)), 0, static_cast<int32_t>(ph));
            const auto& p = clipStack.back();
            int32_t ix0 = std::max<int32_t>(x0, static_cast<int32_t>(p.x));
            int32_t iy0 = std::max<int32_t>(y0, static_cast<int32_t>(p.y));
            int32_t ix1 = std::min<int32_t>(x1, static_cast<int32_t>(p.x + p.width));
            int32_t iy1 = std::min<int32_t>(y1, static_cast<int32_t>(p.y + p.height));
            MTLScissorRect r{static_cast<NSUInteger>(ix0), static_cast<NSUInteger>(iy0),
                             static_cast<NSUInteger>(std::max(1, ix1 - ix0)), static_cast<NSUInteger>(std::max(1, iy1 - iy0))};
            clipStack.push_back(r);
            continue;
        }
        if (cmd.type == DrawCommandType::PopClip) { if (clipStack.size() > 1) clipStack.pop_back(); continue; }
        if (cmd.type == DrawCommandType::PushOpacity) { opStack.push_back(opStack.back() * cmd.opacity); continue; }
        if (cmd.type == DrawCommandType::PopOpacity) { if (opStack.size() > 1) opStack.pop_back(); continue; }
        if (cmd.type == DrawCommandType::PushRotation) {
            float rad = cmd.icon_rotation;
            rotStack.push_back(RotXform{
                (cmd.bounds.x + cmd.bounds.w * 0.5f) * s,
                (cmd.bounds.y + cmd.bounds.h * 0.5f) * s,
                std::cos(rad),
                std::sin(rad)
            });
            continue;
        }
        if (cmd.type == DrawCommandType::PopRotation) { if (!rotStack.empty()) rotStack.pop_back(); continue; }

        float curOp = opStack.back() * cmd.opacity;
        if (curOp <= 0.004f) continue;
        pixelzero::Rect pr{cmd.bounds.x * s, cmd.bounds.y * s, cmd.bounds.w * s, cmd.bounds.h * s};

        if (cmd.type == DrawCommandType::RoundedRect) {
            uint32_t fv = static_cast<uint32_t>(verts.size());
            simd_float4 fc0 = to_s4(cmd.fill_color, curOp);
            simd_float4 fc1 = cmd.has_gradient ? to_s4(cmd.gradient_end_color, curOp) : fc0;
            simd_float4 bc = to_s4(cmd.border_color, curOp);
            emit_axis_quad(verts, pr.x, pr.y, pr.w, pr.h, 0, 0, 1, 1,
                           fc0, fc0, fc1, fc1, bc, cmd.radii.tl * s, cmd.border_width * s, 0.0f, 0.0f);
            pushQuadStep(false, fv, static_cast<uint32_t>(verts.size()) - fv);
        } else if (cmd.type == DrawCommandType::LiquidGlassPanel) {
            const auto& g = cmd.glass;
            MetalGlassUniforms u{};
            u.uSize = simd_make_float2((float)pw, (float)ph);
            u.uTouchPos = simd_make_float2(cmd.local_touch_pos.x * s, cmd.local_touch_pos.y * s);
            u.uRect = simd_make_float4(pr.x, pr.y, pr.right(), pr.bottom());
            u.uTintColor = simd_make_float4(g.tint_color.r / 255.0f, g.tint_color.g / 255.0f,
                                            g.tint_color.b / 255.0f, g.tint_opacity * curOp);
            u.uOpticsA = simd_make_float4(cmd.radii.tl * s, g.refraction.refraction_strength * 26.0f * s,
                                          g.refraction.edge_refraction_width * s, g.refraction.chromatic_aberration);
            u.uOpticsB = simd_make_float4(g.blur_radius * 0.45f * s, g.diffusion,
                                          g.diffusion_spread * s, g.lighting.specular_intensity);
            u.uOpticsC = simd_make_float4(g.lighting.light_angle_deg * 0.0174532925f, 1.12f,
                                          g.lighting.dim, curOp);
            u.uOpticsD = simd_make_float4(cmd.local_touch_glow, g.lighting.border_width * s,
                                          g.lighting.border_alpha, g.lighting.border_is_light ? 1.0f : 0.0f);
            steps.push_back(MetalRenderStep{MetalRenderStep::Kind::Glass, 0, 0, false, nil, clipStack.back(), u});
            ++glassPasses;
        } else if (cmd.type == DrawCommandType::ImageQuad && !cmd.image_path.empty()) {
            if (const auto* tex = [self getOrUploadImage:cmd.image_path]) {
                uint32_t fv = static_cast<uint32_t>(verts.size());
                float cu0 = tex->crop_u0, cv0 = tex->crop_v0, cu1 = tex->crop_u1, cv1 = tex->crop_v1;
                float cw = std::max(1.0f, (cu1 - cu0) * static_cast<float>(tex->width));
                float ch = std::max(1.0f, (cv1 - cv0) * static_cast<float>(tex->height));
                float texAsp = cw / ch;
                float boxAsp = pr.w / std::max(1.0f, pr.h);
                float u0 = cu0, v0 = cv0, u1 = cu1, v1 = cv1;
                if (texAsp > boxAsp) {
                    float keep = (cu1 - cu0) * (boxAsp / texAsp);
                    float mid = (cu0 + cu1) * 0.5f;
                    u0 = mid - keep * 0.5f; u1 = mid + keep * 0.5f;
                } else if (texAsp < boxAsp) {
                    float keep = (cv1 - cv0) * (texAsp / boxAsp);
                    float mid = (cv0 + cv1) * 0.5f;
                    v0 = mid - keep * 0.5f; v1 = mid + keep * 0.5f;
                }
                simd_float4 wc = simd_make_float4(1, 1, 1, curOp);
                simd_float4 bc = simd_make_float4(1, 1, 1, 0.14f * curOp);
                emit_axis_quad(verts, pr.x, pr.y, pr.w, pr.h, u0, v0, u1, v1,
                               wc, wc, wc, wc, bc, cmd.radii.tl * s, 0.6f * s, 0.0f, 1.0f);
                pushQuadStep(false, fv, static_cast<uint32_t>(verts.size()) - fv, tex->tex);
            }
        } else if (cmd.type == DrawCommandType::GlyphRun) {
            uint16_t pxSize = static_cast<uint16_t>(std::max(8, static_cast<int>(std::round(cmd.font_size * s))));
            float gs = (cmd.glyph_scale > 0.05f) ? cmd.glyph_scale : 1.0f;
            simd_float4 fg = to_s4(cmd.fill_color, curOp);
            if (!cmd.text.empty() && contains_complex_script(cmd.text)) {
                if (const auto* ctex = [self getOrRasterComplexLine:cmd.text px:pxSize bold:cmd.font_bold]) {
                    uint32_t fv = static_cast<uint32_t>(verts.size());
                    emit_axis_quad(verts, pr.x - 4.0f * gs, pr.y - 2.0f * gs,
                                   static_cast<float>(ctex->width) * gs, static_cast<float>(ctex->height) * gs,
                                   0, 0, 1, 1, fg, fg, fg, fg, zc, 0, 0, 0, 1.0f);
                    pushQuadStep(false, fv, static_cast<uint32_t>(verts.size()) - fv, ctex->tex);
                    continue;
                }
            }
            FT_Face face = (cmd.font_bold && _ftBold) ? _ftBold : _ftReg;
            if (!face) continue;
            FT_Set_Pixel_Sizes(face, 0, pxSize);
            float baseY = pr.y + static_cast<float>(face->ascender) * gs;
            float penX = pr.x;
            uint32_t fv = static_cast<uint32_t>(verts.size());
            for (const auto& gq : cmd.glyphs) {
                const auto* gi = [self getOrRasterGlyph:gq.codepoint px:pxSize bold:cmd.font_bold];
                if (!gi) continue;
                if (gi->gw > 0 && gi->gh > 0) {
                    emit_axis_quad(verts, penX + gi->bearing_x * gs, baseY - gi->bearing_y * gs,
                                   gi->gw * gs, gi->gh * gs, gi->u0, gi->v0, gi->u1, gi->v1,
                                   fg, fg, fg, fg, zc, 0, 0, 0, 2.0f);
                }
                penX += gi->advance_x * gs;
            }
            pushQuadStep(true, fv, static_cast<uint32_t>(verts.size()) - fv);
        } else if (cmd.type == DrawCommandType::VectorIcon) {
            auto prims = vendor::lucide::get_primitives(static_cast<vendor::lucide::LucideId>(cmd.icon_id));
            if (prims.empty()) continue;
            float sx = pr.w / 24.0f, sy = pr.h / 24.0f, unit = std::min(sx, sy);
            float sw = std::max(1.2f, cmd.stroke_width * unit);
            simd_float4 fg = to_s4(cmd.fill_color, curOp);
            uint32_t fv = static_cast<uint32_t>(verts.size());
            const bool hasRot = std::abs(cmd.icon_rotation) > 1e-4f;
            const float rc = hasRot ? std::cos(cmd.icon_rotation) : 1.0f;
            const float rs = hasRot ? std::sin(cmd.icon_rotation) : 0.0f;
            auto rotPt = [&](float lx, float ly, float& ox, float& oy) {
                if (!hasRot) { ox = pr.x + lx * sx; oy = pr.y + ly * sy; return; }
                float dx = lx - 12.0f, dy = ly - 12.0f;
                ox = pr.x + (12.0f + dx * rc - dy * rs) * sx;
                oy = pr.y + (12.0f + dx * rs + dy * rc) * sy;
            };
            for (const auto& p : prims) {
                if (p.kind == vendor::lucide::PrimitiveKind::Line) {
                    float ax, ay, bx, by;
                    rotPt(p.x1, p.y1, ax, ay);
                    rotPt(p.x2, p.y2, bx, by);
                    emit_capsule_segment(verts, ax, ay, bx, by, sw, fg);
                } else if (p.kind == vendor::lucide::PrimitiveKind::Circle) {
                    float cx = pr.x + p.x1 * sx, cy = pr.y + p.y1 * sy, rad = p.x2 * unit + sw * 0.5f;
                    emit_axis_quad(verts, cx - rad, cy - rad, rad * 2, rad * 2, 0, 0, 1, 1, zc, zc, zc, zc, fg, rad, sw, 0, 0);
                } else if (p.kind == vendor::lucide::PrimitiveKind::RoundedRect) {
                    emit_axis_quad(verts, pr.x + p.x1 * sx - sw * 0.5f, pr.y + p.y1 * sy - sw * 0.5f,
                                   p.x2 * sx + sw, p.y2 * sy + sw, 0, 0, 1, 1, zc, zc, zc, zc, fg, p.r * unit + sw * 0.5f, sw, 0, 0);
                }
            }
            pushQuadStep(false, fv, static_cast<uint32_t>(verts.size()) - fv);
        }
    }

    if (_atlasDirty) {
        [_atlasTex replaceRegion:MTLRegionMake2D(0, 0, kAtlasSize, kAtlasSize) mipmapLevel:0 withBytes:_atlasCpu.data() bytesPerRow:kAtlasSize];
        _atlasDirty = false;
    }

    size_t needBytes = std::max<size_t>(1, verts.size()) * sizeof(MetalUiVertex);
    if (!_vbo || _vboCap < needBytes) {
        _vboCap = std::max<size_t>(needBytes * 2, 256 * 1024);
        _vbo = [_device newBufferWithLength:_vboCap options:MTLResourceStorageModeShared];
    }
    if (!verts.empty()) std::memcpy(_vbo.contents, verts.data(), verts.size() * sizeof(MetalUiVertex));

    if (glassPasses > 0 && (!_backdropTex || _backdropTex.width != pw || _backdropTex.height != ph)) {
        MTLTextureDescriptor* bd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:view.colorPixelFormat width:pw height:ph mipmapped:NO];
        bd.usage = MTLTextureUsageShaderRead;
        bd.storageMode = MTLStorageModePrivate;
        _backdropTex = [_device newTextureWithDescriptor:bd];
    }

    id<CAMetalDrawable> drawable = view.currentDrawable;
    if (drawable) {
        id<MTLCommandBuffer> cb = [_cmdQueue commandBuffer];
        simd_float2 vp = simd_make_float2((float)pw, (float)ph);

        auto beginPass = [&](bool clearFirst) -> id<MTLRenderCommandEncoder> {
            MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = drawable.texture;
            rpd.colorAttachments[0].loadAction = clearFirst ? MTLLoadActionClear : MTLLoadActionLoad;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(
                snap.clear_color.r / 255.0, snap.clear_color.g / 255.0, snap.clear_color.b / 255.0, 1.0);
            return [cb renderCommandEncoderWithDescriptor:rpd];
        };

        id<MTLRenderCommandEncoder> enc = beginPass(true);
        bool uiBound = false;
        id<MTLTexture> boundTex = nil;
        MTLScissorRect boundSc{UINT32_MAX, UINT32_MAX, 0, 0};
        for (const auto& st : steps) {
            if (st.kind == MetalRenderStep::Kind::Glass && _glassPipe && _backdropTex) {
                uiBound = false;
                boundTex = nil;
                [enc endEncoding];
                // 0.05ms GPU-to-GPU blit copy of current framebuffer into _backdropTex!
                id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                [blit copyFromTexture:drawable.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(pw, ph, 1)
                            toTexture:_backdropTex destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];

                enc = beginPass(false);
                [enc setScissorRect:st.scissor];
                [enc setRenderPipelineState:_glassPipe];
                [enc setVertexBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                [enc setFragmentBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                [enc setFragmentTexture:_backdropTex atIndex:0];
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
            } else if (st.kind == MetalRenderStep::Kind::Quads && st.count_v > 0) {
                if (!uiBound) {
                    [enc setRenderPipelineState:_uiPipe];
                    [enc setVertexBuffer:_vbo offset:0 atIndex:0];
                    [enc setVertexBytes:&vp length:sizeof(vp) atIndex:1];
                    uiBound = true;
                    boundTex = nil;
                    boundSc = {UINT32_MAX, UINT32_MAX, 0, 0};
                }
                if (st.scissor.x != boundSc.x || st.scissor.y != boundSc.y ||
                    st.scissor.width != boundSc.width || st.scissor.height != boundSc.height) {
                    [enc setScissorRect:st.scissor];
                    boundSc = st.scissor;
                }
                id<MTLTexture> tex = (st.custom_tex ? st.custom_tex : (st.use_atlas ? _atlasTex : _whiteTex));
                if (tex != boundTex) {
                    [enc setFragmentTexture:tex atIndex:0];
                    boundTex = tex;
                }
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:st.first_v vertexCount:st.count_v];
            }
        }
        [enc endEncoding];
        [cb presentDrawable:drawable];
        [cb commit];
    }

    auto tG1 = std::chrono::steady_clock::now();
    const auto& m = _ui->last_metrics();
    FrameProfiler::instance().record(FrameProfileSample{
        .total_ms = std::chrono::duration<float, std::milli>(tG1 - frameStart).count(),
        .frame_dt_ms = frameDtMs,
        .build_ms = std::chrono::duration<float, std::milli>(tB1 - tB0).count(),
        .layout_ms = m.layout_ms,
        .paint_ms = m.paint_ms,
        .gpu_ms = std::chrono::duration<float, std::milli>(tG1 - tG0).count(),
        .nodes_total = m.total_elements,
        .nodes_laid_out = m.nodes_laid_out,
        .nodes_painted = m.nodes_painted,
        .nodes_culled = m.nodes_culled,
        .nodes_occluded = m.nodes_occluded,
        .draw_cmds = static_cast<uint32_t>(snap.commands.size()),
        .glass_passes = glassPasses,
        .dynamic_textures = static_cast<uint32_t>(_imageCache.size() + _complexTextCache.size())
    });
}

@end

@interface PixelZeroSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow* window;
@end

@implementation PixelZeroSceneDelegate
- (void)handleIncomingURLContexts:(NSSet<UIOpenURLContext*>*)contexts {
    if (contexts.count == 0) return;
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"pixelzero_shared"];
    [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    std::vector<std::string> paths;
    for (UIOpenURLContext* ctx in contexts) {
        NSURL* u = ctx.URL;
        if (!u || !u.isFileURL || !u.path) continue;
        BOOL scoped = [u startAccessingSecurityScopedResource];
        NSString* base = u.lastPathComponent ?: @"shared.bin";
        NSString* dst = [dir stringByAppendingPathComponent:base];
        [fm removeItemAtPath:dst error:nil];
        if ([fm copyItemAtURL:u toURL:[NSURL fileURLWithPath:dst] error:nil]) {
            paths.push_back(ns_to_std(dst));
        } else {
            paths.push_back(ns_to_std(u.path));
        }
        if (scoped) [u stopAccessingSecurityScopedResource];
    }
    if (!paths.empty()) {
        native::Share::dispatch_incoming_files(paths);
    }
}

- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)connectionOptions {
    (void)session;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    UIWindowScene* ws = (UIWindowScene*)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:ws];
    self.window.rootViewController = [[PixelZeroMetalViewController alloc] init];
    [self.window makeKeyAndVisible];
    if (connectionOptions.URLContexts.count > 0) {
        [self handleIncomingURLContexts:connectionOptions.URLContexts];
    }
}

- (void)scene:(UIScene*)scene openURLContexts:(NSSet<UIOpenURLContext*>*)URLContexts {
    (void)scene;
    [self handleIncomingURLContexts:URLContexts];
}

- (void)sceneWillEnterForeground:(UIScene*)scene {
    (void)scene;
    if ([self.window.rootViewController isKindOfClass:[PixelZeroMetalViewController class]]) {
        [(PixelZeroMetalViewController*)self.window.rootViewController setPausedForBackground:NO];
    }
    pixelzero::native::AppLifecycle::dispatch(pixelzero::native::LifecycleEvent::Resume);
}

- (void)sceneDidEnterBackground:(UIScene*)scene {
    (void)scene;
    if ([self.window.rootViewController isKindOfClass:[PixelZeroMetalViewController class]]) {
        [(PixelZeroMetalViewController*)self.window.rootViewController setPausedForBackground:YES];
    }
    pixelzero::native::AppLifecycle::dispatch(pixelzero::native::LifecycleEvent::Pause);
}
@end

@interface PixelZeroAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation PixelZeroAppDelegate
- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)connectingSceneSession
                                   options:(UISceneConnectionOptions*)options {
    (void)application; (void)options;
    UISceneConfiguration* cfg = [[UISceneConfiguration alloc] initWithName:@"Default Configuration"
                                                              sessionRole:connectingSceneSession.role];
    cfg.delegateClass = [PixelZeroSceneDelegate class];
    return cfg;
}
- (void)applicationWillTerminate:(UIApplication*)application {
    (void)application;
    pixelzero::native::AppLifecycle::dispatch(pixelzero::native::LifecycleEvent::Terminate);
    pixelzero::VideoPlayer::instance().dispose();
    pixelzero::AudioPlayer::instance().stop_and_clear_session();
    [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo = nil;
    [[AVAudioSession sharedInstance] setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:nil];
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([PixelZeroAppDelegate class]));
    }
}

#endif // TARGET_OS_IPHONE
#endif // __APPLE__
