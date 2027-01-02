#pragma once

#if defined(__ANDROID__)

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/renderer.hpp"
#include <android/native_window.h>
#include <cstdint>
#include <memory>

namespace pixelzero::render {

// Hardware Vulkan 1.1 GPU Renderer for Android implementing the unified IRenderer contract
// (native physical resolution, AOT SPIR-V shaders, live vkCmdCopyImage Liquid Glass backdrop
// refraction/frost/diffusion, shared GpuGlyphAtlas & FrameCommandCompiler).
class VulkanAndroidGpu final : public IRenderer {
public:
    VulkanAndroidGpu();
    ~VulkanAndroidGpu() override;

    VulkanAndroidGpu(const VulkanAndroidGpu&) = delete;
    VulkanAndroidGpu& operator=(const VulkanAndroidGpu&) = delete;

    // Unified IRenderer contract
    [[nodiscard]] RendererType type() const noexcept override { return RendererType::VulkanAndroid; }
    [[nodiscard]] std::string_view name() const noexcept override { return "Vulkan (Android)"; }
    [[nodiscard]] bool is_ready() const noexcept override;

    Status initialize(const SurfaceHandle& surface) override;
    Status resize(uint32_t width, uint32_t height, float dpr = 1.0f) override;
    Status configure_pacing(const FramePacer& pacer) override;
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) override;
    void shutdown() override;

    // Android-specific capability & telemetry accessors
    [[nodiscard]] bool supports_ahb_video() const noexcept;
    [[nodiscard]] uint32_t last_glass_passes() const noexcept;
    [[nodiscard]] uint32_t dynamic_texture_count() const noexcept;

private:
    bool initialize_for_window(ANativeWindow* window, uint32_t phys_w, uint32_t phys_h, float dpr);
    void destroy_surface();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pixelzero::render

#endif // __ANDROID__
