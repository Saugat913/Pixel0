#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace pixelzero {

enum class RendererType : uint8_t {
    VulkanDesktop = 0,
    VulkanAndroid,
    MetalDesktop,
    MetalIOS,
    SoftwareHeadless
};

struct SurfaceHandle {
    void* native_handle = nullptr; // DesktopWindow*, ANativeWindow*, CAMetalLayer*, etc.
    uint32_t width = 0;            // Physical framebuffer width in pixels
    uint32_t height = 0;           // Physical framebuffer height in pixels
    float dpr = 1.0f;              // Device pixel ratio (physical / logical)
};

struct RenderFrameStats {
    uint64_t frame_index = 0;
    uint32_t draw_calls = 0;
    uint32_t vertex_count = 0;
    uint32_t glass_blur_passes = 0;
    uint32_t glass_cached_hits = 0;
    uint32_t damage_rect_count = 0;
    uint32_t damage_culled_commands = 0;
    uint32_t dynamic_texture_count = 0;
    double gpu_submit_ms = 0.0;
    double raster_ms = 0.0;
    double present_ms = 0.0;
};

// Unified renderer contract implemented by all Pixel0 backends
// (Desktop Vulkan, Android Vulkan, Desktop Metal, iOS Metal, and Headless/Software).
class IRenderer {
public:
    virtual ~IRenderer() = default;

    [[nodiscard]] virtual RendererType type() const noexcept = 0;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual bool is_ready() const noexcept = 0;

    virtual Status initialize(const SurfaceHandle& surface) = 0;
    virtual Status resize(uint32_t width, uint32_t height, float dpr = 1.0f) = 0;
    virtual Status configure_pacing(const FramePacer& pacer) = 0;
    virtual Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) = 0;
    virtual void shutdown() = 0;
};

// Shared AOT SPIR-V bytecode, precompiled .metallib, and fallback MSL shader sources.
struct AotShaders {
    [[nodiscard]] static std::span<const uint32_t> ui_quad_vert_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> ui_quad_frag_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> liquid_glass_vert_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> liquid_glass_frag_spv() noexcept;
    [[nodiscard]] static std::span<const uint8_t> shared_metallib() noexcept;
    [[nodiscard]] static std::string_view shared_metal_msl() noexcept;
};

} // namespace pixelzero
