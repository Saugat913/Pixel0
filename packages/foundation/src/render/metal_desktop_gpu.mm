#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__APPLE__) && defined(PIXELZERO_DESKTOP_METAL)
#include <TargetConditionals.h>
#if !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)

#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <simd/simd.h>

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/render/renderer.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace pixelzero::platform {

namespace {

static constexpr uint32_t kAtlasSize = pixelzero::render::kGpuAtlasSize;

struct MetalTexEntry {
    id<MTLTexture> tex = nil;
    uint32_t width = 0;
    uint32_t height = 0;
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
};

class MetalDesktopRenderer final : public IRenderer {
public:
    MetalDesktopRenderer() = default;
    ~MetalDesktopRenderer() override { shutdown(); }

    [[nodiscard]] RendererType type() const noexcept override {
        return RendererType::MetalDesktop;
    }

    [[nodiscard]] std::string_view name() const noexcept override {
        return "Metal (Desktop)";
    }

    [[nodiscard]] bool is_ready() const noexcept override { return ready_; }

    Status initialize(const SurfaceHandle& surface) override {
        if (ready_) return Status::Ok();
        const auto* window = static_cast<const DesktopWindow*>(surface.native_handle);
        if (!window) {
            return Status::InvalidArgument("MetalDesktopRenderer requires a DesktopWindow SurfaceHandle");
        }
        uint32_t fb_w = surface.width > 0 ? surface.width : window->framebuffer_width();
        uint32_t fb_h = surface.height > 0 ? surface.height : window->framebuffer_height();
        if (fb_w == 0 || fb_h == 0) return Status::Ok();

        CAMetalLayer* layer = (__bridge CAMetalLayer*)window->native_window().metal_layer;
        if (!layer) return Status::Internal("CAMetalLayer not attached to macOS window");
        id<MTLDevice> dev = layer.device ?: MTLCreateSystemDefaultDevice();
        if (!dev) return Status::Internal("No Metal GPU device available");

        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.contentsScale = std::max(1.0f, surface.dpr > 0.0f ? surface.dpr : window->content_scale_x());
        layer.drawableSize = CGSizeMake(fb_w, fb_h);

        device_ = dev;
        layer_ = layer;
        queue_ = [dev newCommandQueue];
        if (!queue_) return Status::Internal("Failed to create Metal command queue");

        NSError* err = nil;
        id<MTLLibrary> lib = nil;
        // Impeller-style AOT .metallib load (zero runtime MSL compilation cost!)
        std::span<const uint8_t> metallib_bytes = AotShaders::shared_metallib();
        if (!metallib_bytes.empty()) {
            dispatch_data_t libData = dispatch_data_create(
                metallib_bytes.data(), metallib_bytes.size(),
                dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0),
                DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            if (libData) {
                lib = [dev newLibraryWithData:libData error:&err];
            }
        }
        // Fallback to embedded MSL source only when AOT .metallib was not compiled into the binary
        if (!lib) {
            std::string_view msl_sv = AotShaders::shared_metal_msl();
            NSString* msl_src = [[NSString alloc] initWithBytes:msl_sv.data()
                                                         length:msl_sv.size()
                                                       encoding:NSUTF8StringEncoding];
            lib = [dev newLibraryWithSource:msl_src options:nil error:&err];
        }
        if (!lib) {
            return Status::Internal(err ? std::string([[err localizedDescription] UTF8String])
                                        : "Failed to load/compile macOS Metal shaders");
        }

        // Pre-instantiate ALL UI Quad blend-mode pipeline states upfront (SrcOver, Additive, Opaque)
        id<MTLFunction> uiVertFn = [lib newFunctionWithName:@"uiQuadVertex"];
        id<MTLFunction> uiFragFn = [lib newFunctionWithName:@"uiQuadFragment"];
        for (size_t i = 0; i < pixelzero::render::kUiQuadBlendModes.size(); ++i) {
            auto mode = pixelzero::render::kUiQuadBlendModes[i];
            MTLRenderPipelineDescriptor* uiDesc = [[MTLRenderPipelineDescriptor alloc] init];
            uiDesc.vertexFunction = uiVertFn;
            uiDesc.fragmentFunction = uiFragFn;
            uiDesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            if (mode == pixelzero::render::BlendMode::Opaque) {
                uiDesc.colorAttachments[0].blendingEnabled = NO;
            } else if (mode == pixelzero::render::BlendMode::Additive) {
                uiDesc.colorAttachments[0].blendingEnabled = YES;
                uiDesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
                uiDesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
                uiDesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
                uiDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
            } else {
                uiDesc.colorAttachments[0].blendingEnabled = YES;
                uiDesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
                uiDesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                uiDesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
                uiDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            }
            ui_pipes_[i] = [dev newRenderPipelineStateWithDescriptor:uiDesc error:&err];
            if (!ui_pipes_[i]) return Status::Internal("Failed to precompile macOS UI Metal pipeline variant");
        }
        ui_pipe_ = ui_pipes_[0];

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
        if (!atlas_.initialize()) {
            return Status::Internal("Failed to initialize FreeType glyph atlas for desktop Metal");
        }

        fb_w_ = fb_w;
        fb_h_ = fb_h;
        dpr_ = std::max(1.0f, surface.dpr > 0.0f ? surface.dpr : window->content_scale_x());
        ensure_backdrop_tex(fb_w_, fb_h_);

        // Impeller-style 1-frame offscreen Metal warmup pass covering every shader mode & glass effect
        run_offscreen_warmup();

        ready_ = true;
        return Status::Ok();
    }

    Status resize(uint32_t fb_w, uint32_t fb_h, float dpr) override {
        float new_dpr = std::max(1.0f, dpr);
        if (std::abs(new_dpr - dpr_) > 0.01f) {
            dpr_ = new_dpr;
            atlas_.shutdown();
            (void)atlas_.initialize();
            atlas_ever_uploaded_ = false;
        }
        fb_w_ = fb_w;
        fb_h_ = fb_h;
        if (layer_ && fb_w > 0 && fb_h > 0) {
            layer_.contentsScale = dpr_;
            layer_.drawableSize = CGSizeMake(fb_w, fb_h);
            ensure_backdrop_tex(fb_w, fb_h);
        }
        return Status::Ok();
    }

    Status configure_pacing(const FramePacer& pacer) override {
        configured_hz_ = pacer.is_display_link_paused() ? 0 : pacer.target_hz();
        return Status::Ok();
    }

    Result<RenderFrameStats> render_frame(const FrameSnapshot& snap) override {
        if (!ready_ || !layer_ || !ui_pipe_ || fb_w_ == 0 || fb_h_ == 0) {
            return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "Desktop Metal renderer not ready"));
        }
        const auto t0 = std::chrono::steady_clock::now();
        auto t_pre_present = t0;
        uint32_t draw_calls = 0;
        uint32_t stats_glass_passes = 0;

        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer_ nextDrawable];
            if (!drawable) {
                return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 3, "No Metal drawable available"));
            }

            const uint32_t pw = static_cast<uint32_t>(drawable.texture.width);
            const uint32_t ph = static_cast<uint32_t>(drawable.texture.height);
            if (pw == 0 || ph == 0) {
                return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 3, "Zero-sized Metal drawable"));
            }
            ensure_backdrop_tex(pw, ph);

            uploads_this_frame_ = 0;
            pixelzero::render::FrameCompilerCallbacks cbs{};
            cbs.enable_glass_steps = (glass_pipe_ != nil && backdrop_tex_ != nil);
            cbs.snap_glyph_pixels = false;
            cbs.resolve_image = [this](const std::string& path, pixelzero::render::ResolvedTexture& out) -> bool {
                const auto* tex = get_or_upload_image(path);
                if (!tex || !tex->tex) return false;
                out.texture_id = reinterpret_cast<uint64_t>((__bridge void*)tex->tex);
                out.width = tex->width;
                out.height = tex->height;
                out.crop_u0 = tex->crop_u0;
                out.crop_v0 = tex->crop_v0;
                out.crop_u1 = tex->crop_u1;
                out.crop_v1 = tex->crop_v1;
                return true;
            };
            pixelzero::render::compile_frame_snapshot(
                snap, pw, ph, dpr_,
                pixelzero::render::QuadTopology::Triangles6, atlas_, cbs, compiled_);

            if (atlas_.has_dirty_upload()) {
                const auto& pixels = atlas_.pixels();
                const bool full = atlas_.was_full_reset() || !atlas_ever_uploaded_;
                const uint32_t y0 = full ? 0 : std::min(atlas_.dirty_y0(), kAtlasSize);
                const uint32_t y1 = full ? kAtlasSize : std::min(atlas_.dirty_y1(), kAtlasSize);
                if (y1 > y0 && !pixels.empty()) {
                    [atlas_tex_ replaceRegion:MTLRegionMake2D(0, y0, kAtlasSize, y1 - y0)
                                  mipmapLevel:0
                                    withBytes:pixels.data() + static_cast<size_t>(y0) * kAtlasSize
                                  bytesPerRow:kAtlasSize];
                    atlas_ever_uploaded_ = true;
                }
                atlas_.clear_dirty();
            }

            const size_t vbytes = compiled_.vertices.size() * sizeof(pixelzero::render::UiVertex);
            if (vbytes > 0) {
                if (!vbo_ || vbo_.length < vbytes) {
                    size_t allocSz = std::max<size_t>(vbytes * 2, 256 * 1024);
                    vbo_ = [device_ newBufferWithLength:allocSz options:MTLResourceStorageModeShared];
                }
                if (vbo_) std::memcpy(vbo_.contents, compiled_.vertices.data(), vbytes);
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
            uint32_t metal_glass_passes = 0;

            for (size_t si = 0; si < compiled_.steps.size(); ) {
                const auto& st = compiled_.steps[si];
                if (st.kind == pixelzero::render::RenderStep::Kind::Glass && glass_pipe_ && backdrop_tex_) {
                    // Merge consecutive glass steps and skip the backdrop blit when all regions are cached!
                    size_t glass_end = si;
                    bool any_dirty = false;
                    uint32_t ux0 = pw, uy0 = ph, ux1 = 0, uy1 = 0;
                    while (glass_end < compiled_.steps.size() &&
                           compiled_.steps[glass_end].kind == pixelzero::render::RenderStep::Kind::Glass) {
                        const auto& g = compiled_.steps[glass_end];
                        if (g.backdrop_dirty) any_dirty = true;
                        float pad = std::ceil(g.glass.optics_b[0] * 3.0f + g.glass.optics_b[2] +
                                              g.glass.optics_a[1] + 16.0f);
                        uint32_t gx0 = static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(std::floor(g.glass.rect[0] - pad)), 0, static_cast<int32_t>(pw)));
                        uint32_t gy0 = static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(std::floor(g.glass.rect[1] - pad)), 0, static_cast<int32_t>(ph)));
                        uint32_t gx1 = static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(std::ceil(g.glass.rect[2] + pad)), static_cast<int32_t>(gx0), static_cast<int32_t>(pw)));
                        uint32_t gy1 = static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(std::ceil(g.glass.rect[3] + pad)), static_cast<int32_t>(gy0), static_cast<int32_t>(ph)));
                        ux0 = std::min(ux0, gx0);
                        uy0 = std::min(uy0, gy0);
                        ux1 = std::max(ux1, gx1);
                        uy1 = std::max(uy1, gy1);
                        ++glass_end;
                    }

                    uiBound = false;
                    boundTex = nil;
                    boundSc = {UINT32_MAX, UINT32_MAX, 0, 0};

                    if (any_dirty || !backdrop_valid_) {
                        [enc endEncoding];
                        if (ux1 > ux0 && uy1 > uy0) {
                            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                            [blit copyFromTexture:drawable.texture sourceSlice:0 sourceLevel:0
                                     sourceOrigin:MTLOriginMake(ux0, uy0, 0)
                                       sourceSize:MTLSizeMake(ux1 - ux0, uy1 - uy0, 1)
                                        toTexture:backdrop_tex_ destinationSlice:0 destinationLevel:0
                                destinationOrigin:MTLOriginMake(ux0, uy0, 0)];
                            [blit endEncoding];
                        }
                        backdrop_valid_ = true;
                        ++metal_glass_passes;
                        enc = beginPass(false);
                    }

                    [enc setRenderPipelineState:glass_pipe_];
                    [enc setFragmentTexture:backdrop_tex_ atIndex:0];
                    for (size_t gi = si; gi < glass_end; ++gi) {
                        const auto& gs = compiled_.steps[gi];
                        MTLScissorRect gsc{
                            static_cast<NSUInteger>(std::max<int32_t>(0, gs.scissor.x)),
                            static_cast<NSUInteger>(std::max<int32_t>(0, gs.scissor.y)),
                            static_cast<NSUInteger>(std::max<uint32_t>(1, gs.scissor.w)),
                            static_cast<NSUInteger>(std::max<uint32_t>(1, gs.scissor.h))
                        };
                        [enc setScissorRect:gsc];
                        [enc setVertexBytes:&gs.glass length:sizeof(gs.glass) atIndex:0];
                        [enc setFragmentBytes:&gs.glass length:sizeof(gs.glass) atIndex:0];
                        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                        ++draw_calls;
                    }
                    si = glass_end;
                } else if (st.kind == pixelzero::render::RenderStep::Kind::Quads && st.vertex_count > 0 && vbo_) {
                    MTLScissorRect sc{
                        static_cast<NSUInteger>(std::max<int32_t>(0, st.scissor.x)),
                        static_cast<NSUInteger>(std::max<int32_t>(0, st.scissor.y)),
                        static_cast<NSUInteger>(std::max<uint32_t>(1, st.scissor.w)),
                        static_cast<NSUInteger>(std::max<uint32_t>(1, st.scissor.h))
                    };
                    if (!uiBound) {
                        [enc setRenderPipelineState:ui_pipe_];
                        [enc setVertexBuffer:vbo_ offset:0 atIndex:0];
                        [enc setVertexBytes:&vp length:sizeof(vp) atIndex:1];
                        uiBound = true;
                        boundTex = nil;
                        boundSc = {UINT32_MAX, UINT32_MAX, 0, 0};
                    }
                    if (sc.x != boundSc.x || sc.y != boundSc.y || sc.width != boundSc.width || sc.height != boundSc.height) {
                        [enc setScissorRect:sc];
                        boundSc = sc;
                    }
                    id<MTLTexture> tex = (st.texture_id != 0)
                        ? (__bridge id<MTLTexture>)reinterpret_cast<void*>(st.texture_id)
                        : (st.use_atlas ? atlas_tex_ : white_tex_);
                    if (tex != boundTex) {
                        [enc setFragmentTexture:tex atIndex:0];
                        boundTex = tex;
                    }
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:st.first_vertex vertexCount:st.vertex_count];
                    ++draw_calls;
                    ++si;
                } else {
                    ++si;
                }
            }

            [enc endEncoding];
            t_pre_present = std::chrono::steady_clock::now();
            [cb presentDrawable:drawable];
            [cb commit];
            stats_glass_passes = metal_glass_passes;
        }

        const auto t1 = std::chrono::steady_clock::now();
        RenderFrameStats stats{};
        stats.frame_index = snap.frame_index;
        stats.draw_calls = draw_calls;
        stats.vertex_count = static_cast<uint32_t>(compiled_.vertices.size());
        stats.glass_blur_passes = stats_glass_passes;
        stats.glass_cached_hits = compiled_.glass_cached_hits;
        stats.damage_rect_count = compiled_.damage_rect_count;
        stats.damage_culled_commands = compiled_.damage_culled_commands;
        stats.dynamic_texture_count = static_cast<uint32_t>(image_cache_.size());
        stats.raster_ms = std::chrono::duration<double, std::milli>(t_pre_present - t0).count();
        stats.present_ms = std::chrono::duration<double, std::milli>(t1 - t_pre_present).count();
        stats.gpu_submit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return stats;
    }

    void shutdown() override {
        ready_ = false;
        image_cache_.clear();
        atlas_.shutdown();
        atlas_ever_uploaded_ = false;
        compiled_.clear(pixelzero::render::QuadTopology::Triangles6);
        for (int i = 0; i < 3; ++i) {
            if (video_cv_tex_[i]) {
                CFRelease(video_cv_tex_[i]);
                video_cv_tex_[i] = nullptr;
            }
            video_tex_[i] = MetalTexEntry{};
        }
        if (cv_tex_cache_) {
            CFRelease(cv_tex_cache_);
            cv_tex_cache_ = nullptr;
        }
        vbo_ = nil;
        backdrop_tex_ = nil;
        backdrop_valid_ = false;
        atlas_tex_ = nil;
        white_tex_ = nil;
        glass_pipe_ = nil;
        ui_pipe_ = nil;
        for (int i = 0; i < 3; ++i) ui_pipes_[i] = nil;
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
        backdrop_valid_ = false;
    }

    const MetalTexEntry* get_or_upload_image(const std::string& path) {
        if (path.empty()) return nullptr;
        if (path == VideoPlayer::kTextureUri) {
            uint64_t new_seq = 0;
            uint32_t vw = 0, vh = 0;
            std::shared_ptr<void> gpu_pb;
            if (VideoPlayer::instance().peek_gpu_frame_if_newer(video_tex_seq_, new_seq, vw, vh, gpu_pb) && gpu_pb) {
                if (!cv_tex_cache_ && device_) {
                    CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device_, nil, &cv_tex_cache_);
                }
                if (cv_tex_cache_) {
                    CVMetalTextureRef cv_tex = nullptr;
                    CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(
                        kCFAllocatorDefault, cv_tex_cache_,
                        static_cast<CVPixelBufferRef>(gpu_pb.get()), nil,
                        MTLPixelFormatBGRA8Unorm, vw, vh, 0, &cv_tex);
                    if (rc == kCVReturnSuccess && cv_tex) {
                        video_ring_idx_ = (video_ring_idx_ + 1) % 3;
                        if (video_cv_tex_[video_ring_idx_]) {
                            CFRelease(video_cv_tex_[video_ring_idx_]);
                        }
                        video_cv_tex_[video_ring_idx_] = cv_tex;
                        auto& vt = video_tex_[video_ring_idx_];
                        vt.tex = CVMetalTextureGetTexture(cv_tex);
                        vt.width = vw;
                        vt.height = vh;
                        vt.crop_u0 = 0.0f; vt.crop_v0 = 0.0f;
                        vt.crop_u1 = 1.0f; vt.crop_v1 = 1.0f;
                        video_tex_seq_ = new_seq;
                    }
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

    void run_offscreen_warmup() {
        if (!device_ || !queue_ || !ui_pipe_) return;
        @autoreleasepool {
            constexpr uint32_t kW = 64, kH = 64;
            MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                          width:kW height:kH mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModePrivate;
            id<MTLTexture> rt = [device_ newTextureWithDescriptor:td];
            id<MTLTexture> bd = [device_ newTextureWithDescriptor:td];
            if (!rt || !bd) return;

            FrameSnapshot warmup = pixelzero::render::build_shader_warmup_snapshot(kW, kH);
            pixelzero::render::FrameCompilerCallbacks cbs{};
            cbs.enable_glass_steps = (glass_pipe_ != nil);
            pixelzero::render::CompiledFrame wf{};
            pixelzero::render::compile_frame_snapshot(
                warmup, kW, kH, 1.0f, pixelzero::render::QuadTopology::Triangles6, atlas_, cbs, wf);
            if (wf.vertices.empty()) return;

            id<MTLBuffer> wvbo = [device_ newBufferWithBytes:wf.vertices.data()
                                                      length:wf.vertices.size() * sizeof(pixelzero::render::UiVertex)
                                                     options:MTLResourceStorageModeShared];
            if (!wvbo) return;

            id<MTLCommandBuffer> cb = [queue_ commandBuffer];
            MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = rt;
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.04, 0.04, 0.05, 1.0);
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
            simd_float2 vp = simd_make_float2((float)kW, (float)kH);
            for (const auto& st : wf.steps) {
                if (st.kind == pixelzero::render::RenderStep::Kind::Quads && st.vertex_count > 0) {
                    [enc setRenderPipelineState:ui_pipe_];
                    [enc setVertexBuffer:wvbo offset:0 atIndex:0];
                    [enc setVertexBytes:&vp length:sizeof(vp) atIndex:1];
                    [enc setFragmentTexture:(st.use_atlas ? atlas_tex_ : white_tex_) atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:st.first_vertex vertexCount:st.vertex_count];
                } else if (st.kind == pixelzero::render::RenderStep::Kind::Glass && glass_pipe_) {
                    [enc setRenderPipelineState:glass_pipe_];
                    [enc setVertexBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                    [enc setFragmentBytes:&st.glass length:sizeof(st.glass) atIndex:0];
                    [enc setFragmentTexture:bd atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                }
            }
            [enc endEncoding];
            [cb commit];
        }
    }

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLRenderPipelineState> ui_pipes_[3] = {nil, nil, nil};
    id<MTLRenderPipelineState> ui_pipe_ = nil;
    id<MTLRenderPipelineState> glass_pipe_ = nil;
    id<MTLBuffer> vbo_ = nil;
    id<MTLTexture> white_tex_ = nil;
    id<MTLTexture> atlas_tex_ = nil;
    id<MTLTexture> backdrop_tex_ = nil;
    bool backdrop_valid_ = false;
    CAMetalLayer* layer_ = nil;

    pixelzero::render::GpuGlyphAtlas atlas_;
    bool atlas_ever_uploaded_ = false;
    std::unordered_map<std::string, MetalTexEntry> image_cache_;
    MetalTexEntry video_tex_[3]{};
    CVMetalTextureRef video_cv_tex_[3]{nullptr, nullptr, nullptr};
    CVMetalTextureCacheRef cv_tex_cache_{nullptr};
    uint32_t video_ring_idx_ = 0;
    uint64_t video_tex_seq_ = 0;
    pixelzero::render::CompiledFrame compiled_;
    uint32_t uploads_this_frame_ = 0;

    uint32_t fb_w_ = 0;
    uint32_t fb_h_ = 0;
    float dpr_ = 2.0f;
    uint32_t configured_hz_ = 0;
    bool ready_ = false;
};

} // namespace

std::unique_ptr<IRenderer> create_metal_desktop_renderer(DesktopPlatform&) {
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
