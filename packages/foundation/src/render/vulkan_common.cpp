#include "pixelzero/foundation/render/vulkan_common.hpp"

#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
#include "liquid_glass_frag_spv.hpp"
#include "liquid_glass_vert_spv.hpp"
#include "ui_quad_frag_spv.hpp"
#include "ui_quad_vert_spv.hpp"
#endif

#if defined(PIXELZERO_HAS_AOT_METALLIB) && PIXELZERO_HAS_AOT_METALLIB
#include "pixelzero_metallib.hpp"
#endif

#include "ft2build.h"
#include "google_sans_embedded.hpp"
#include "lucide_icons.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>

namespace pixelzero {

// ============================================================================
// AotShaders: Shared SPIR-V & MSL Accessors
// ============================================================================

std::span<const uint32_t> AotShaders::ui_quad_vert_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kUiQuadVertSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> AotShaders::ui_quad_frag_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kUiQuadFragSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> AotShaders::liquid_glass_vert_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kLiquidGlassVertSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> AotShaders::liquid_glass_frag_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kLiquidGlassFragSpv;
#else
    return {};
#endif
}

std::span<const uint8_t> AotShaders::shared_metallib() noexcept {
#if defined(PIXELZERO_HAS_AOT_METALLIB) && PIXELZERO_HAS_AOT_METALLIB
    return pixelzero::shaders::kPixelZeroMetalLib;
#else
    return {};
#endif
}

std::string_view AotShaders::shared_metal_msl() noexcept {
    return R"MSL(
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
}

} // namespace pixelzero

namespace pixelzero::render {

// ============================================================================
// GpuGlyphAtlas: Shared 2048x2048 R8 Shelf-Packing FreeType Glyph Atlas
// ============================================================================

struct GpuGlyphAtlas::FtState {
    FT_Library lib = nullptr;
    FT_Face reg = nullptr;
    FT_Face bold = nullptr;
};

GpuGlyphAtlas::GpuGlyphAtlas() = default;

GpuGlyphAtlas::~GpuGlyphAtlas() {
    shutdown();
}

bool GpuGlyphAtlas::initialize() {
    if (initialized_) return true;
    ft_ = new FtState();
    if (FT_Init_FreeType(&ft_->lib) != 0) {
        delete ft_;
        ft_ = nullptr;
        return false;
    }
    if (FT_New_Memory_Face(ft_->lib,
                           pixelzero::vendor::fonts::kGoogleSansRegular,
                           static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansRegular_len),
                           0, &ft_->reg) != 0) {
        shutdown();
        return false;
    }
    FT_New_Memory_Face(ft_->lib,
                       pixelzero::vendor::fonts::kGoogleSansBold,
                       static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansBold_len),
                       0, &ft_->bold);

    cpu_pixels_.assign(static_cast<size_t>(kGpuAtlasSize) * kGpuAtlasSize, 0);
    cache_.clear();
    shelf_x_ = 2;
    shelf_y_ = 2;
    shelf_row_h_ = 0;
    dirty_y0_ = 0;
    dirty_y1_ = kGpuAtlasSize;
    dirty_ = true;
    full_reset_ = true;
    initialized_ = true;
    return true;
}

void GpuGlyphAtlas::shutdown() {
    if (ft_) {
        if (ft_->bold) FT_Done_Face(ft_->bold);
        if (ft_->reg) FT_Done_Face(ft_->reg);
        if (ft_->lib) FT_Done_FreeType(ft_->lib);
        delete ft_;
        ft_ = nullptr;
    }
    cache_.clear();
    cpu_pixels_.clear();
    shelf_x_ = 2;
    shelf_y_ = 2;
    shelf_row_h_ = 0;
    clear_dirty();
    initialized_ = false;
}

float GpuGlyphAtlas::ascender_px(uint16_t px_size, bool bold) const {
    if (!initialized_ || !ft_) return static_cast<float>(px_size) * 0.8f;
    FT_Face face = (bold && ft_->bold) ? ft_->bold : ft_->reg;
    if (!face) return static_cast<float>(px_size) * 0.8f;
    FT_Set_Pixel_Sizes(face, 0, px_size);
    return static_cast<float>(face->ascender);
}

const GpuGlyphInfo* GpuGlyphAtlas::get_or_raster_glyph(uint32_t codepoint, uint16_t px_size, bool bold) {
    if (!initialized_ || !ft_) return nullptr;
    GpuGlyphKey key{codepoint, px_size, bold};
    if (auto it = cache_.find(key); it != cache_.end()) {
        return &it->second;
    }

    FT_Face face = (bold && ft_->bold) ? ft_->bold : ft_->reg;
    if (!face) return nullptr;
    FT_Set_Pixel_Sizes(face, 0, px_size);
    if (FT_Load_Char(face, codepoint, FT_LOAD_RENDER) != 0) return nullptr;

    const auto& bm = face->glyph->bitmap;
    const uint32_t gw = bm.width;
    const uint32_t gh = bm.rows;

    if (gw > 0 && gh > 0) {
        if (shelf_x_ + gw + 2 >= kGpuAtlasSize) {
            shelf_x_ = 2;
            shelf_y_ += shelf_row_h_ + 2;
            shelf_row_h_ = 0;
        }
        if (shelf_y_ + gh + 2 >= kGpuAtlasSize) {
            std::fill(cpu_pixels_.begin(), cpu_pixels_.end(), 0);
            cache_.clear();
            shelf_x_ = 2;
            shelf_y_ = 2;
            shelf_row_h_ = 0;
            dirty_y0_ = 0;
            dirty_y1_ = kGpuAtlasSize;
            full_reset_ = true;
        }
        for (uint32_t r = 0; r < gh; ++r) {
            std::memcpy(cpu_pixels_.data() + static_cast<size_t>(shelf_y_ + r) * kGpuAtlasSize + shelf_x_,
                        bm.buffer + static_cast<size_t>(r) * gw, gw);
        }
        dirty_y0_ = std::min(dirty_y0_, shelf_y_);
        dirty_y1_ = std::max(dirty_y1_, std::min(kGpuAtlasSize, shelf_y_ + gh));
        dirty_ = true;
    }

    GpuGlyphInfo info{};
    info.gw = static_cast<int>(gw);
    info.gh = static_cast<int>(gh);
    info.bearing_x = face->glyph->bitmap_left;
    info.bearing_y = face->glyph->bitmap_top;
    info.advance_x = static_cast<float>(face->glyph->advance.x) / 64.0f;
    if (gw > 0 && gh > 0) {
        info.u0 = static_cast<float>(shelf_x_) / static_cast<float>(kGpuAtlasSize);
        info.v0 = static_cast<float>(shelf_y_) / static_cast<float>(kGpuAtlasSize);
        info.u1 = static_cast<float>(shelf_x_ + gw) / static_cast<float>(kGpuAtlasSize);
        info.v1 = static_cast<float>(shelf_y_ + gh) / static_cast<float>(kGpuAtlasSize);
        shelf_x_ += gw + 2;
        shelf_row_h_ = std::max(shelf_row_h_, gh);
    }

    auto [ins, _] = cache_.emplace(key, info);
    return &ins->second;
}

