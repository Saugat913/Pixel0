#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__APPLE__) && defined(PIXELZERO_DESKTOP_METAL)
#include <TargetConditionals.h>
#if !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pixelzero::platform {

namespace {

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
        if (!layer) {
            return Status::Internal("CAMetalLayer not attached to macOS window");
        }
        id<MTLDevice> dev = layer.device ?: MTLCreateSystemDefaultDevice();
        if (!dev) {
            return Status::Internal("No Metal GPU device available");
        }
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.contentsScale = std::max(1.0f, window.content_scale_x());
        layer.drawableSize = CGSizeMake(fb_w, fb_h);

        device_ = dev;
        layer_ = layer;
        queue_ = [dev newCommandQueue];
        fb_w_ = fb_w;
        fb_h_ = fb_h;
        dpr_ = std::max(1.0f, window.content_scale_x());
        ready_ = (queue_ != nil);
        return ready_ ? Status::Ok() : Status::Internal("Failed to create Metal command queue");
    }

    void resize(uint32_t fb_w, uint32_t fb_h, float dpr) override {
        dpr_ = std::max(1.0f, dpr);
        fb_w_ = fb_w;
        fb_h_ = fb_h;
        if (layer_ && fb_w > 0 && fb_h > 0) {
            layer_.contentsScale = dpr_;
            layer_.drawableSize = CGSizeMake(fb_w, fb_h);
        }
    }

    bool render_snapshot(const FrameSnapshot& snapshot) override {
        (void)snapshot;
        if (!ready_ || !layer_ || fb_w_ == 0 || fb_h_ == 0) return false;
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer_ nextDrawable];
            if (!drawable) return false;
            MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = drawable.texture;
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.043, 0.043, 0.051, 1.0);

            id<MTLCommandBuffer> cb = [queue_ commandBuffer];
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
            [enc endEncoding];
            [cb presentDrawable:drawable];
            [cb commit];
        }
        return true;
    }

    void shutdown() override {
        ready_ = false;
        queue_ = nil;
        layer_ = nil;
        device_ = nil;
        fb_w_ = 0;
        fb_h_ = 0;
    }

private:
    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    CAMetalLayer* layer_ = nil;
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
