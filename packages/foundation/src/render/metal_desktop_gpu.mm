#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__APPLE__) && defined(PIXELZERO_DESKTOP_METAL)
#include <TargetConditionals.h>
#if !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <simd/simd.h>

#include "ft2build.h"
#include "google_sans_embedded.hpp"
#include "lucide_icons.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace pixelzero::platform {

namespace {

static constexpr uint32_t kAtlasSize = 2048;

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

static NSString* const kDesktopMetalMSL = @R"MSL(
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

    if (mode >= 1.5f) {
        float alpha = uTexture.sample(uSampler, in.vUV).r;
        return float4(in.vColor.rgb, in.vColor.a * alpha);
    }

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

class MetalDesktopRenderer final : public DesktopRendererSurface {
public:
    MetalDesktopRenderer() = default;
    ~MetalDesktopRenderer() override { shutdown(); }

    [[nodiscard]] RendererBackendKind backend_kind() const noexcept override {
        return RendererBackendKind::Metal;
    }

    [[nodiscard]] bool is_ready() const noexcept override { return ready_; }

    Status initialize(const DesktopWindow& window) override {
        if (ready_) return Status::Ok();
        uint32_t fb_w = window.framebuffer_width();
        uint32_t fb_h = window.framebuffer_height();
        if (fb_w == 0 || fb_h == 0) return Status::Ok();

        CAMetalLayer* layer = (__bridge CAMetalLayer*)window.native_window().metal_layer;
        if (!layer) return Status::Internal("CAMetalLayer not attached to macOS window");
        id<MTLDevice> dev = layer.device ?: MTLCreateSystemDefaultDevice();
        if (!dev) return Status::Internal("No Metal GPU device available");

        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.contentsScale = std::max(1.0f, window.content_scale_x());
        layer.drawableSize = CGSizeMake(fb_w, fb_h);

        device_ = dev;
        layer_ = layer;
        queue_ = [dev newCommandQueue];
        if (!queue_) return Status::Internal("Failed to create Metal command queue");

        NSError* err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kDesktopMetalMSL options:nil error:&err];
        if (!lib) {
            return Status::Internal(err ? std::string([[err localizedDescription] UTF8String])
                                        : "Failed to compile macOS Metal shaders");
        }

        // UI Quad pipeline
        MTLRenderPipelineDescriptor* uiDesc = [[MTLRenderPipelineDescriptor alloc] init];
        uiDesc.vertexFunction = [lib newFunctionWithName:@"uiQuadVertex"];
        uiDesc.fragmentFunction = [lib newFunctionWithName:@"uiQuadFragment"];
        uiDesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        uiDesc.colorAttachments[0].blendingEnabled = YES;
        uiDesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        uiDesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        uiDesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
        uiDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        ui_pipe_ = [dev newRenderPipelineStateWithDescriptor:uiDesc error:&err];
        if (!ui_pipe_) return Status::Internal("Failed to create macOS UI Metal pipeline");

        // Liquid Glass pipeline
        MTLRenderPipelineDescriptor* gDesc = [[MTLRenderPipelineDescriptor alloc] init];
        gDesc.vertexFunction = [lib newFunctionWithName:@"liquidGlassVertex"];
        gDesc.fragmentFunction = [lib newFunctionWithName:@"liquidGlassFragment"];
        gDesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        gDesc.colorAttachments[0].blendingEnabled = YES;
        gDesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        gDesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        gDesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
        gDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        glass_pipe_ = [dev newRenderPipelineStateWithDescriptor:gDesc error:&err];

        // 1x1 white texture
        MTLTextureDescriptor* wtd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                       width:1 height:1 mipmapped:NO];
        wtd.usage = MTLTextureUsageShaderRead;
        white_tex_ = [dev newTextureWithDescriptor:wtd];
        uint32_t whitePx = 0xFFFFFFFFu;
        [white_tex_ replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&whitePx bytesPerRow:4];