// ============================================================================
// Geometry & Text Helpers
// ============================================================================

CoverUvRect compute_cover_uvs(uint32_t tex_w, uint32_t tex_h,
                              float crop_u0, float crop_v0,
                              float crop_u1, float crop_v1,
                              float box_w, float box_h) noexcept {
    CoverUvRect out{crop_u0, crop_v0, crop_u1, crop_v1};
    if (tex_w == 0 || tex_h == 0 || box_w <= 0.0f || box_h <= 0.0f) return out;

    const float cw = std::max(1.0f, (crop_u1 - crop_u0) * static_cast<float>(tex_w));
    const float ch = std::max(1.0f, (crop_v1 - crop_v0) * static_cast<float>(tex_h));
    const float tex_asp = cw / ch;
    const float box_asp = box_w / std::max(1.0f, box_h);

    if (tex_asp > box_asp) {
        const float keep = (crop_u1 - crop_u0) * (box_asp / tex_asp);
        const float mid = (crop_u0 + crop_u1) * 0.5f;
        out.u0 = mid - keep * 0.5f;
        out.u1 = mid + keep * 0.5f;
    } else if (tex_asp < box_asp) {
        const float keep = (crop_v1 - crop_v0) * (tex_asp / box_asp);
        const float mid = (crop_v0 + crop_v1) * 0.5f;
        out.v0 = mid - keep * 0.5f;
        out.v1 = mid + keep * 0.5f;
    }
    return out;
}

