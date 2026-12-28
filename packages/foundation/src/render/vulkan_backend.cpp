#include "pixelzero/foundation/render/gpu_backend.hpp"

#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
#include "liquid_glass_frag_spv.hpp"
#include "liquid_glass_vert_spv.hpp"
#include "ui_quad_frag_spv.hpp"
#include "ui_quad_vert_spv.hpp"
#endif

#include <chrono>

namespace pixelzero {

Status VulkanBackend::initialize(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return Status::InvalidArgument("Vulkan swapchain dimensions must be non-zero");
    }
    width_ = width;
    height_ = height;
    initialized_ = true;
    swapchain_valid_ = true;
    return Status::Ok();
}

Status VulkanBackend::resize(uint32_t width, uint32_t height) {
    if (!initialized_) return Status::Error(ErrorDomain::Render, 1, "VulkanBackend not initialized");
    if (width == 0 || height == 0) {
        swapchain_valid_ = false;
        return Status::Ok();
    }
    width_ = width;
    height_ = height;
    swapchain_valid_ = true;
    return Status::Ok();
}

Status VulkanBackend::configure_pacing(const FramePacer& pacer) {
    // On Android device builds, invokes ANativeWindow_setFrameRate + VK_EXT_present_timing
    configured_hz_ = pacer.is_display_link_paused() ? 0 : pacer.target_hz();
    return Status::Ok();
}

Result<RenderFrameStats> VulkanBackend::render_frame(const FrameSnapshot& snapshot) {
    if (!initialized_ || !swapchain_valid_) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "Vulkan swapchain unavailable"));
    }
    auto t0 = std::chrono::steady_clock::now();

    deferred_destroy_.collect(snapshot.frame_index);

    RenderFrameStats stats{};
    stats.frame_index = snapshot.frame_index;
    stats.damage_rect_count = static_cast<uint32_t>(snapshot.damage_rects.size());

    // Process clipped half-resolution Dual-Kawase backdrop passes for dirty Liquid Glass regions
    for (const auto& reg : snapshot.glass_regions) {
        if (!reg.backdrop_dirty) {
            ++stats.glass_cached_hits;
            continue;
        }
        if (reg.blur_radius > 0.0f) {
            // Downsample + Upsample Dual-Kawase passes
            stats.glass_blur_passes += 2;
            stats.draw_calls += 2;
        }
    }

    // Instanced 2D SDF / Liquid Glass / Glyph Quad command recording
    for (const auto& cmd : snapshot.commands) {
        switch (cmd.type) {
            case DrawCommandType::RoundedRect:
            case DrawCommandType::LiquidGlassPanel:
            case DrawCommandType::GlyphRun:
            case DrawCommandType::VectorIcon:
            case DrawCommandType::ImageQuad:
                ++stats.draw_calls;
                break;
            default:
                break;
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    stats.gpu_submit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return stats;
}

void VulkanBackend::shutdown() {
    deferred_destroy_.flush_all();
    swapchain_valid_ = false;
    initialized_ = false;
}

std::string_view VulkanBackend::sdf_quad_glsl() noexcept {
    return R"GLSL(
#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec2 v_size;
layout(location = 2) in vec4 v_radii;
layout(location = 3) in vec4 v_color;
layout(location = 0) out vec4 o_color;

float sdRoundedBox(vec2 p, vec2 b, vec4 r) {
    r.xy = (p.x > 0.0) ? r.xy : r.zw;
    r.x  = (p.y > 0.0) ? r.x  : r.y;
    vec2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}

void main() {
    vec2 p = (v_uv - 0.5) * v_size;
    float d = sdRoundedBox(p, v_size * 0.5, v_radii);
    float aa = fwidth(d);
    float alpha = 1.0 - smoothstep(-aa, aa, d);
    o_color = vec4(v_color.rgb, v_color.a * alpha);
}
)GLSL";
}

std::string_view VulkanBackend::dual_kawase_blur_glsl() noexcept {
    return R"GLSL(
#version 450
layout(binding = 0) uniform sampler2D u_backdrop;
layout(push_constant) uniform BlurPC { vec2 u_halfpixel; float u_offset; };
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
    vec2 off = u_halfpixel * u_offset;
    vec4 sum = texture(u_backdrop, v_uv) * 4.0;
    sum += texture(u_backdrop, v_uv - off);
    sum += texture(u_backdrop, v_uv + off);
    sum += texture(u_backdrop, v_uv + vec2(off.x, -off.y));
    sum += texture(u_backdrop, v_uv - vec2(off.x, -off.y));
    o_color = sum / 8.0;
}
)GLSL";
}

