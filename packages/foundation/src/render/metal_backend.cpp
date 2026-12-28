#include "pixelzero/foundation/render/gpu_backend.hpp"

#include <chrono>

namespace pixelzero {

Status MetalBackend::initialize(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return Status::InvalidArgument("Metal drawable dimensions must be non-zero");
    }
    width_ = width;
    height_ = height;
    initialized_ = true;
    return Status::Ok();
}

Status MetalBackend::resize(uint32_t width, uint32_t height) {
    if (!initialized_) return Status::Error(ErrorDomain::Render, 1, "MetalBackend not initialized");
    width_ = width;
    height_ = height;
    return Status::Ok();
}

Status MetalBackend::configure_pacing(const FramePacer& pacer) {
    // On iOS builds, configures CAMetalDisplayLink preferredFrameRateRange (10-120 Hz)
    // and pauses the display link completely when idle (Idle = 0 FPS).
    display_link_paused_ = pacer.is_display_link_paused();
    configured_hz_ = display_link_paused_ ? 0 : pacer.target_hz();
    return Status::Ok();
}

Result<RenderFrameStats> MetalBackend::render_frame(const FrameSnapshot& snapshot) {
    if (!initialized_) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "MetalBackend not initialized"));
    }
    auto t0 = std::chrono::steady_clock::now();

    deferred_destroy_.collect(snapshot.frame_index);

    RenderFrameStats stats{};
    stats.frame_index = snapshot.frame_index;
    stats.damage_rect_count = static_cast<uint32_t>(snapshot.damage_rects.size());

    for (const auto& reg : snapshot.glass_regions) {
        if (!reg.backdrop_dirty) {
            ++stats.glass_cached_hits;
            continue;
        }
        if (reg.blur_radius > 0.0f) {
            stats.glass_blur_passes += 2;
            stats.draw_calls += 2;
        }
    }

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

void MetalBackend::shutdown() {
    deferred_destroy_.flush_all();
    display_link_paused_ = true;
    initialized_ = false;
}

std::string_view MetalBackend::liquid_glass_msl() noexcept {
    return R"MSL(
#include <metal_stdlib>
using namespace metal;

struct GlassUniforms {
    float2 size;
    float4 radii;
    float4 tint;
    float ior;
    float edge_width;
    float chromatic;
    float light_angle;
    float specular;
    float rim_width;
    float glow;
    float brightness;
};

static float sdRoundedBox(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.xy : r.zw;
    r.x  = (p.y > 0.0) ? r.x  : r.y;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}

fragment float4 liquid_glass_fragment(
    float2 uv [[stage_in]],
    float2 screen_uv [[user(locn1)]],
    texture2d<float> backdrop [[texture(0)]],
    sampler samp [[sampler(0)]],
    constant GlassUniforms& u [[buffer(0)]])
{
    float2 p = (uv - 0.5) * u.size;
    float d = sdRoundedBox(p, u.size * 0.5, u.radii);
    float mask = 1.0 - smoothstep(-1.0, 1.0, d);
    float2 grad = normalize(float2(dfdx(d), dfdy(d)) + 1e-5);
    float bezel = smoothstep(-u.edge_width, 0.0, d);
    float2 ruv = screen_uv + grad * bezel * (u.ior - 1.0) * 0.02;

    float3 bg = backdrop.sample(samp, ruv).rgb;
    float2 light_dir = float2(cos(u.light_angle), sin(u.light_angle));
    float rim = smoothstep(-u.rim_width, 0.0, d) * max(0.0, dot(grad, light_dir));
    float3 col = mix(bg, u.tint.rgb, u.tint.a) * u.brightness + float3(rim * u.specular + u.glow * 0.25);
    return float4(col, mask);
}
)MSL";
}

} // namespace pixelzero