bool contains_complex_script(std::string_view text) noexcept {
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        const uint8_t b0 = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0;
        if (b0 < 0x80) {
            cp = b0;
            i += 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(text[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((b0 & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(text[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(text[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((b0 & 0x07u) << 18) |
                 ((static_cast<uint8_t>(text[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(text[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(text[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            i += 1;
            continue;
        }

        if ((cp >= 0x0590 && cp <= 0x08FF) || // Hebrew, Arabic, Syriac, Thaana
            (cp >= 0x0900 && cp <= 0x0DFF) || // Devanagari, Bengali, Gurmukhi, Gujarati, Oriya, Tamil, Telugu, Kannada, Malayalam, Sinhala
            (cp >= 0x0E00 && cp <= 0x109F) || // Thai, Lao, Tibetan, Myanmar
            (cp >= 0x1100 && cp <= 0x11FF) || // Hangul Jamo
            (cp >= 0x3000 && cp <= 0x9FFF) || // CJK, Hiragana, Katakana
            (cp >= 0xAC00 && cp <= 0xD7AF) || // Hangul Syllables
            (cp >= 0x1F000 && cp <= 0x1FAFF)) // Emoji
        {
            return true;
        }
    }
    return false;
}

// ============================================================================
// Vertex Emitters & Frame Snapshot Compiler
// ============================================================================

namespace {

inline std::array<float, 4> to_f4(Color c, float op) noexcept {
    return {c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, (c.a / 255.0f) * op};
}

inline std::array<float, 4> lerp_f4(const std::array<float, 4>& a,
                                    const std::array<float, 4>& b,
                                    float t) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    return {
        a[0] + (b[0] - a[0]) * u,
        a[1] + (b[1] - a[1]) * u,
        a[2] + (b[2] - a[2]) * u,
        a[3] + (b[3] - a[3]) * u
    };
}

inline void push_quad_vertices(std::vector<UiVertex>& verts,
                               QuadTopology topo,
                               const UiVertex& tl,
                               const UiVertex& tr,
                               const UiVertex& br,
                               const UiVertex& bl) {
    if (topo == QuadTopology::Indexed4) {
        verts.push_back(tl);
        verts.push_back(tr);
        verts.push_back(br);
        verts.push_back(bl);
    } else {
        verts.push_back(tl);
        verts.push_back(tr);
        verts.push_back(br);
        verts.push_back(tl);
        verts.push_back(br);
        verts.push_back(bl);
    }
}

void emit_axis_quad(std::vector<UiVertex>& verts,
                    QuadTopology topo,
                    float x, float y, float w, float h,
                    float u0, float v0, float u1, float v1,
                    const std::array<float, 4>& c_tl,
                    const std::array<float, 4>& c_tr,
                    const std::array<float, 4>& c_br,
                    const std::array<float, 4>& c_bl,
                    const std::array<float, 4>& bc,
                    float radius, float border_w, float softness, float mode) {
    const float hw = w * 0.5f;
    const float hh = h * 0.5f;
    auto mk = [&](float px, float py, float lx, float ly, float u, float v, const std::array<float, 4>& col) {
        UiVertex vt{};
        vt.pos[0] = px; vt.pos[1] = py;
        vt.local_pos[0] = lx; vt.local_pos[1] = ly;
        vt.half_size[0] = hw; vt.half_size[1] = hh;
        vt.uv[0] = u; vt.uv[1] = v;
        std::memcpy(vt.color, col.data(), 16);
        std::memcpy(vt.border_col, bc.data(), 16);
        vt.params[0] = radius;
        vt.params[1] = border_w;
        vt.params[2] = softness;
        vt.params[3] = mode;
        return vt;
    };
    const UiVertex tl = mk(x, y, -hw, -hh, u0, v0, c_tl);
    const UiVertex tr = mk(x + w, y, hw, -hh, u1, v0, c_tr);
    const UiVertex br = mk(x + w, y + h, hw, hh, u1, v1, c_br);
    const UiVertex bl = mk(x, y + h, -hw, hh, u0, v1, c_bl);
    push_quad_vertices(verts, topo, tl, tr, br, bl);
}

void emit_capsule_segment(std::vector<UiVertex>& verts,
                          QuadTopology topo,
                          float ax, float ay, float bx, float by,
                          float stroke_w, const std::array<float, 4>& col) {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float len = std::hypot(dx, dy);
    const float ux = (len > 1e-4f) ? (dx / len) : 1.0f;
    const float uy = (len > 1e-4f) ? (dy / len) : 0.0f;
    const float nx = -uy;
    const float ny = ux;

    const float pad = 1.5f;
    const float hw = len * 0.5f + stroke_w * 0.5f;
    const float hh = stroke_w * 0.5f;
    const float qhw = hw + pad;
    const float qhh = hh + pad;
    const float cx = (ax + bx) * 0.5f;
    const float cy = (ay + by) * 0.5f;

    auto mk = [&](float lx, float ly) {
        UiVertex vt{};
        vt.pos[0] = cx + ux * lx + nx * ly;
        vt.pos[1] = cy + uy * lx + ny * ly;
        vt.local_pos[0] = lx;
        vt.local_pos[1] = ly;
        vt.half_size[0] = hw;
        vt.half_size[1] = hh;
        std::memcpy(vt.color, col.data(), 16);
        vt.params[0] = hh;
        vt.params[1] = 0.0f;
        vt.params[2] = 0.0f;
        vt.params[3] = 0.0f;
        return vt;
    };
    const UiVertex tl = mk(-qhw, -qhh);
    const UiVertex tr = mk(qhw, -qhh);
    const UiVertex br = mk(qhw, qhh);
    const UiVertex bl = mk(-qhw, qhh);
    push_quad_vertices(verts, topo, tl, tr, br, bl);
}

struct RotXform {
    float cx = 0.0f;
    float cy = 0.0f;
    float c = 1.0f;
    float s = 0.0f;
};

inline void fnv1a_bytes(uint64_t& h, const void* data, size_t n) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
}

inline void fnv1a_qfloat(uint64_t& h, float v) noexcept {
    // Quantize to 1e-3 precision to eliminate -0.0 / platform FMA rounding drift
    const int32_t q = std::isfinite(v) ? static_cast<int32_t>(std::llround(v * 1000.0)) : 0;
    fnv1a_bytes(h, &q, sizeof(q));
}

inline void fnv1a_vertex(uint64_t& h, const UiVertex& v) noexcept {
    fnv1a_qfloat(h, v.pos[0]); fnv1a_qfloat(h, v.pos[1]);
    fnv1a_qfloat(h, v.local_pos[0]); fnv1a_qfloat(h, v.local_pos[1]);
    fnv1a_qfloat(h, v.half_size[0]); fnv1a_qfloat(h, v.half_size[1]);
    fnv1a_qfloat(h, v.uv[0]); fnv1a_qfloat(h, v.uv[1]);
    for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, v.color[i]);
    for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, v.border_col[i]);
    for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, v.params[i]);
}

} // namespace

uint64_t CompiledFrame::geometry_hash() const noexcept {
    uint64_t h = 14695981039346656037ull;
    const uint32_t step_count = static_cast<uint32_t>(steps.size());
    fnv1a_bytes(h, &step_count, sizeof(step_count));

    for (const auto& step : steps) {
        const uint8_t kind = static_cast<uint8_t>(step.kind);
        fnv1a_bytes(h, &kind, sizeof(kind));
        fnv1a_bytes(h, &step.scissor.x, sizeof(step.scissor.x));
        fnv1a_bytes(h, &step.scissor.y, sizeof(step.scissor.y));
        fnv1a_bytes(h, &step.scissor.w, sizeof(step.scissor.w));
        fnv1a_bytes(h, &step.scissor.h, sizeof(step.scissor.h));

        if (step.kind == RenderStep::Kind::Glass) {
            fnv1a_qfloat(h, step.glass.size[0]); fnv1a_qfloat(h, step.glass.size[1]);
            fnv1a_qfloat(h, step.glass.touch_pos[0]); fnv1a_qfloat(h, step.glass.touch_pos[1]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.rect[i]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.tint_color[i]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.optics_a[i]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.optics_b[i]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.optics_c[i]);
            for (int i = 0; i < 4; ++i) fnv1a_qfloat(h, step.glass.optics_d[i]);
        } else {
            const uint8_t use_atlas = step.use_atlas ? 1 : 0;
            fnv1a_bytes(h, &use_atlas, sizeof(use_atlas));
            fnv1a_bytes(h, &step.texture_id, sizeof(step.texture_id));
            fnv1a_bytes(h, &step.pipeline_tag, sizeof(step.pipeline_tag));

            // Normalize both Indexed4 (4 verts/quad) and Triangles6 (6 verts/quad) into the
            // exact same triangle vertex stream (tl, tr, br, tl, br, bl) for topology-agnostic parity.
            if (topology == QuadTopology::Indexed4) {
                for (uint32_t i = step.first_vertex;
                     i + 3 < step.first_vertex + step.vertex_count && i + 3 < vertices.size();
                     i += 4) {
                    fnv1a_vertex(h, vertices[i + 0]);
                    fnv1a_vertex(h, vertices[i + 1]);
                    fnv1a_vertex(h, vertices[i + 2]);
                    fnv1a_vertex(h, vertices[i + 0]);
                    fnv1a_vertex(h, vertices[i + 2]);
                    fnv1a_vertex(h, vertices[i + 3]);
                }
            } else {
                for (uint32_t i = step.first_vertex;
                     i < step.first_vertex + step.vertex_count && i < vertices.size();
                     ++i) {
                    fnv1a_vertex(h, vertices[i]);
                }
            }
        }
    }
    return h;
}

void compile_frame_snapshot(const FrameSnapshot& snapshot,
                            uint32_t fb_width,
                            uint32_t fb_height,
                            float dpr,
                            QuadTopology topology,
                            GpuGlyphAtlas& atlas,
                            const FrameCompilerCallbacks& callbacks,
                            CompiledFrame& out) {
    out.clear(topology);
    if (fb_width == 0 || fb_height == 0) return;

    out.damage_rect_count = static_cast<uint32_t>(snapshot.damage_rects.size());

    float s = (snapshot.viewport_width > 0)
        ? (static_cast<float>(fb_width) / static_cast<float>(snapshot.viewport_width))
        : dpr;
    if (s < 0.5f || !std::isfinite(s)) s = std::max(0.5f, dpr);

    // Precompute physical-pixel damage rects for optional vertex-build culling
    std::vector<Rect> phys_damage;
    if (callbacks.enable_damage_culling && !snapshot.damage_rects.empty()) {
        phys_damage.reserve(snapshot.damage_rects.size());
        for (const auto& dr : snapshot.damage_rects) {
            if (dr.empty()) continue;
            phys_damage.push_back(Rect{dr.x * s, dr.y * s, dr.w * s, dr.h * s});
        }
    }

    const ScissorRect full_sc{0, 0, fb_width, fb_height};
    std::vector<ScissorRect> clip_stack{full_sc};
    std::vector<float> op_stack{1.0f};
    std::vector<RotXform> rot_stack;
    std::vector<uint8_t> glass_region_consumed(snapshot.glass_regions.size(), 0);
    size_t glass_region_cursor = 0;
    std::vector<uint32_t> captured_morph_groups;

    auto intersects_damage = [&](float x, float y, float w, float h) noexcept -> bool {
        if (phys_damage.empty() || !rot_stack.empty()) return true;
        const Rect r{x, y, w, h};
        for (const auto& d : phys_damage) {
            if (!r.intersect(d).empty()) return true;
        }
        return false;
    };

    auto push_quad_step = [&](bool use_atlas, uint32_t fv, uint64_t tex_id = 0, uint64_t pipe_tag = 0,
                              bool invalidates_morph_cache = true) {
        const uint32_t cnt = static_cast<uint32_t>(out.vertices.size()) - fv;
        if (cnt == 0) return;

        // Any newly drawn non-shadow quad invalidates active morph-group captures for subsequent glass layers
        if (invalidates_morph_cache) {
            captured_morph_groups.clear();
        }

        if (!rot_stack.empty()) {
            for (auto it = rot_stack.rbegin(); it != rot_stack.rend(); ++it) {
                for (uint32_t i = fv; i < fv + cnt; ++i) {
                    const float dx = out.vertices[i].pos[0] - it->cx;
                    const float dy = out.vertices[i].pos[1] - it->cy;
                    out.vertices[i].pos[0] = it->cx + dx * it->c - dy * it->s;
                    out.vertices[i].pos[1] = it->cy + dx * it->s + dy * it->c;
                }
            }
        }

        const ScissorRect& sc = clip_stack.back();
        if (sc.w == 0 || sc.h == 0) return;
        if (!out.steps.empty() &&
            out.steps.back().kind == RenderStep::Kind::Quads &&
            out.steps.back().use_atlas == use_atlas &&
            out.steps.back().texture_id == tex_id &&
            out.steps.back().pipeline_tag == pipe_tag &&
            out.steps.back().scissor == sc &&
            out.steps.back().first_vertex + out.steps.back().vertex_count == fv) {
            out.steps.back().vertex_count += cnt;
        } else {
            RenderStep st{};
            st.kind = RenderStep::Kind::Quads;
            st.first_vertex = fv;
            st.vertex_count = cnt;
            st.use_atlas = use_atlas;
            st.texture_id = tex_id;
            st.pipeline_tag = pipe_tag;
            st.scissor = sc;
            out.steps.push_back(st);
        }
    };

    const std::array<float, 4> zc{0.0f, 0.0f, 0.0f, 0.0f};

    for (const auto& cmd : snapshot.commands) {
        if (cmd.type == DrawCommandType::PushClip) {
            const int32_t x0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.x * s)), 0, static_cast<int32_t>(fb_width));
            const int32_t y0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.y * s)), 0, static_cast<int32_t>(fb_height));
            const int32_t x1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.right() * s)), 0, static_cast<int32_t>(fb_width));
            const int32_t y1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.bottom() * s)), 0, static_cast<int32_t>(fb_height));
            const ScissorRect& p = clip_stack.back();
            const int32_t ix0 = std::max(x0, p.x);
            const int32_t iy0 = std::max(y0, p.y);
            const int32_t ix1 = std::min(x1, p.x + static_cast<int32_t>(p.w));
            const int32_t iy1 = std::min(y1, p.y + static_cast<int32_t>(p.h));
            clip_stack.push_back(ScissorRect{
                ix0, iy0,
                static_cast<uint32_t>(std::max(0, ix1 - ix0)),
                static_cast<uint32_t>(std::max(0, iy1 - iy0))
            });
            continue;
        }
        if (cmd.type == DrawCommandType::PopClip) {
            if (clip_stack.size() > 1) clip_stack.pop_back();
            continue;
        }
        if (cmd.type == DrawCommandType::PushOpacity) {
            op_stack.push_back(op_stack.back() * cmd.opacity);
            continue;
        }
        if (cmd.type == DrawCommandType::PopOpacity) {
            if (op_stack.size() > 1) op_stack.pop_back();
            continue;
        }
        if (cmd.type == DrawCommandType::PushRotation) {
            rot_stack.push_back(RotXform{
                (cmd.bounds.x + cmd.bounds.w * 0.5f) * s,
                (cmd.bounds.y + cmd.bounds.h * 0.5f) * s,
                std::cos(cmd.icon_rotation),
                std::sin(cmd.icon_rotation)
            });
            continue;
        }
        if (cmd.type == DrawCommandType::PopRotation) {
            if (!rot_stack.empty()) rot_stack.pop_back();
            continue;
        }

        const float op = op_stack.back() * cmd.opacity;
        if (op <= 0.004f) continue;

        const Rect pr{cmd.bounds.x * s, cmd.bounds.y * s, cmd.bounds.w * s, cmd.bounds.h * s};

        if (cmd.type == DrawCommandType::RoundedRect ||
            (cmd.type == DrawCommandType::LiquidGlassPanel && !callbacks.enable_glass_steps)) {
            if (!intersects_damage(pr.x, pr.y, pr.w, pr.h)) {
                ++out.damage_culled_commands;
                continue;
            }
            const uint32_t fv = static_cast<uint32_t>(out.vertices.size());
            const auto c0 = to_f4(cmd.fill_color, op);
            const auto bc = to_f4(cmd.border_color, op);
            std::array<float, 4> c_tl = c0, c_tr = c0, c_br = c0, c_bl = c0;
            if (cmd.has_gradient) {
                const auto c1 = to_f4(cmd.gradient_end_color, op);
                const float rad = cmd.gradient_angle_deg * 0.0174532925f;
                const float dx = std::cos(rad);
                const float dy = std::sin(rad);
                auto corner_t = [&](float nx, float ny) {
                    return 0.5f + 0.5f * (nx * dx + ny * dy);
                };
                c_tl = lerp_f4(c0, c1, corner_t(-1.0f, -1.0f));
                c_tr = lerp_f4(c0, c1, corner_t( 1.0f, -1.0f));
                c_br = lerp_f4(c0, c1, corner_t( 1.0f,  1.0f));
                c_bl = lerp_f4(c0, c1, corner_t(-1.0f,  1.0f));
            }
            emit_axis_quad(out.vertices, topology,
                           pr.x, pr.y, pr.w, pr.h,
                           0.0f, 0.0f, 1.0f, 1.0f,
                           c_tl, c_tr, c_br, c_bl, bc,
                           cmd.radii.tl * s, cmd.border_width * s, 0.0f, 0.0f);
            push_quad_step(false, fv, 0);
        } else if (cmd.type == DrawCommandType::LiquidGlassPanel) {
            const auto& g = cmd.glass;
            const float shadow_pad = (g.lighting.show_shadow && g.lighting.shadow_opacity > 0.005f)
                ? (g.lighting.shadow_blur * s * 1.5f)
                : 0.0f;
            if (!intersects_damage(pr.x - shadow_pad, pr.y - shadow_pad,
                                   pr.w + shadow_pad * 2.0f, pr.h + shadow_pad * 2.0f)) {
                ++out.damage_culled_commands;
                continue;
            }
            if (g.lighting.show_shadow && g.lighting.shadow_opacity > 0.005f) {
                const uint32_t sfv = static_cast<uint32_t>(out.vertices.size());
                const float soft = g.lighting.shadow_blur * s;
                const float pad = soft * 1.5f;
                const float oy = g.lighting.shadow_offset_y * s;
                const std::array<float, 4> sc_col{0.0f, 0.0f, 0.0f, g.lighting.shadow_opacity * op};
                emit_axis_quad(out.vertices, topology,
                               pr.x - pad, pr.y - pad + oy, pr.w + pad * 2.0f, pr.h + pad * 2.0f,
                               0.0f, 0.0f, 1.0f, 1.0f,
                               sc_col, sc_col, sc_col, sc_col, zc,
                               cmd.radii.tl * s, 0.0f, soft, 0.0f);
                push_quad_step(false, sfv, 0, 0, false);
            }

            LiquidGlassUniforms u{};
            u.size[0] = static_cast<float>(fb_width);
            u.size[1] = static_cast<float>(fb_height);
            u.touch_pos[0] = cmd.local_touch_pos.x * s;
            u.touch_pos[1] = cmd.local_touch_pos.y * s;
            u.rect[0] = pr.x;
            u.rect[1] = pr.y;
            u.rect[2] = pr.right();
            u.rect[3] = pr.bottom();
            u.tint_color[0] = g.tint_color.r / 255.0f;
            u.tint_color[1] = g.tint_color.g / 255.0f;
            u.tint_color[2] = g.tint_color.b / 255.0f;
            u.tint_color[3] = g.tint_opacity * op;
            u.optics_a[0] = cmd.radii.tl * s;
            u.optics_a[1] = g.refraction.refraction_strength * 26.0f * s;
            u.optics_a[2] = g.refraction.edge_refraction_width * s;
            u.optics_a[3] = g.refraction.chromatic_aberration;
            u.optics_b[0] = g.blur_radius * s;
            u.optics_b[1] = g.diffusion;
            u.optics_b[2] = g.diffusion_spread * s;
            u.optics_b[3] = g.lighting.specular_intensity;
            u.optics_c[0] = g.lighting.light_angle_deg * 0.0174532925f;
            u.optics_c[1] = g.backdrop_saturation;
            u.optics_c[2] = g.lighting.dim;
            u.optics_c[3] = op;
            u.optics_d[0] = cmd.local_touch_glow * 0.78f;
            u.optics_d[1] = (cmd.border_width > 0.0f ? cmd.border_width : g.lighting.border_width) * s;
            u.optics_d[2] = g.lighting.border_alpha;
            u.optics_d[3] = g.lighting.border_is_light ? 1.0f : 0.0f;

            // Match against snapshot.glass_regions to honor backdrop_dirty & morph_group_id caches
            const GlassBackdropRegion* matched_region = nullptr;
            auto rect_matches = [&](const Rect& a, const Rect& b) noexcept {
                return std::abs(a.x - b.x) <= 2.0f && std::abs(a.y - b.y) <= 2.0f &&
                       std::abs(a.w - b.w) <= 2.0f && std::abs(a.h - b.h) <= 2.0f;
            };
            if (glass_region_cursor < snapshot.glass_regions.size() &&
                !glass_region_consumed[glass_region_cursor] &&
                rect_matches(snapshot.glass_regions[glass_region_cursor].capture_rect, cmd.bounds)) {
                glass_region_consumed[glass_region_cursor] = 1;
                matched_region = &snapshot.glass_regions[glass_region_cursor++];
            } else {
                for (size_t ri = 0; ri < snapshot.glass_regions.size(); ++ri) {
                    if (!glass_region_consumed[ri] &&
                        rect_matches(snapshot.glass_regions[ri].capture_rect, cmd.bounds)) {
                        glass_region_consumed[ri] = 1;
                        matched_region = &snapshot.glass_regions[ri];
                        break;
                    }
                }
            }

            const uint32_t morph_group = (g.morph_group_id != 0)
                ? g.morph_group_id
                : (matched_region ? matched_region->morph_group_id : 0u);
            bool needs_capture = matched_region ? matched_region->backdrop_dirty : true;
            if (needs_capture && morph_group != 0) {
                for (uint32_t cg : captured_morph_groups) {
                    if (cg == morph_group) {
                        needs_capture = false;
                        break;
                    }
                }
            }

            RenderStep st{};
            st.kind = RenderStep::Kind::Glass;
            st.scissor = clip_stack.back();
            st.glass = u;
            st.backdrop_dirty = needs_capture;
            st.morph_group_id = morph_group;
            out.steps.push_back(st);
            if (needs_capture) {
                ++out.glass_passes;
                if (morph_group != 0) {
                    captured_morph_groups.push_back(morph_group);
                }
            } else {
                ++out.glass_cached_hits;
            }
        } else if (cmd.type == DrawCommandType::ImageQuad && !cmd.image_path.empty()) {
            if (!intersects_damage(pr.x, pr.y, pr.w, pr.h)) {
                ++out.damage_culled_commands;
                continue;
            }
            if (callbacks.resolve_image) {
                ResolvedTexture tex{};
                if (callbacks.resolve_image(cmd.image_path, tex) && tex.texture_id != 0) {
                    const uint32_t fv = static_cast<uint32_t>(out.vertices.size());
                    const CoverUvRect uv = compute_cover_uvs(
                        tex.width, tex.height,
                        tex.crop_u0, tex.crop_v0, tex.crop_u1, tex.crop_v1,
                        pr.w, pr.h);
                    const std::array<float, 4> wc{1.0f, 1.0f, 1.0f, op};
                    const std::array<float, 4> bc{1.0f, 1.0f, 1.0f, 0.14f * op};
                    emit_axis_quad(out.vertices, topology,
                                   pr.x, pr.y, pr.w, pr.h,
                                   uv.u0, uv.v0, uv.u1, uv.v1,
                                   wc, wc, wc, wc, bc,
                                   cmd.radii.tl * s, 0.5f * s, 0.0f, 1.0f);
                    push_quad_step(false, fv, tex.texture_id, tex.pipeline_tag);
                }
            }
        } else if (cmd.type == DrawCommandType::GlyphRun) {
            if (!intersects_damage(pr.x, pr.y, std::max(pr.w, cmd.font_size * s), std::max(pr.h, cmd.font_size * s * 1.5f))) {
                ++out.damage_culled_commands;
                continue;
            }
            const uint16_t px = static_cast<uint16_t>(std::max(10, static_cast<int>(std::round(cmd.font_size * s))));
            const float gs = (cmd.glyph_scale > 0.05f) ? cmd.glyph_scale : 1.0f;
            const auto fg = to_f4(cmd.fill_color, op);

            if (!cmd.text.empty() && callbacks.resolve_complex_text && contains_complex_script(cmd.text)) {
                ResolvedTexture ctex{};
                if (callbacks.resolve_complex_text(cmd.text, px, cmd.font_bold, ctex) && ctex.texture_id != 0) {
                    const uint32_t fv = static_cast<uint32_t>(out.vertices.size());
                    const float tw = static_cast<float>(ctex.width) * gs;
                    const float th = static_cast<float>(ctex.height) * gs;
                    emit_axis_quad(out.vertices, topology,
                                   pr.x, pr.y, tw, th,
                                   0.0f, 0.0f, 1.0f, 1.0f,
                                   fg, fg, fg, fg, zc,
                                   0.0f, 0.0f, 0.0f, 1.0f);
                    push_quad_step(false, fv, ctex.texture_id);
                    continue;
                }
            }

            if (!atlas.is_initialized()) continue;
            const float asc = atlas.ascender_px(px, cmd.font_bold);
            const float base_y = callbacks.snap_glyph_pixels
                ? std::round(pr.y + asc * gs)
                : (pr.y + asc * gs);
            float pen_x = callbacks.snap_glyph_pixels ? std::round(pr.x) : pr.x;
            const uint32_t fv = static_cast<uint32_t>(out.vertices.size());

            for (const auto& gq : cmd.glyphs) {
                const auto* gi = atlas.get_or_raster_glyph(gq.codepoint, px, cmd.font_bold);
                if (!gi) continue;
                if (gi->gw > 0 && gi->gh > 0) {
                    const float gx = callbacks.snap_glyph_pixels
                        ? std::round(pen_x + gi->bearing_x * gs)
                        : (pen_x + gi->bearing_x * gs);
                    const float gy = callbacks.snap_glyph_pixels
                        ? std::round(base_y - gi->bearing_y * gs)
                        : (base_y - gi->bearing_y * gs);
                    emit_axis_quad(out.vertices, topology,
                                   gx, gy, gi->gw * gs, gi->gh * gs,
                                   gi->u0, gi->v0, gi->u1, gi->v1,
                                   fg, fg, fg, fg, zc,
                                   0.0f, 0.0f, 0.0f, 2.0f);
                }
                pen_x += gi->advance_x * gs;
            }
            push_quad_step(true, fv, 0);
        } else if (cmd.type == DrawCommandType::VectorIcon) {
            const float icon_pad = std::max(2.0f, cmd.stroke_width * s);
            if (!intersects_damage(pr.x - icon_pad, pr.y - icon_pad, pr.w + icon_pad * 2.0f, pr.h + icon_pad * 2.0f)) {
                ++out.damage_culled_commands;
                continue;
            }
            const auto prims = vendor::lucide::get_primitives(static_cast<vendor::lucide::LucideId>(cmd.icon_id));
            if (prims.empty()) continue;

            const float sx = pr.w / 24.0f;
            const float sy = pr.h / 24.0f;
            const float unit = std::min(sx, sy);
            const float sw = std::max(1.2f, cmd.stroke_width * unit);
            const auto fg = to_f4(cmd.fill_color, op);
            const uint32_t fv = static_cast<uint32_t>(out.vertices.size());

            const bool has_rot = std::abs(cmd.icon_rotation) > 1e-4f;
            const float rc = has_rot ? std::cos(cmd.icon_rotation) : 1.0f;
            const float rs = has_rot ? std::sin(cmd.icon_rotation) : 0.0f;
            auto rot_pt = [&](float lx, float ly, float& ox, float& oy) {
                if (!has_rot) {
                    ox = pr.x + lx * sx;
                    oy = pr.y + ly * sy;
                    return;
                }
                const float dx = lx - 12.0f;
                const float dy = ly - 12.0f;
                ox = pr.x + (12.0f + dx * rc - dy * rs) * sx;
                oy = pr.y + (12.0f + dx * rs + dy * rc) * sy;
            };

            for (const auto& p : prims) {
                if (p.kind == vendor::lucide::PrimitiveKind::Line) {
                    float ax, ay, bx, by;
                    rot_pt(p.x1, p.y1, ax, ay);
                    rot_pt(p.x2, p.y2, bx, by);
                    emit_capsule_segment(out.vertices, topology, ax, ay, bx, by, sw, fg);
                } else if (p.kind == vendor::lucide::PrimitiveKind::Circle) {
                    const float cx = pr.x + p.x1 * sx;
                    const float cy = pr.y + p.y1 * sy;
                    const float rad = p.x2 * unit + sw * 0.5f;
                    emit_axis_quad(out.vertices, topology,
                                   cx - rad, cy - rad, rad * 2.0f, rad * 2.0f,
                                   0.0f, 0.0f, 1.0f, 1.0f,
                                   zc, zc, zc, zc, fg,
                                   rad, sw, 0.0f, 0.0f);
                } else if (p.kind == vendor::lucide::PrimitiveKind::RoundedRect) {
                    emit_axis_quad(out.vertices, topology,
                                   pr.x + p.x1 * sx - sw * 0.5f,
                                   pr.y + p.y1 * sy - sw * 0.5f,
                                   p.x2 * sx + sw,
                                   p.y2 * sy + sw,
                                   0.0f, 0.0f, 1.0f, 1.0f,
                                   zc, zc, zc, zc, fg,
                                   p.r * unit + sw * 0.5f, sw, 0.0f, 0.0f);
                }
            }
            push_quad_step(false, fv, 0);
        } else if (cmd.type == DrawCommandType::CircularArc) {
            const float arc_pad = std::max(2.0f, cmd.stroke_width * s);
            if (!intersects_damage(pr.x - arc_pad, pr.y - arc_pad, pr.w + arc_pad * 2.0f, pr.h + arc_pad * 2.0f)) {
                ++out.damage_culled_commands;
                continue;
            }
            const uint32_t fv = static_cast<uint32_t>(out.vertices.size());
            const float sw = std::max(2.0f, cmd.stroke_width * s);
            const auto track_c = to_f4(cmd.border_color, op);
            const auto act_c = to_f4(cmd.fill_color, op);

            if (track_c[3] > 0.004f) {
                emit_axis_quad(out.vertices, topology,
                               pr.x, pr.y, pr.w, pr.h,
                               0.0f, 0.0f, 1.0f, 1.0f,
                               zc, zc, zc, zc, track_c,
                               std::min(pr.w, pr.h) * 0.5f, sw, 0.0f, 0.0f);
            }

            const float progress = std::clamp(cmd.progress, 0.0f, 1.0f);
            if (progress > 0.005f) {
                const float cx = pr.x + pr.w * 0.5f;
                const float cy = pr.y + pr.h * 0.5f;
                const float rad = std::max(2.0f, std::min(pr.w, pr.h) * 0.5f - sw * 0.5f);
                constexpr float kTwoPi = 6.28318530718f;
                constexpr float kHalfPi = 1.57079632679f;
                const float total_ang = progress * kTwoPi;
                const int segs = std::max(4, static_cast<int>(std::ceil(progress * 64.0f)));
                for (int i = 0; i < segs; ++i) {
                    const float a0 = -kHalfPi + total_ang * (static_cast<float>(i) / static_cast<float>(segs));
                    const float a1 = -kHalfPi + total_ang * (static_cast<float>(i + 1) / static_cast<float>(segs));
                    emit_capsule_segment(out.vertices, topology,
                                         cx + std::cos(a0) * rad, cy + std::sin(a0) * rad,
                                         cx + std::cos(a1) * rad, cy + std::sin(a1) * rad,
                                         sw, act_c);
                }
            }
            push_quad_step(false, fv, 0);
        }
    }

    // Account for any declared non-dirty glass regions that had no matching command
    for (size_t ri = 0; ri < snapshot.glass_regions.size(); ++ri) {
        if (!glass_region_consumed[ri] && !snapshot.glass_regions[ri].backdrop_dirty) {
            ++out.glass_cached_hits;
        }
    }
}