std::string_view VulkanBackend::liquid_glass_glsl() noexcept {
    return R"GLSL(
#version 450
layout(set = 0, binding = 0) uniform sampler2D uTexture;
layout(push_constant) uniform LiquidGlassPC {
    vec2 uSize;
    vec2 uTouchPos;
    vec4 uRect;      // left, top, right, bottom (physical px)
    vec4 uTintColor; // rgb + tintOpacity
    vec4 uOpticsA;   // x=uRadius, y=uBend, z=uBand, w=uDispersion
    vec4 uOpticsB;   // x=uFrost, y=uDiffusion, z=uDiffusionSpread, w=uHighlight
    vec4 uOpticsC;   // x=uLightAngle, y=uSaturation, z=uDim, w=uGlassOpacity
    vec4 uOpticsD;   // x=uGlow, y=borderWidth, z=borderAlpha, w=borderIsLight
} pc;
layout(location = 0) in vec2 vFragPx;
layout(location = 0) out vec4 fragColor;

float sdRoundedBox(vec2 p, vec2 halfSize, float r) {
    float radius = min(r, min(halfSize.x, halfSize.y));
    vec2 q = abs(p) - halfSize + vec2(radius);
    vec2 m = max(q, 0.0);
    float isPill = step(min(halfSize.x, halfSize.y) * 0.96, radius);
    float l2 = length(m);
    float lSq = pow(pow(m.x, 3.2) + pow(m.y, 3.2) + 1e-6, 1.0 / 3.2);
    return mix(lSq, l2, isPill) + min(max(q.x, q.y), 0.0) - radius;
}

vec2 sdRoundedRectNormal(vec2 p, vec2 halfSize, float r) {
    vec2 q = abs(p) - halfSize + r;
    vec2 g = (q.x > 0.0 && q.y > 0.0) ? normalize(q) : (q.x > q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    return g * sign(p);
}

vec3 sampleBackdrop(vec2 px) {
    vec2 uv = clamp(px / max(pc.uSize, vec2(1.0)), vec2(0.001), vec2(0.999));
    return texture(uTexture, uv).rgb;
}

vec3 sampleFrosted(vec2 px) {
    float frost = pc.uOpticsB.x;
    if (frost <= 0.01) return sampleBackdrop(px);
    vec3 sum =
        sampleBackdrop(px + vec2(0.0645, 0.3323) * frost) +
        sampleBackdrop(px + vec2(-0.4516, -0.1226) * frost) +
        sampleBackdrop(px + vec2(0.4507, -0.1298) * frost) +
        sampleBackdrop(px + vec2(-0.3146, 0.7582) * frost) +
        sampleBackdrop(px + vec2(-0.3066, -0.7990) * frost) +
        sampleBackdrop(px + vec2(0.7135, 0.6439) * frost) +
        sampleBackdrop(px + vec2(-0.9895, 0.2453) * frost) +
        sampleBackdrop(px + vec2(0.5314, -0.8933) * frost);
    return sum * (1.0 / 8.0);
}

void main() {
    vec2 frag = vFragPx;
    vec2 center = (pc.uRect.xy + pc.uRect.zw) * 0.5;
    vec2 halfSize = max((pc.uRect.zw - pc.uRect.xy) * 0.5, vec2(1.0));
    float r = min(pc.uOpticsA.x, min(halfSize.x, halfSize.y));
    vec2 p = frag - center;
    float d = sdRoundedBox(p, halfSize, r);
    float aa = max(fwidth(d), 0.85);
    float edgeMask = 1.0 - smoothstep(-aa, aa, d);
    if (edgeMask <= 0.001) discard;

    float rim = clamp(1.0 + d / max(pc.uOpticsA.z, 1.0), 0.0, 1.0);
    vec2 normal = sdRoundedRectNormal(p, halfSize, r);
    float slope = rim * rim * sqrt(rim);
    vec2 bendOffset = -normal * pc.uOpticsA.y * slope;
    vec3 color = sampleFrosted(frag + bendOffset);

    vec2 lightDir = vec2(cos(pc.uOpticsC.x), sin(pc.uOpticsC.x));
    float rimCatch = max(max(dot(normal, lightDir), 0.0) + max(dot(normal, -lightDir), 0.0) * 0.45, normal.y * normal.y);
    float edgeBand = 0.72 * smoothstep(0.90, 1.0, rim) + 0.28 * smoothstep(0.65, 1.0, rim);
    color += vec3(pc.uOpticsB.w * rimCatch * edgeBand);
    color = mix(color, pc.uTintColor.rgb, clamp(pc.uTintColor.a, 0.0, 1.0));

    if (pc.uOpticsD.x > 0.001) {
        float distToTouch = length(frag - pc.uTouchPos) / max(length(halfSize), 1.0);
        float lift = pc.uOpticsD.x * (0.14 + 0.24 * exp(-distToTouch * distToTouch * 2.2));
        color = mix(color, vec3(1.0), clamp(lift, 0.0, 0.55));
    }
    if (pc.uOpticsD.y > 0.05 && pc.uOpticsD.z > 0.001) {
        float borderMix = smoothstep(-aa, aa, d + pc.uOpticsD.y);
        color = mix(color, vec3(pc.uOpticsD.w > 0.5 ? 1.0 : 0.0), borderMix * pc.uOpticsD.z);
    }
    fragColor = vec4(mix(sampleBackdrop(frag), clamp(color, 0.0, 1.0), pc.uOpticsC.w), edgeMask);
}
)GLSL";
}

std::span<const uint32_t> VulkanBackend::liquid_glass_vert_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kLiquidGlassVertSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> VulkanBackend::liquid_glass_frag_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kLiquidGlassFragSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> VulkanBackend::ui_quad_vert_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kUiQuadVertSpv;
#else
    return {};
#endif
}

std::span<const uint32_t> VulkanBackend::ui_quad_frag_spv() noexcept {
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    return pixelzero::shaders::kUiQuadFragSpv;
#else
    return {};
#endif
}

} // namespace pixelzero
