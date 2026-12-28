#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace pixelzero {

enum class GpuBackendType : uint8_t {
    VulkanAndroid = 0,
    MetalIOS,
    SoftwareHeadless
};

struct RenderFrameStats {
    uint64_t frame_index = 0;
    uint32_t draw_calls = 0;
    uint32_t glass_blur_passes = 0;
    uint32_t glass_cached_hits = 0;
    uint32_t damage_rect_count = 0;
    double gpu_submit_ms = 0.0;
};

class GpuBackend {
public:
    virtual ~GpuBackend() = default;
    virtual GpuBackendType type() const noexcept = 0;
    virtual std::string_view name() const noexcept = 0;

    virtual Status initialize(uint32_t width, uint32_t height) = 0;
    virtual Status resize(uint32_t width, uint32_t height) = 0;
    virtual Status configure_pacing(const FramePacer& pacer) = 0;
    virtual Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) = 0;
    virtual void shutdown() = 0;
};

// Android Vulkan Backend (ANativeWindow_setFrameRate + VK_EXT_present_timing + Dual-Kawase + SDF Glass)
class VulkanBackend final : public GpuBackend {
public:
    GpuBackendType type() const noexcept override { return GpuBackendType::VulkanAndroid; }
    std::string_view name() const noexcept override { return "Vulkan (Android)"; }

    Status initialize(uint32_t width, uint32_t height) override;
    Status resize(uint32_t width, uint32_t height) override;
    Status configure_pacing(const FramePacer& pacer) override;
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) override;
    void shutdown() override;

    [[nodiscard]] bool swapchain_valid() const noexcept { return swapchain_valid_; }
    [[nodiscard]] uint32_t configured_hz() const noexcept { return configured_hz_; }
    [[nodiscard]] static std::string_view sdf_quad_glsl() noexcept;
    [[nodiscard]] static std::string_view dual_kawase_blur_glsl() noexcept;
    [[nodiscard]] static std::string_view liquid_glass_glsl() noexcept;
    [[nodiscard]] static std::span<const uint32_t> liquid_glass_vert_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> liquid_glass_frag_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> ui_quad_vert_spv() noexcept;
    [[nodiscard]] static std::span<const uint32_t> ui_quad_frag_spv() noexcept;

private:
    bool initialized_ = false;
    bool swapchain_valid_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t configured_hz_ = 0;
    DeferredDestructionQueue deferred_destroy_;
};

// iOS Metal Backend (CAMetalDisplayLink preferredFrameRateRange + Dual-Kawase + SDF Glass)
class MetalBackend final : public GpuBackend {
public:
    GpuBackendType type() const noexcept override { return GpuBackendType::MetalIOS; }
    std::string_view name() const noexcept override { return "Metal (iOS)"; }

    Status initialize(uint32_t width, uint32_t height) override;
    Status resize(uint32_t width, uint32_t height) override;
    Status configure_pacing(const FramePacer& pacer) override;
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) override;
    void shutdown() override;

    [[nodiscard]] bool display_link_paused() const noexcept { return display_link_paused_; }
    [[nodiscard]] uint32_t configured_hz() const noexcept { return configured_hz_; }
    [[nodiscard]] static std::string_view liquid_glass_msl() noexcept;

private:
    bool initialized_ = false;
    bool display_link_paused_ = true;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t configured_hz_ = 0;
    DeferredDestructionQueue deferred_destroy_;
};

} // namespace pixelzero