// ============================================================================
// HeadlessRenderer: Shared IRenderer Implementation (CI & Parity Tests)
// ============================================================================

HeadlessRenderer::HeadlessRenderer(QuadTopology topology, bool enable_glass_steps)
    : topology_(topology), enable_glass_steps_(enable_glass_steps) {}

HeadlessRenderer::~HeadlessRenderer() {
    shutdown();
}

Status HeadlessRenderer::initialize(const SurfaceHandle& surface) {
    if (surface.width == 0 || surface.height == 0) {
        return Status::InvalidArgument("HeadlessRenderer surface dimensions must be non-zero");
    }
    if (!atlas_.initialize()) {
        return Status::Internal("Failed to initialize FreeType glyph atlas for HeadlessRenderer");
    }
    width_ = surface.width;
    height_ = surface.height;
    dpr_ = std::max(0.5f, surface.dpr);
    initialized_ = true;
    surface_valid_ = true;

    // Impeller-style precompile & 1-frame offscreen shader/atlas warmup
    const auto t0 = std::chrono::steady_clock::now();
    warmup_stats_ = PipelineWarmupStats{};
    warmup_stats_.variants_precompiled = static_cast<uint32_t>(kAllPipelineVariants.size());
    warmup_stats_.used_aot_shaders =
        !AotShaders::ui_quad_vert_spv().empty() || !AotShaders::shared_metallib().empty();
    const auto t1 = std::chrono::steady_clock::now();
    warmup_stats_.precompile_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    FrameSnapshot warmup_snap = build_shader_warmup_snapshot(64, 64);
    FrameCompilerCallbacks cbs{};
    cbs.enable_glass_steps = enable_glass_steps_;
    CompiledFrame warmup_compiled{};
    compile_frame_snapshot(warmup_snap, 64, 64, 1.0f, topology_, atlas_, cbs, warmup_compiled);
    const auto t2 = std::chrono::steady_clock::now();
    warmup_stats_.warmup_draw_calls = static_cast<uint32_t>(warmup_compiled.steps.size());
    warmup_stats_.warmup_vertices = static_cast<uint32_t>(warmup_compiled.vertices.size());
    warmup_stats_.warmup_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    warmup_stats_.warmup_executed = true;
    return Status::Ok();
}

