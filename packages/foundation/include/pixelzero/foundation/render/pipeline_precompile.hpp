#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"

#include <array>
#include <cstdint>

namespace pixelzero::render {

enum class BlendMode : uint8_t {
    SrcOver = 0, // Standard alpha-blended UI (RoundedRect, GlyphRun, VectorIcon, ImageQuad)
    Additive,    // Glow / highlight accents
    Opaque       // Fast non-blended opaque fills
};

enum class ShaderPipelineKind : uint8_t {
    UiQuad = 0,  // SDF RoundedRect, ImageQuad, GlyphR8, VectorIcon, CircularArc
    LiquidGlass  // Backdrop refraction + frost + specular rim
};

struct PipelineVariantKey {
    ShaderPipelineKind kind = ShaderPipelineKind::UiQuad;
    BlendMode blend = BlendMode::SrcOver;

    [[nodiscard]] constexpr bool operator==(const PipelineVariantKey& o) const noexcept {
        return kind == o.kind && blend == o.blend;
    }
};

// Complete finite set of Pixel0 GPU pipeline state combinations precompiled at init (zero runtime PSO stalls).
inline constexpr std::array<PipelineVariantKey, 4> kAllPipelineVariants = {{
    {ShaderPipelineKind::UiQuad, BlendMode::SrcOver},
    {ShaderPipelineKind::UiQuad, BlendMode::Additive},
    {ShaderPipelineKind::UiQuad, BlendMode::Opaque},
    {ShaderPipelineKind::LiquidGlass, BlendMode::SrcOver},
}};

inline constexpr std::array<BlendMode, 3> kUiQuadBlendModes = {{
    BlendMode::SrcOver,
    BlendMode::Additive,
    BlendMode::Opaque,
}};

struct PipelineWarmupStats {
    uint32_t variants_precompiled = 0;
    uint32_t warmup_draw_calls = 0;
    uint32_t warmup_vertices = 0;
    double precompile_ms = 0.0;
    double warmup_ms = 0.0;
    bool used_aot_shaders = false;
    bool warmup_executed = false;
};

// Builds a canonical offscreen warmup FrameSnapshot exercising every shader mode & effect
// (SDF RoundedRect + angled gradient, GlyphR8 text, Lucide VectorIcon, CircularArc, LiquidGlassPanel)
// so GPU drivers & atlas/VBO state are fully hot before the first visible frame.
[[nodiscard]] FrameSnapshot build_shader_warmup_snapshot(uint32_t width = 64, uint32_t height = 64);

} // namespace pixelzero::render