        // 2048x2048 R8 glyph atlas
        MTLTextureDescriptor* atd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                                                       width:kAtlasSize
                                                                                      height:kAtlasSize
                                                                                   mipmapped:NO];
        atd.usage = MTLTextureUsageShaderRead;
        atlas_tex_ = [dev newTextureWithDescriptor:atd];
        atlas_cpu_.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize, 0);

        // Initialize embedded Google Sans FreeType faces
        if (FT_Init_FreeType(&ft_lib_) == 0) {
            FT_New_Memory_Face(ft_lib_,
                               pixelzero::vendor::fonts::kGoogleSansRegular,
                               static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansRegular_len),
                               0, &ft_reg_);
            FT_New_Memory_Face(ft_lib_,
                               pixelzero::vendor::fonts::kGoogleSansBold,
                               static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansBold_len),
                               0, &ft_bold_);
        }

        fb_w_ = fb_w;
        fb_h_ = fb_h;
        dpr_ = std::max(1.0f, window.content_scale_x());
        ensure_backdrop_tex(fb_w_, fb_h_);
        ready_ = true;
        return Status::Ok();
    }

    void resize(uint32_t fb_w, uint32_t fb_h, float dpr) override {
        dpr_ = std::max(1.0f, dpr);
        fb_w_ = fb_w;
        fb_h_ = fb_h;
        if (layer_ && fb_w > 0 && fb_h > 0) {
            layer_.contentsScale = dpr_;
            layer_.drawableSize = CGSizeMake(fb_w, fb_h);
            ensure_backdrop_tex(fb_w, fb_h);
        }
    }

    bool render_snapshot(const FrameSnapshot& snap) override {
        if (!ready_ || !layer_ || !ui_pipe_ || fb_w_ == 0 || fb_h_ == 0) return false;
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer_ nextDrawable];
            if (!drawable) return false;

            const uint32_t pw = static_cast<uint32_t>(drawable.texture.width);
            const uint32_t ph = static_cast<uint32_t>(drawable.texture.height);
            if (pw == 0 || ph == 0) return false;
            ensure_backdrop_tex(pw, ph);

            const float sx_scale = (snap.viewport_width > 0) ? (static_cast<float>(pw) / static_cast<float>(snap.viewport_width)) : dpr_;
            const float sy_scale = (snap.viewport_height > 0) ? (static_cast<float>(ph) / static_cast<float>(snap.viewport_height)) : dpr_;
            const float s = std::max(0.5f, (sx_scale + sy_scale) * 0.5f);

            uploads_this_frame_ = 0;
            verts_.clear();
            steps_.clear();

            MTLScissorRect fullSc{0, 0, pw, ph};
            std::vector<MTLScissorRect> clipStack{fullSc};
            std::vector<float> opStack{1.0f};
            struct RotXform { float cx, cy, c, s; };
            std::vector<RotXform> rotStack;

            auto pushQuadStep = [&](bool useAtlas, uint32_t firstV, uint32_t countV, id<MTLTexture> customTex = nil) {
                if (countV == 0) return;
                if (!rotStack.empty()) {
                    for (auto it = rotStack.rbegin(); it != rotStack.rend(); ++it) {
                        for (uint32_t vi = firstV; vi < firstV + countV && vi < verts_.size(); ++vi) {
                            float dx = verts_[vi].pos.x - it->cx;
                            float dy = verts_[vi].pos.y - it->cy;
                            verts_[vi].pos.x = it->cx + dx * it->c - dy * it->s;
                            verts_[vi].pos.y = it->cy + dx * it->s + dy * it->c;
                        }
                    }
                }
                const auto& sc = clipStack.back();
                if (!steps_.empty() && steps_.back().kind == MetalRenderStep::Kind::Quads &&
                    steps_.back().use_atlas == useAtlas && steps_.back().custom_tex == customTex &&
                    steps_.back().scissor.x == sc.x && steps_.back().scissor.y == sc.y &&
                    steps_.back().scissor.width == sc.width && steps_.back().scissor.height == sc.height &&
                    steps_.back().first_v + steps_.back().count_v == firstV) {
                    steps_.back().count_v += countV;
                } else {
                    steps_.push_back(MetalRenderStep{MetalRenderStep::Kind::Quads, firstV, countV, useAtlas, customTex, sc, {}});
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
                                     static_cast<NSUInteger>(std::max(1, ix1 - ix0)),
                                     static_cast<NSUInteger>(std::max(1, iy1 - iy0))};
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
                        std::cos(rad), std::sin(rad)
                    });
                    continue;
                }
                if (cmd.type == DrawCommandType::PopRotation) { if (!rotStack.empty()) rotStack.pop_back(); continue; }

                float curOp = opStack.back() * cmd.opacity;
                if (curOp <= 0.004f) continue;
                pixelzero::Rect pr{cmd.bounds.x * s, cmd.bounds.y * s, cmd.bounds.w * s, cmd.bounds.h * s};

                if (cmd.type == DrawCommandType::RoundedRect) {
                    uint32_t fv = static_cast<uint32_t>(verts_.size());
                    simd_float4 fc0 = to_s4(cmd.fill_color, curOp);
                    simd_float4 fc1 = cmd.has_gradient ? to_s4(cmd.gradient_end_color, curOp) : fc0;
                    simd_float4 bc = to_s4(cmd.border_color, curOp);
                    emit_axis_quad(verts_, pr.x, pr.y, pr.w, pr.h, 0, 0, 1, 1,
                                   fc0, fc0, fc1, fc1, bc, cmd.radii.tl * s, cmd.border_width * s, 0.0f, 0.0f);
                    pushQuadStep(false, fv, static_cast<uint32_t>(verts_.size()) - fv);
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
                    steps_.push_back(MetalRenderStep{MetalRenderStep::Kind::Glass, 0, 0, false, nil, clipStack.back(), u});
                } else if (cmd.type == DrawCommandType::ImageQuad && !cmd.image_path.empty()) {
                    if (const auto* tex = get_or_upload_image(cmd.image_path)) {
                        uint32_t fv = static_cast<uint32_t>(verts_.size());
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
                        emit_axis_quad(verts_, pr.x, pr.y, pr.w, pr.h, u0, v0, u1, v1,
                                       wc, wc, wc, wc, bc, cmd.radii.tl * s, 0.6f * s, 0.0f, 1.0f);
                        pushQuadStep(false, fv, static_cast<uint32_t>(verts_.size()) - fv, tex->tex);
                    }
                } else if (cmd.type == DrawCommandType::GlyphRun) {
                    uint16_t pxSize = static_cast<uint16_t>(std::max(8, static_cast<int>(std::round(cmd.font_size * s))));
                    float gs = (cmd.glyph_scale > 0.05f) ? cmd.glyph_scale : 1.0f;
                    simd_float4 fg = to_s4(cmd.fill_color, curOp);
                    FT_Face face = (cmd.font_bold && ft_bold_) ? ft_bold_ : ft_reg_;
                    if (!face) continue;
                    FT_Set_Pixel_Sizes(face, 0, pxSize);
                    float baseY = pr.y + static_cast<float>(face->ascender) * gs;
                    float penX = pr.x;
                    uint32_t fv = static_cast<uint32_t>(verts_.size());
                    for (const auto& gq : cmd.glyphs) {
                        const auto* gi = get_or_raster_glyph(gq.codepoint, pxSize, cmd.font_bold);
                        if (!gi) continue;
                        if (gi->gw > 0 && gi->gh > 0) {
                            emit_axis_quad(verts_, penX + gi->bearing_x * gs, baseY - gi->bearing_y * gs,
                                           gi->gw * gs, gi->gh * gs, gi->u0, gi->v0, gi->u1, gi->v1,
                                           fg, fg, fg, fg, zc, 0, 0, 0, 2.0f);
                        }
                        penX += gi->advance_x * gs;
                    }
                    pushQuadStep(true, fv, static_cast<uint32_t>(verts_.size()) - fv);
                } else if (cmd.type == DrawCommandType::VectorIcon) {
                    auto prims = vendor::lucide::get_primitives(static_cast<vendor::lucide::LucideId>(cmd.icon_id));
                    if (prims.empty()) continue;
                    float sx = pr.w / 24.0f, sy = pr.h / 24.0f, unit = std::min(sx, sy);
                    float sw = std::max(1.2f, cmd.stroke_width * unit);
                    simd_float4 fg = to_s4(cmd.fill_color, curOp);
                    uint32_t fv = static_cast<uint32_t>(verts_.size());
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
                            emit_capsule_segment(verts_, ax, ay, bx, by, sw, fg);
                        } else if (p.kind == vendor::lucide::PrimitiveKind::Circle) {
                            float cx = pr.x + p.x1 * sx, cy = pr.y + p.y1 * sy, rad = p.x2 * unit + sw * 0.5f;
                            emit_axis_quad(verts_, cx - rad, cy - rad, rad * 2, rad * 2, 0, 0, 1, 1, zc, zc, zc, zc, fg, rad, sw, 0, 0);
                        } else if (p.kind == vendor::lucide::PrimitiveKind::RoundedRect) {
                            emit_axis_quad(verts_, pr.x + p.x1 * sx - sw * 0.5f, pr.y + p.y1 * sy - sw * 0.5f,
                                           p.x2 * sx + sw, p.y2 * sy + sw, 0, 0, 1, 1, zc, zc, zc, zc, fg, p.r * unit + sw * 0.5f, sw, 0, 0);
                        }
                    }
                    pushQuadStep(false, fv, static_cast<uint32_t>(verts_.size()) - fv);
                }
            }

            if (atlas_dirty_) {
                [atlas_tex_ replaceRegion:MTLRegionMake2D(0, 0, kAtlasSize, kAtlasSize)
                              mipmapLevel:0
                                withBytes:atlas_cpu_.data()
                              bytesPerRow:kAtlasSize];
                atlas_dirty_ = false;
            }

            const size_t vbytes = verts_.size() * sizeof(MetalUiVertex);
            if (vbytes > 0) {
                if (!vbo_ || vbo_.length < vbytes) {
                    size_t allocSz = std::max<size_t>(vbytes * 2, 256 * 1024);
                    vbo_ = [device_ newBufferWithLength:allocSz options:MTLResourceStorageModeShared];
                }
                if (vbo_) std::memcpy(vbo_.contents, verts_.data(), vbytes);
            }

            id<MTLCommandBuffer> cb = [queue_ commandBuffer];
            auto beginPass = [&](bool clearFirst) -> id<MTLRenderCommandEncoder> {
                MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = drawable.texture;
                rpd.colorAttachments[0].loadAction = clearFirst ? MTLLoadActionClear : MTLLoadActionLoad;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.039, 0.039, 0.047, 1.0);
                return [cb renderCommandEncoderWithDescriptor:rpd];
            };

            id<MTLRenderCommandEncoder> enc = beginPass(true);
            simd_float2 vp = simd_make_float2((float)pw, (float)ph);
            bool uiBound = false;
            id<MTLTexture> boundTex = nil;
            MTLScissorRect boundSc{UINT32_MAX, UINT32_MAX, 0, 0};

            for (const auto& st : steps_) {
                if (st.kind == MetalRenderStep::Kind::Glass && glass_pipe_ && backdrop_tex_) {
                    uiBound = false;
                    boundTex = nil;
                    [enc endEncoding];
                    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                    [blit copyFromTexture:drawable.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                               sourceSize:MTLSizeMake(pw, ph, 1)
                                toTexture:backdrop_tex_ destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
                    [blit endEncoding];

                    enc = beginPass(false);
                    [enc setScissorRect:st.scissor];
                    [enc setRenderPipelineState:glass_pipe_];
                    [enc setVertexBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                    [enc setFragmentBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                    [enc setFragmentTexture:backdrop_tex_ atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                } else if (st.kind == MetalRenderStep::Kind::Quads && st.count_v > 0 && vbo_) {
                    if (!uiBound) {
                        [enc setRenderPipelineState:ui_pipe_];
                        [enc setVertexBuffer:vbo_ offset:0 atIndex:0];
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
                    id<MTLTexture> tex = (st.custom_tex ? st.custom_tex : (st.use_atlas ? atlas_tex_ : white_tex_));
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
        return true;
    }

    void shutdown() override {
        ready_ = false;
        image_cache_.clear();
        glyph_cache_.clear();
        if (ft_bold_) { FT_Done_Face(ft_bold_); ft_bold_ = nullptr; }
        if (ft_reg_) { FT_Done_Face(ft_reg_); ft_reg_ = nullptr; }
        if (ft_lib_) { FT_Done_FreeType(ft_lib_); ft_lib_ = nullptr; }
        vbo_ = nil;
        backdrop_tex_ = nil;
        atlas_tex_ = nil;
        white_tex_ = nil;
        glass_pipe_ = nil;
        ui_pipe_ = nil;
        queue_ = nil;
        layer_ = nil;
        device_ = nil;
        fb_w_ = 0;
        fb_h_ = 0;
    }

private:
    void ensure_backdrop_tex(uint32_t w, uint32_t h) {
        if (!device_ || w == 0 || h == 0) return;
        if (backdrop_tex_ && backdrop_tex_.width == w && backdrop_tex_.height == h) return;
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:w height:h mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        td.storageMode = MTLStorageModePrivate;
        backdrop_tex_ = [device_ newTextureWithDescriptor:td];
    }

    const GpuGlyphInfo* get_or_raster_glyph(uint32_t cp, uint16_t pxSize, bool bold) {
        GpuGlyphKey key{cp, pxSize, bold};
        if (auto it = glyph_cache_.find(key); it != glyph_cache_.end()) return &it->second;
        FT_Face face = (bold && ft_bold_) ? ft_bold_ : ft_reg_;
        if (!face) return nullptr;
        FT_Set_Pixel_Sizes(face, 0, pxSize);
        if (FT_Load_Char(face, cp, FT_LOAD_RENDER) != 0) return nullptr;

        const auto& bm = face->glyph->bitmap;
        uint32_t gw = bm.width, gh = bm.rows;
        if (gw > 0 && gh > 0) {
            if (shelf_x_ + gw + 2 >= kAtlasSize) { shelf_x_ = 2; shelf_y_ += shelf_row_h_ + 2; shelf_row_h_ = 0; }
            if (shelf_y_ + gh + 2 >= kAtlasSize) {
                std::fill(atlas_cpu_.begin(), atlas_cpu_.end(), 0);
                glyph_cache_.clear();
                shelf_x_ = 2; shelf_y_ = 2; shelf_row_h_ = 0;
            }
            for (uint32_t r = 0; r < gh; ++r) {
                std::memcpy(atlas_cpu_.data() + static_cast<size_t>(shelf_y_ + r) * kAtlasSize + shelf_x_,
                            bm.buffer + static_cast<size_t>(r) * gw, gw);
            }
            atlas_dirty_ = true;
        }
        GpuGlyphInfo info{};
        info.gw = static_cast<int>(gw);
        info.gh = static_cast<int>(gh);
        info.bearing_x = face->glyph->bitmap_left;
        info.bearing_y = face->glyph->bitmap_top;
        info.advance_x = static_cast<float>(face->glyph->advance.x) / 64.0f;
        if (gw > 0 && gh > 0) {
            info.u0 = static_cast<float>(shelf_x_) / kAtlasSize;
            info.v0 = static_cast<float>(shelf_y_) / kAtlasSize;
            info.u1 = static_cast<float>(shelf_x_ + gw) / kAtlasSize;
            info.v1 = static_cast<float>(shelf_y_ + gh) / kAtlasSize;
            shelf_x_ += gw + 2;
            shelf_row_h_ = std::max(shelf_row_h_, gh);
        }
        auto [ins, _] = glyph_cache_.emplace(key, info);
        return &ins->second;
    }

    const MetalTexEntry* get_or_upload_image(const std::string& path) {
        if (path.empty()) return nullptr;
        if (path == VideoPlayer::kTextureUri) {
            uint64_t new_seq = 0;
            uint32_t vw = 0, vh = 0;
            if (VideoPlayer::instance().copy_frame_if_newer(video_tex_seq_, new_seq, vw, vh, video_scratch_rgba_)) {
                // Triple-buffered MTLTexture ring: never overwrite a texture while a previous command buffer is sampling it
                video_ring_idx_ = (video_ring_idx_ + 1) % 3;
                auto& vt = video_tex_[video_ring_idx_];
                if (!vt.tex || vt.width != vw || vt.height != vh) {
                    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                                  width:vw
                                                                                                 height:vh
                                                                                              mipmapped:NO];
                    td.usage = MTLTextureUsageShaderRead;
                    td.storageMode = [device_ hasUnifiedMemory] ? MTLStorageModeShared : MTLStorageModeManaged;
                    vt.tex = [device_ newTextureWithDescriptor:td];
                    vt.width = vw;
                    vt.height = vh;
                    vt.crop_u0 = 0.0f; vt.crop_v0 = 0.0f;
                    vt.crop_u1 = 1.0f; vt.crop_v1 = 1.0f;
                }
                if (vt.tex) {
                    [vt.tex replaceRegion:MTLRegionMake2D(0, 0, vw, vh)
                              mipmapLevel:0
                                withBytes:video_scratch_rgba_.data()
                              bytesPerRow:vw * 4];
                    video_tex_seq_ = new_seq;
                }
            }
            const auto& active = video_tex_[video_ring_idx_];
            return active.tex ? &active : nullptr;
        }
        if (auto it = image_cache_.find(path); it != image_cache_.end()) return &it->second;
        if (uploads_this_frame_ >= 4) return nullptr;
        if (image_cache_.size() >= 240) image_cache_.erase(image_cache_.begin());

        auto decoded = CacheManager::instance().peek_decoded_rgba_async(path);
        if (!decoded || decoded->width == 0 || decoded->height == 0 || decoded->rgba.empty()) return nullptr;
        ++uploads_this_frame_;

        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:decoded->width
                                                                                     height:decoded->height
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> tex = [device_ newTextureWithDescriptor:td];
        if (!tex) return nullptr;
        [tex replaceRegion:MTLRegionMake2D(0, 0, decoded->width, decoded->height)
               mipmapLevel:0
                 withBytes:decoded->rgba.data()
               bytesPerRow:decoded->width * 4];
        auto [ins, _] = image_cache_.emplace(path, MetalTexEntry{tex, decoded->width, decoded->height,
                                                                 decoded->crop_u0, decoded->crop_v0,
                                                                 decoded->crop_u1, decoded->crop_v1});
        return &ins->second;
    }

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLRenderPipelineState> ui_pipe_ = nil;
    id<MTLRenderPipelineState> glass_pipe_ = nil;
    id<MTLBuffer> vbo_ = nil;
    id<MTLTexture> white_tex_ = nil;
    id<MTLTexture> atlas_tex_ = nil;
    id<MTLTexture> backdrop_tex_ = nil;
    CAMetalLayer* layer_ = nil;

    FT_Library ft_lib_ = nullptr;
    FT_Face ft_reg_ = nullptr;
    FT_Face ft_bold_ = nullptr;

    std::vector<uint8_t> atlas_cpu_;
    bool atlas_dirty_ = false;
    uint32_t shelf_x_ = 2, shelf_y_ = 2, shelf_row_h_ = 0;
    std::unordered_map<GpuGlyphKey, GpuGlyphInfo, GpuGlyphKeyHash> glyph_cache_;
    std::unordered_map<std::string, MetalTexEntry> image_cache_;
    MetalTexEntry video_tex_[3]{};
    uint32_t video_ring_idx_ = 0;
    uint64_t video_tex_seq_ = 0;
    std::vector<uint8_t> video_scratch_rgba_;
    std::vector<MetalUiVertex> verts_;
    std::vector<MetalRenderStep> steps_;
    uint32_t uploads_this_frame_ = 0;

    uint32_t fb_w_ = 0;
    uint32_t fb_h_ = 0;
    float dpr_ = 2.0f;
    bool ready_ = false;
};

} // namespace

std::unique_ptr<DesktopRendererSurface> create_metal_desktop_renderer(DesktopPlatform&) {
    return std::make_unique<MetalDesktopRenderer>();
}

namespace {
struct MetalDesktopAutoReg {
    MetalDesktopAutoReg() {
        register_desktop_renderer_factory(&create_metal_desktop_renderer);
    }
};
static MetalDesktopAutoReg g_mtl_desktop_autoreg{};
} // namespace

} // namespace pixelzero::platform

#endif // !TARGET_OS_IPHONE
#endif // __APPLE__ && PIXELZERO_DESKTOP_METAL