Status HeadlessRenderer::resize(uint32_t width, uint32_t height, float dpr) {
    if (!initialized_) {
        return Status::Error(ErrorDomain::Render, 1, "HeadlessRenderer not initialized");
    }
    dpr_ = std::max(0.5f, dpr);
    if (width == 0 || height == 0) {
        surface_valid_ = false;
        return Status::Ok();
    }
    width_ = width;
    height_ = height;
    surface_valid_ = true;
    return Status::Ok();
}

Status HeadlessRenderer::configure_pacing(const FramePacer& pacer) {
    display_link_paused_ = pacer.is_display_link_paused();
    configured_hz_ = display_link_paused_ ? 0 : pacer.target_hz();
    return Status::Ok();
}

Result<RenderFrameStats> HeadlessRenderer::render_frame(const FrameSnapshot& snapshot) {
    if (!initialized_ || !surface_valid_) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "HeadlessRenderer surface unavailable"));
    }

    const auto t0 = std::chrono::steady_clock::now();
    deferred_destroy_.collect(snapshot.frame_index);

    FrameCompilerCallbacks cbs{};
    cbs.enable_glass_steps = enable_glass_steps_;
    cbs.enable_damage_culling = enable_damage_culling_;
    compile_frame_snapshot(snapshot, width_, height_, dpr_, topology_, atlas_, cbs, compiled_);
    atlas_.clear_dirty();

    RenderFrameStats stats{};
    stats.frame_index = snapshot.frame_index;
    stats.draw_calls = static_cast<uint32_t>(compiled_.steps.size());
    stats.vertex_count = static_cast<uint32_t>(compiled_.vertices.size());
    stats.glass_blur_passes = compiled_.glass_passes;
    stats.glass_cached_hits = compiled_.glass_cached_hits;
    stats.damage_rect_count = compiled_.damage_rect_count;
    stats.damage_culled_commands = compiled_.damage_culled_commands;

    const auto t1 = std::chrono::steady_clock::now();
    stats.gpu_submit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    stats.raster_ms = stats.gpu_submit_ms;
    stats.present_ms = 0.0;
    return stats;
}

void HeadlessRenderer::shutdown() {
    deferred_destroy_.flush_all();
    atlas_.shutdown();
    compiled_.clear(topology_);
    display_link_paused_ = true;
    surface_valid_ = false;
    initialized_ = false;
}

} // namespace pixelzero::render
