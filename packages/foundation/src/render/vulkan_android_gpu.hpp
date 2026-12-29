#pragma once

#if defined(__ANDROID__)

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include <android/native_window.h>
#include <cstdint>
#include <memory>

namespace pixelzero::render {

// Hardware Vulkan 1.1 GPU Renderer for Android (native physical resolution, AOT SPIR-V shaders,
// live vkCmdCopyImage Liquid Glass backdrop refraction/frost/diffusion, R8 Google Sans atlas).
class VulkanAndroidGpu {
public:
    VulkanAndroidGpu();
    ~VulkanAndroidGpu();

    VulkanAndroidGpu(const VulkanAndroidGpu&) = delete;
    VulkanAndroidGpu& operator=(const VulkanAndroidGpu&) = delete;

    bool initialize_for_window(ANativeWindow* window, uint32_t phys_w, uint32_t phys_h, float dpr);
    void resize(uint32_t phys_w, uint32_t phys_h, float dpr);
    bool render_snapshot(const FrameSnapshot& snapshot);
    void destroy_surface();

    [[nodiscard]] bool is_ready() const noexcept;
    [[nodiscard]] bool supports_ahb_video() const noexcept;
    [[nodiscard]] uint32_t last_glass_passes() const noexcept;
    [[nodiscard]] uint32_t dynamic_texture_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pixelzero::render

#endif // __ANDROID__
