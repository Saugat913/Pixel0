#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(PIXELZERO_DESKTOP_VULKAN)

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/renderer.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pixelzero::platform {

namespace {

constexpr uint32_t kMaxFrames = 3;
constexpr uint32_t kAtlasSize = pixelzero::render::kGpuAtlasSize;

struct DeskUiPush {
    float viewport[2];
};

class VulkanDesktopRenderer final : public IRenderer {
public:
    explicit VulkanDesktopRenderer(DesktopPlatform& platform) : platform_(platform) {}
    ~VulkanDesktopRenderer() override { shutdown(); }

    [[nodiscard]] RendererType type() const noexcept override {
        return RendererType::VulkanDesktop;
    }

    [[nodiscard]] std::string_view name() const noexcept override {
        return "Vulkan (Desktop)";
    }

    [[nodiscard]] bool is_ready() const noexcept override { return ready_; }

    Status initialize(const SurfaceHandle& surface) override {
        if (ready_) return Status::Ok();
        const auto* window = static_cast<const DesktopWindow*>(surface.native_handle);
        if (!window) {
            return Status::InvalidArgument("VulkanDesktopRenderer requires a DesktopWindow SurfaceHandle");
        }
        uint32_t w = surface.width > 0 ? surface.width : window->framebuffer_width();
        uint32_t h = surface.height > 0 ? surface.height : window->framebuffer_height();
        if (w == 0 || h == 0) {
            return Status::Ok(); // Defer until non-zero framebuffer
        }
        dpr_ = std::max(0.5f, surface.dpr > 0.0f ? surface.dpr : window->content_scale_x());
        window_ = window;

        if (!atlas_.initialize()) {
            return Status::Internal("Failed to initialize FreeType for desktop Vulkan");
        }
        if (!create_instance()) {
            shutdown();
            return Status::Internal("Failed to create Vulkan instance");
        }
        auto surf_st = platform_.create_vulkan_surface(*window, instance_, &surface_);
        if (!surf_st.ok() || surface_ == VK_NULL_HANDLE) {
            shutdown();
            return surf_st.ok() ? Status::Internal("Vulkan surface creation failed") : surf_st;
        }
        if (!pick_device_and_create() || !create_swapchain_and_pass(w, h) ||
            !create_descriptor_and_pipeline() || !create_sync_and_commands() || !create_atlas_and_white_tex()) {
            shutdown();
            return Status::Internal("Failed to initialize desktop Vulkan renderer pipeline");
        }
        // Impeller-style shader/atlas warmup pass before first visible frame
        {
            FrameSnapshot warmup = pixelzero::render::build_shader_warmup_snapshot(64, 64);
            pixelzero::render::FrameCompilerCallbacks cbs{};
            cbs.enable_glass_steps = false;
            pixelzero::render::CompiledFrame wframe{};
            pixelzero::render::compile_frame_snapshot(
                warmup, 64, 64, 1.0f, pixelzero::render::QuadTopology::Triangles6, atlas_, cbs, wframe);
        }
        ready_ = true;
        return Status::Ok();
    }

    Status resize(uint32_t fb_w, uint32_t fb_h, float dpr) override {
        float new_dpr = std::max(0.5f, dpr);
        if (std::abs(new_dpr - dpr_) > 0.01f) {
            dpr_ = new_dpr;
            // Re-rasterize glyph atlas at new OS DPI scale cleanly
            atlas_.shutdown();
            (void)atlas_.initialize();
        }
        if (fb_w == 0 || fb_h == 0 || !ready_) return Status::Ok();
        if (fb_w == extent_.width && fb_h == extent_.height) return Status::Ok();
        vkDeviceWaitIdle(device_);
        destroy_swapchain_resources();
        if (!create_swapchain_and_pass(fb_w, fb_h)) {
            return Status::Internal("Failed to recreate desktop Vulkan swapchain");
        }
        return Status::Ok();
    }

    Status configure_pacing(const FramePacer& pacer) override {
        configured_hz_ = pacer.is_display_link_paused() ? 0 : pacer.target_hz();
        return Status::Ok();
    }

    Result<RenderFrameStats> render_frame(const FrameSnapshot& snap) override {
        if (!ready_ || extent_.width == 0 || extent_.height == 0) {
            return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "Desktop Vulkan renderer not ready"));
        }
        const auto t0 = std::chrono::steady_clock::now();

        uint32_t fi = cur_frame_;
        VkResult wr = vkWaitForFences(device_, 1, &in_flight_[fi], VK_TRUE, 200'000'000ULL);
        if (wr != VK_SUCCESS) {
            std::fprintf(stderr, "[pixelzero vulkan] vkWaitForFences failed: %d\n", static_cast<int>(wr));
            return Err<RenderFrameStats>(Status::Internal("vkWaitForFences failed"));
        }

        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000ULL, img_avail_[fi], VK_NULL_HANDLE, &img_idx);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            if (window_ && window_->framebuffer_width() > 0 && window_->framebuffer_height() > 0) {
                (void)resize(window_->framebuffer_width(), window_->framebuffer_height(), dpr_);
            }
            return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 3, "Vulkan swapchain out of date"));
        }
        if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
            std::fprintf(stderr, "[pixelzero vulkan] vkAcquireNextImageKHR failed: %d\n", static_cast<int>(acq));
            return Err<RenderFrameStats>(Status::Internal("vkAcquireNextImageKHR failed"));
        }

        vkResetCommandBuffer(cmd_bufs_[fi], 0);

        // Compile vertex geometry & batched draw steps via shared vulkan_common compiler
        pixelzero::render::FrameCompilerCallbacks cbs{};
        cbs.enable_glass_steps = false;
        cbs.snap_glyph_pixels = true;
        cbs.resolve_image = [this](const std::string& path, pixelzero::render::ResolvedTexture& out) -> bool {
            const auto* tex = get_or_upload_image(path);
            if (!tex || tex->desc == VK_NULL_HANDLE) return false;
            out.texture_id = reinterpret_cast<uint64_t>(tex->desc);
            out.width = tex->w;
            out.height = tex->h;
            out.crop_u0 = tex->crop_u0;
            out.crop_v0 = tex->crop_v0;
            out.crop_u1 = tex->crop_u1;
            out.crop_v1 = tex->crop_v1;
            return true;
        };
        pixelzero::render::compile_frame_snapshot(
            snap, extent_.width, extent_.height, dpr_,
            pixelzero::render::QuadTopology::Triangles6, atlas_, cbs, compiled_);

        if (!ensure_vbo_capacity(fi, std::max<size_t>(1, compiled_.vertices.size()) * sizeof(pixelzero::render::UiVertex))) {
            return Err<RenderFrameStats>(Status::Internal("Failed to allocate desktop Vulkan VBO"));
        }
        if (!compiled_.vertices.empty()) {
            std::memcpy(vbo_mapped_[fi], compiled_.vertices.data(),
                        compiled_.vertices.size() * sizeof(pixelzero::render::UiVertex));
        }

        VkCommandBuffer cb = cmd_bufs_[fi];
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &bi);

        if (atlas_.has_dirty_upload()) {
            upload_atlas_inline(cb);
            atlas_.clear_dirty();
        }
        if (pending_video_upload_.valid) {
            VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b1.image = pending_video_upload_.img;
            b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b1);
            VkBufferImageCopy reg{};
            reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            reg.imageExtent = {pending_video_upload_.w, pending_video_upload_.h, 1};
            vkCmdCopyBufferToImage(cb, pending_video_upload_.staging, pending_video_upload_.img,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
            VkImageMemoryBarrier b2{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b2.image = pending_video_upload_.img;
            b2.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b2);
            pending_video_upload_.valid = false;
        }

        VkClearValue clear{};
        clear.color = {{0.043f, 0.043f, 0.051f, 1.0f}};
        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rpbi.renderPass = render_pass_;
        rpbi.framebuffer = framebuffers_[img_idx];
        rpbi.renderArea = {{0, 0}, extent_};
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clear;
        vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        uint32_t draw_calls = 0;
        if (ui_pipeline_ != VK_NULL_HANDLE && !compiled_.steps.empty()) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ui_pipeline_);
            VkViewport vp{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f, 1.0f};
            vkCmdSetViewport(cb, 0, 1, &vp);
            DeskUiPush pc{{static_cast<float>(extent_.width), static_cast<float>(extent_.height)}};
            vkCmdPushConstants(cb, ui_pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cb, 0, 1, &vbos_[fi], &off);

            for (const auto& st : compiled_.steps) {
                if (st.kind != pixelzero::render::RenderStep::Kind::Quads) continue;
                if (st.scissor.w == 0 || st.scissor.h == 0) continue;
                VkRect2D sc{{st.scissor.x, st.scissor.y}, {st.scissor.w, st.scissor.h}};
                vkCmdSetScissor(cb, 0, 1, &sc);
                VkDescriptorSet ds = (st.texture_id != 0)
                    ? reinterpret_cast<VkDescriptorSet>(st.texture_id)
                    : (st.use_atlas ? atlas_desc_ : white_desc_);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ui_pipe_layout_, 0, 1, &ds, 0, nullptr);
                vkCmdDraw(cb, st.vertex_count, 1, st.first_vertex, 0);
                ++draw_calls;
            }
        }

        vkCmdEndRenderPass(cb);
        vkEndCommandBuffer(cb);

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &img_avail_[fi];
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &render_done_[fi];
        vkResetFences(device_, 1, &in_flight_[fi]);
        VkResult sub = vkQueueSubmit(queue_, 1, &si, in_flight_[fi]);
        if (sub != VK_SUCCESS) {
            std::fprintf(stderr, "[pixelzero vulkan] vkQueueSubmit failed: %d\n", static_cast<int>(sub));
            return Err<RenderFrameStats>(Status::Internal("vkQueueSubmit failed"));
        }

        const auto t_pre_present = std::chrono::steady_clock::now();
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &render_done_[fi];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &img_idx;
        VkResult pr = vkQueuePresentKHR(queue_, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
            if (window_ && window_->framebuffer_width() > 0 && window_->framebuffer_height() > 0) {
                (void)resize(window_->framebuffer_width(), window_->framebuffer_height(), dpr_);
            }
        } else if (pr != VK_SUCCESS) {
            std::fprintf(stderr, "[pixelzero vulkan] vkQueuePresentKHR failed: %d\n", static_cast<int>(pr));
        }

        cur_frame_ = (cur_frame_ + 1) % kMaxFrames;

        const auto t1 = std::chrono::steady_clock::now();
        RenderFrameStats stats{};
        stats.frame_index = snap.frame_index;
        stats.draw_calls = draw_calls;
        stats.vertex_count = static_cast<uint32_t>(compiled_.vertices.size());
        stats.glass_blur_passes = compiled_.glass_passes;
        stats.glass_cached_hits = compiled_.glass_cached_hits;
        stats.damage_rect_count = compiled_.damage_rect_count;
        stats.damage_culled_commands = compiled_.damage_culled_commands;
        stats.dynamic_texture_count = static_cast<uint32_t>(img_cache_.size());
        stats.raster_ms = std::chrono::duration<double, std::milli>(t_pre_present - t0).count();
        stats.present_ms = std::chrono::duration<double, std::milli>(t1 - t_pre_present).count();
        stats.gpu_submit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return stats;
    }

    void shutdown() override {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device_);
        }
        ready_ = false;
        destroy_swapchain_resources();

        if (device_ != VK_NULL_HANDLE) {
            for (auto& [k, t] : img_cache_) {
                if (t.view) vkDestroyImageView(device_, t.view, nullptr);
                if (t.img) vkDestroyImage(device_, t.img, nullptr);
                if (t.mem) vkFreeMemory(device_, t.mem, nullptr);
            }
            img_cache_.clear();
            for (uint32_t i = 0; i < kMaxFrames; ++i) {
                if (video_staging_mapped_[i]) {
                    vkUnmapMemory(device_, video_staging_mem_[i]);
                    video_staging_mapped_[i] = nullptr;
                }
                if (video_staging_[i]) vkDestroyBuffer(device_, video_staging_[i], nullptr);
                if (video_staging_mem_[i]) vkFreeMemory(device_, video_staging_mem_[i], nullptr);
                if (video_tex_[i].view) vkDestroyImageView(device_, video_tex_[i].view, nullptr);
                if (video_tex_[i].img) vkDestroyImage(device_, video_tex_[i].img, nullptr);
                if (video_tex_[i].mem) vkFreeMemory(device_, video_tex_[i].mem, nullptr);
                video_staging_[i] = VK_NULL_HANDLE;
                video_staging_mem_[i] = VK_NULL_HANDLE;
                video_staging_cap_[i] = 0;
                video_tex_[i] = DeskTexEntry{};
                if (vbos_[i]) vkDestroyBuffer(device_, vbos_[i], nullptr);
                if (vbo_mems_[i]) vkFreeMemory(device_, vbo_mems_[i], nullptr);
                if (in_flight_[i]) vkDestroyFence(device_, in_flight_[i], nullptr);
                if (img_avail_[i]) vkDestroySemaphore(device_, img_avail_[i], nullptr);
                if (render_done_[i]) vkDestroySemaphore(device_, render_done_[i], nullptr);
                vbos_[i] = VK_NULL_HANDLE;
                vbo_mems_[i] = VK_NULL_HANDLE;
                vbo_mapped_[i] = nullptr;
                vbo_caps_[i] = 0;
                in_flight_[i] = VK_NULL_HANDLE;
                img_avail_[i] = VK_NULL_HANDLE;
                render_done_[i] = VK_NULL_HANDLE;
            }
            if (atlas_staging_) vkDestroyBuffer(device_, atlas_staging_, nullptr);
            if (atlas_staging_mem_) vkFreeMemory(device_, atlas_staging_mem_, nullptr);
            if (atlas_view_) vkDestroyImageView(device_, atlas_view_, nullptr);
            if (atlas_img_) vkDestroyImage(device_, atlas_img_, nullptr);
            if (atlas_mem_) vkFreeMemory(device_, atlas_mem_, nullptr);
            if (white_view_) vkDestroyImageView(device_, white_view_, nullptr);
            if (white_img_) vkDestroyImage(device_, white_img_, nullptr);
            if (white_mem_) vkFreeMemory(device_, white_mem_, nullptr);
            if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
            for (auto& p : ui_pipelines_) {
                if (p) { vkDestroyPipeline(device_, p, nullptr); p = VK_NULL_HANDLE; }
            }
            ui_pipeline_ = VK_NULL_HANDLE;
            if (pipeline_cache_) { vkDestroyPipelineCache(device_, pipeline_cache_, nullptr); pipeline_cache_ = VK_NULL_HANDLE; }
            if (ui_pipe_layout_) vkDestroyPipelineLayout(device_, ui_pipe_layout_, nullptr);
            if (desc_pool_) vkDestroyDescriptorPool(device_, desc_pool_, nullptr);
            if (desc_layout_) vkDestroyDescriptorSetLayout(device_, desc_layout_, nullptr);
            if (cmd_pool_) vkDestroyCommandPool(device_, cmd_pool_, nullptr);
            vkDestroyDevice(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (instance_ != VK_NULL_HANDLE) {
            vkDestroyInstance(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        }
        atlas_.shutdown();
        compiled_.clear(pixelzero::render::QuadTopology::Triangles6);
        window_ = nullptr;
    }

private:
    struct DeskTexEntry {
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet desc = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        float crop_u0 = 0, crop_v0 = 0, crop_u1 = 1, crop_v1 = 1;
    };

    uint32_t find_mem_type(uint32_t bits, VkMemoryPropertyFlags props) const {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(phys_dev_, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
        }
        return 0;
    }

    bool create_instance() {
        auto req_exts = platform_.required_vulkan_instance_extensions();
        std::vector<const char*> ext_ptrs;
        ext_ptrs.reserve(req_exts.size());
        for (const auto& e : req_exts) ext_ptrs.push_back(e.c_str());

        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        ai.pApplicationName = "Pixel0Desktop";
        ai.apiVersion = VK_API_VERSION_1_1;

        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &ai;
        ci.enabledExtensionCount = static_cast<uint32_t>(ext_ptrs.size());
        ci.ppEnabledExtensionNames = ext_ptrs.data();
        return vkCreateInstance(&ci, nullptr, &instance_) == VK_SUCCESS;
    }

    bool pick_device_and_create() {
        uint32_t cnt = 0;
        vkEnumeratePhysicalDevices(instance_, &cnt, nullptr);
        if (cnt == 0) return false;
        std::vector<VkPhysicalDevice> devs(cnt);
        vkEnumeratePhysicalDevices(instance_, &cnt, devs.data());

        for (auto pd : devs) {
            uint32_t qcnt = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcnt, nullptr);
            std::vector<VkQueueFamilyProperties> qps(qcnt);
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcnt, qps.data());
            for (uint32_t i = 0; i < qcnt; ++i) {
                VkBool32 pres = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface_, &pres);
                if ((qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && pres) {
                    phys_dev_ = pd;
                    q_family_ = i;
                    break;
                }
            }
            if (phys_dev_ != VK_NULL_HANDLE) break;
        }
        if (phys_dev_ == VK_NULL_HANDLE) return false;

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = q_family_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = dev_exts;
        if (vkCreateDevice(phys_dev_, &dci, nullptr, &device_) != VK_SUCCESS) return false;
        vkGetDeviceQueue(device_, q_family_, 0, &queue_);
        return true;
    }

    void destroy_swapchain_resources() {
        if (device_ == VK_NULL_HANDLE) return;
        for (auto fb : framebuffers_) if (fb) vkDestroyFramebuffer(device_, fb, nullptr);
        framebuffers_.clear();
        for (auto iv : swap_views_) if (iv) vkDestroyImageView(device_, iv, nullptr);
        swap_views_.clear();
        if (render_pass_) { vkDestroyRenderPass(device_, render_pass_, nullptr); render_pass_ = VK_NULL_HANDLE; }
        if (swapchain_) { vkDestroySwapchainKHR(device_, swapchain_, nullptr); swapchain_ = VK_NULL_HANDLE; }
    }

    bool create_swapchain_and_pass(uint32_t w, uint32_t h) {
        VkSurfaceCapabilitiesKHR sc{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_dev_, surface_, &sc);
        extent_.width = std::clamp(w, sc.minImageExtent.width, sc.maxImageExtent.width);
        extent_.height = std::clamp(h, sc.minImageExtent.height, sc.maxImageExtent.height);
        if (extent_.width == 0 || extent_.height == 0) return false;

        uint32_t fcnt = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fcnt, nullptr);
        std::vector<VkSurfaceFormatKHR> fmts(fcnt);
        vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fcnt, fmts.data());
        VkSurfaceFormatKHR chosen = fmts[0];
        for (const auto& f : fmts) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
                chosen = f;
                break;
            }
        }
        swap_format_ = chosen.format;

        // Always use strict VSync (FIFO) on desktop so apps lock smoothly to display refresh (60/120/144 Hz)
        // instead of burning GPU at uncapped 1000+ FPS!
        VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;

        uint32_t img_count = std::max(sc.minImageCount, 3u);
        if (sc.maxImageCount > 0 && img_count > sc.maxImageCount) img_count = sc.maxImageCount;

        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface_;
        sci.minImageCount = img_count;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = extent_;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = sc.currentTransform;
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sci.presentMode = pm;
        sci.clipped = VK_TRUE;
        if (vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_) != VK_SUCCESS) return false;

        uint32_t actual = 0;
        vkGetSwapchainImagesKHR(device_, swapchain_, &actual, nullptr);
        swap_imgs_.resize(actual);
        vkGetSwapchainImagesKHR(device_, swapchain_, &actual, swap_imgs_.data());

        VkAttachmentDescription att{};
        att.format = swap_format_;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;

        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        if (vkCreateRenderPass(device_, &rpci, nullptr, &render_pass_) != VK_SUCCESS) return false;

        swap_views_.resize(actual);
        framebuffers_.resize(actual);
        for (uint32_t i = 0; i < actual; ++i) {
            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = swap_imgs_[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = swap_format_;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (vkCreateImageView(device_, &ivci, nullptr, &swap_views_[i]) != VK_SUCCESS) return false;

            VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbci.renderPass = render_pass_;
            fbci.attachmentCount = 1;
            fbci.pAttachments = &swap_views_[i];
            fbci.width = extent_.width;
            fbci.height = extent_.height;
            fbci.layers = 1;
            if (vkCreateFramebuffer(device_, &fbci, nullptr, &framebuffers_[i]) != VK_SUCCESS) return false;
        }
        return true;
    }

    bool create_descriptor_and_pipeline() {
        VkDescriptorSetLayoutBinding b{};
        b.binding = 0;
        b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dsl.bindingCount = 1;
        dsl.pBindings = &b;
        if (vkCreateDescriptorSetLayout(device_, &dsl, nullptr, &desc_layout_) != VK_SUCCESS) return false;

        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 320};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 320;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &ps;
        if (vkCreateDescriptorPool(device_, &dpci, nullptr, &desc_pool_) != VK_SUCCESS) return false;

        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(DeskUiPush)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &desc_layout_;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(device_, &plci, nullptr, &ui_pipe_layout_) != VK_SUCCESS) return false;

        auto vert_spv = AotShaders::ui_quad_vert_spv();
        auto frag_spv = AotShaders::ui_quad_frag_spv();
        if (vert_spv.empty() || frag_spv.empty()) return false;
        auto make_mod = [&](std::span<const uint32_t> words) -> VkShaderModule {
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = words.size() * sizeof(uint32_t);
            ci.pCode = words.data();
            VkShaderModule m = VK_NULL_HANDLE;
            vkCreateShaderModule(device_, &ci, nullptr, &m);
            return m;
        };
        VkShaderModule vm = make_mod(vert_spv);
        VkShaderModule fm = make_mod(frag_spv);
        if (!vm || !fm) return false;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", nullptr};

        using UiVert = pixelzero::render::UiVertex;
        VkVertexInputBindingDescription vbd{0, sizeof(UiVert), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[7] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVert, pos)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVert, local_pos)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVert, half_size)},
            {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVert, uv)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVert, color)},
            {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVert, border_col)},
            {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVert, params)},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vbd;
        vi.vertexAttributeDescriptionCount = 7; vi.pVertexAttributeDescriptions = attrs;

        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1; vps.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        // Create VkPipelineCache and pre-instantiate all UiQuad blend-mode PSOs upfront (zero runtime PSO stalls)
        VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        (void)vkCreatePipelineCache(device_, &pcci, nullptr, &pipeline_cache_);

        auto make_blend = [](pixelzero::render::BlendMode mode) {
            VkPipelineColorBlendAttachmentState b{};
            b.colorWriteMask = 0xF;
            if (mode == pixelzero::render::BlendMode::Opaque) {
                b.blendEnable = VK_FALSE;
            } else if (mode == pixelzero::render::BlendMode::Additive) {
                b.blendEnable = VK_TRUE;
                b.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                b.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                b.colorBlendOp = VK_BLEND_OP_ADD;
                b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                b.alphaBlendOp = VK_BLEND_OP_ADD;
            } else {
                b.blendEnable = VK_TRUE;
                b.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                b.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                b.colorBlendOp = VK_BLEND_OP_ADD;
                b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                b.alphaBlendOp = VK_BLEND_OP_ADD;
            }
            return b;
        };

        std::array<VkPipelineColorBlendAttachmentState, 3> cbas = {
            make_blend(pixelzero::render::BlendMode::SrcOver),
            make_blend(pixelzero::render::BlendMode::Additive),
            make_blend(pixelzero::render::BlendMode::Opaque),
        };
        std::array<VkPipelineColorBlendStateCreateInfo, 3> cbs{};
        std::array<VkGraphicsPipelineCreateInfo, 3> gpcis{};

        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;

        for (size_t i = 0; i < 3; ++i) {
            cbs[i] = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cbs[i].attachmentCount = 1;
            cbs[i].pAttachments = &cbas[i];

            gpcis[i] = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gpcis[i].stageCount = 2; gpcis[i].pStages = stages;
            gpcis[i].pVertexInputState = &vi; gpcis[i].pInputAssemblyState = &ia;
            gpcis[i].pViewportState = &vps; gpcis[i].pRasterizationState = &rs;
            gpcis[i].pMultisampleState = &ms; gpcis[i].pColorBlendState = &cbs[i];
            gpcis[i].pDynamicState = &ds; gpcis[i].layout = ui_pipe_layout_;
            gpcis[i].renderPass = render_pass_;
        }

        VkResult r = vkCreateGraphicsPipelines(device_, pipeline_cache_, 3, gpcis.data(), nullptr, ui_pipelines_.data());
        vkDestroyShaderModule(device_, vm, nullptr);
        vkDestroyShaderModule(device_, fm, nullptr);
        if (r != VK_SUCCESS) return false;
        ui_pipeline_ = ui_pipelines_[0];
        return true;
    }

    bool create_sync_and_commands() {
        VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = q_family_;
        if (vkCreateCommandPool(device_, &cpci, nullptr, &cmd_pool_) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = cmd_pool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = kMaxFrames;
        if (vkAllocateCommandBuffers(device_, &cbai, cmd_bufs_.data()) != VK_SUCCESS) return false;

        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (uint32_t i = 0; i < kMaxFrames; ++i) {
            if (vkCreateSemaphore(device_, &sci, nullptr, &img_avail_[i]) != VK_SUCCESS ||
                vkCreateSemaphore(device_, &sci, nullptr, &render_done_[i]) != VK_SUCCESS ||
                vkCreateFence(device_, &fci, nullptr, &in_flight_[i]) != VK_SUCCESS) {
                return false;
            }
        }
        return true;
    }

    bool create_atlas_and_white_tex() {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.minLod = 0.0f;
        sci.maxLod = VK_LOD_CLAMP_NONE;
        sci.mipLodBias = -0.25f; // Crisp trilinear mip selection for sharp downscaled logos & album art
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device_, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

        auto make_tex = [&](uint32_t w, uint32_t h, VkFormat fmt, VkImage& img, VkDeviceMemory& mem, VkImageView& iv, VkDescriptorSet& ds) -> bool {
            VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = fmt;
            ici.extent = {w, h, 1};
            ici.mipLevels = 1; ici.arrayLayers = 1;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (vkCreateImage(device_, &ici, nullptr, &img) != VK_SUCCESS) return false;
            VkMemoryRequirements mr{};
            vkGetImageMemoryRequirements(device_, img, &mr);
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) return false;
            vkBindImageMemory(device_, img, mem, 0);

            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = fmt;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (vkCreateImageView(device_, &ivci, nullptr, &iv) != VK_SUCCESS) return false;

            VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            dsai.descriptorPool = desc_pool_; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &desc_layout_;
            if (vkAllocateDescriptorSets(device_, &dsai, &ds) != VK_SUCCESS) return false;

            VkDescriptorImageInfo dii{sampler_, iv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            wds.dstSet = ds; wds.dstBinding = 0; wds.descriptorCount = 1;
            wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wds.pImageInfo = &dii;
            vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);
            return true;
        };

        if (!make_tex(kAtlasSize, kAtlasSize, VK_FORMAT_R8_UNORM, atlas_img_, atlas_mem_, atlas_view_, atlas_desc_)) return false;
        if (!make_tex(1, 1, VK_FORMAT_R8G8B8A8_UNORM, white_img_, white_mem_, white_view_, white_desc_)) return false;

        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = static_cast<VkDeviceSize>(kAtlasSize) * kAtlasSize;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(device_, &bci, nullptr, &atlas_staging_) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device_, atlas_staging_, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(device_, &mai, nullptr, &atlas_staging_mem_) != VK_SUCCESS) return false;
        vkBindBufferMemory(device_, atlas_staging_, atlas_staging_mem_, 0);
        vkMapMemory(device_, atlas_staging_mem_, 0, bci.size, 0, &atlas_staging_mapped_);
        atlas_ever_uploaded_ = false;
        return true;
    }

    bool ensure_vbo_capacity(uint32_t fi, VkDeviceSize bytes) {
        if (vbos_[fi] != VK_NULL_HANDLE && vbo_caps_[fi] >= bytes) return true;
        VkDeviceSize new_cap = std::max<VkDeviceSize>(bytes * 2, 256 * 1024);
        if (vbos_[fi]) vkDestroyBuffer(device_, vbos_[fi], nullptr);
        if (vbo_mems_[fi]) vkFreeMemory(device_, vbo_mems_[fi], nullptr);

        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = new_cap;
        bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        if (vkCreateBuffer(device_, &bci, nullptr, &vbos_[fi]) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device_, vbos_[fi], &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(device_, &mai, nullptr, &vbo_mems_[fi]) != VK_SUCCESS) return false;
        vkBindBufferMemory(device_, vbos_[fi], vbo_mems_[fi], 0);
        vkMapMemory(device_, vbo_mems_[fi], 0, new_cap, 0, &vbo_mapped_[fi]);
        vbo_caps_[fi] = new_cap;
        return true;
    }

    void upload_atlas_inline(VkCommandBuffer cb) {
        const auto& pixels = atlas_.pixels();
        if (pixels.empty()) return;
        const bool full = atlas_.was_full_reset() || !atlas_ever_uploaded_;
        const uint32_t y0 = full ? 0 : std::min(atlas_.dirty_y0(), kAtlasSize);
        const uint32_t y1 = full ? kAtlasSize : std::min(atlas_.dirty_y1(), kAtlasSize);
        if (y1 <= y0) return;

        const size_t row_off = static_cast<size_t>(y0) * kAtlasSize;
        const size_t byte_len = static_cast<size_t>(y1 - y0) * kAtlasSize;
        std::memcpy(static_cast<uint8_t*>(atlas_staging_mapped_) + row_off, pixels.data() + row_off, byte_len);

        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.oldLayout = atlas_ever_uploaded_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.image = atlas_img_;
        b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b1.srcAccessMask = atlas_ever_uploaded_ ? VK_ACCESS_SHADER_READ_BIT : 0;
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cb,
                             atlas_ever_uploaded_ ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);

        VkBufferImageCopy reg{};
        reg.bufferOffset = row_off;
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageOffset = {0, static_cast<int32_t>(y0), 0};
        reg.imageExtent = {kAtlasSize, y1 - y0, 1};
        vkCmdCopyBufferToImage(cb, atlas_staging_, atlas_img_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

        VkImageMemoryBarrier b2{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b2.image = atlas_img_;
        b2.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b2);
        atlas_ever_uploaded_ = true;
    }

    const DeskTexEntry* get_or_upload_image(const std::string& path) {
        if (path.empty()) return nullptr;
        if (path == VideoPlayer::kTextureUri) {
            uint64_t new_seq = 0;
            uint32_t vw = 0, vh = 0;
            VideoPixelFormat vfmt = VideoPixelFormat::RGBA8;
            std::shared_ptr<std::vector<uint8_t>> shared_px;
            const uint8_t* src_ptr = nullptr;
            if (VideoPlayer::instance().peek_shared_frame_if_newer(video_tex_seq_, new_seq, vw, vh, vfmt, shared_px) && shared_px) {
                src_ptr = shared_px->data();
            } else if (VideoPlayer::instance().copy_frame_if_newer(video_tex_seq_, new_seq, vw, vh, video_scratch_rgba_)) {
                src_ptr = video_scratch_rgba_.data();
                vfmt = VideoPixelFormat::RGBA8;
            }
            if (src_ptr && vw > 0 && vh > 0) {
                const uint32_t slot = cur_frame_;
                const VkFormat vk_fmt = (vfmt == VideoPixelFormat::BGRA8)
                    ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
                auto& vt = video_tex_[slot];
                if (vt.img == VK_NULL_HANDLE || vt.w != vw || vt.h != vh || video_tex_fmt_[slot] != vk_fmt) {
                    if (vt.img != VK_NULL_HANDLE) {
                        if (vt.view) vkDestroyImageView(device_, vt.view, nullptr);
                        if (vt.img) vkDestroyImage(device_, vt.img, nullptr);
                        if (vt.mem) vkFreeMemory(device_, vt.mem, nullptr);
                        vt.view = VK_NULL_HANDLE;
                        vt.img = VK_NULL_HANDLE;
                        vt.mem = VK_NULL_HANDLE;
                    }
                    vt.w = vw; vt.h = vh;
                    video_tex_fmt_[slot] = vk_fmt;
                    vt.crop_u0 = 0.0f; vt.crop_v0 = 0.0f;
                    vt.crop_u1 = 1.0f; vt.crop_v1 = 1.0f;
                    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = vk_fmt;
                    ici.extent = {vw, vh, 1}; ici.mipLevels = 1; ici.arrayLayers = 1;
                    ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                    if (vkCreateImage(device_, &ici, nullptr, &vt.img) != VK_SUCCESS) return nullptr;
                    VkMemoryRequirements imr{};
                    vkGetImageMemoryRequirements(device_, vt.img, &imr);
                    VkMemoryAllocateInfo imai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                    imai.allocationSize = imr.size;
                    imai.memoryTypeIndex = find_mem_type(imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                    vkAllocateMemory(device_, &imai, nullptr, &vt.mem);
                    vkBindImageMemory(device_, vt.img, vt.mem, 0);

                    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                    ivci.image = vt.img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                    ivci.format = vk_fmt;
                    // Force alpha=1.0 in GPU hardware so BGRX/RGB32 frames (where X=0x00 on Win32 Media Foundation) render opaque!
                    ivci.components = {
                        VK_COMPONENT_SWIZZLE_IDENTITY,
                        VK_COMPONENT_SWIZZLE_IDENTITY,
                        VK_COMPONENT_SWIZZLE_IDENTITY,
                        VK_COMPONENT_SWIZZLE_ONE
                    };
                    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkCreateImageView(device_, &ivci, nullptr, &vt.view);
                    if (vt.desc == VK_NULL_HANDLE) {
                        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                        dsai.descriptorPool = desc_pool_; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &desc_layout_;
                        vkAllocateDescriptorSets(device_, &dsai, &vt.desc);
                    }
                    VkDescriptorImageInfo dii{sampler_, vt.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    wds.dstSet = vt.desc; wds.dstBinding = 0; wds.descriptorCount = 1;
                    wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wds.pImageInfo = &dii;
                    vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);
                }

                VkDeviceSize sz = static_cast<VkDeviceSize>(vw) * vh * 4;
                if (video_staging_cap_[slot] < sz || video_staging_[slot] == VK_NULL_HANDLE) {
                    if (video_staging_mapped_[slot]) {
                        vkUnmapMemory(device_, video_staging_mem_[slot]);
                        video_staging_mapped_[slot] = nullptr;
                    }
                    if (video_staging_[slot]) vkDestroyBuffer(device_, video_staging_[slot], nullptr);
                    if (video_staging_mem_[slot]) vkFreeMemory(device_, video_staging_mem_[slot], nullptr);
                    video_staging_[slot] = VK_NULL_HANDLE;
                    video_staging_mem_[slot] = VK_NULL_HANDLE;
                    video_staging_cap_[slot] = 0;
                    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                    bci.size = sz; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
                    if (vkCreateBuffer(device_, &bci, nullptr, &video_staging_[slot]) == VK_SUCCESS) {
                        VkMemoryRequirements mr{};
                        vkGetBufferMemoryRequirements(device_, video_staging_[slot], &mr);
                        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                        mai.allocationSize = mr.size;
                        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                        if (vkAllocateMemory(device_, &mai, nullptr, &video_staging_mem_[slot]) == VK_SUCCESS) {
                            vkBindBufferMemory(device_, video_staging_[slot], video_staging_mem_[slot], 0);
                            vkMapMemory(device_, video_staging_mem_[slot], 0, sz, 0, &video_staging_mapped_[slot]);
                            video_staging_cap_[slot] = sz;
                        }
                    }
                }
                if (video_staging_mapped_[slot] && video_staging_[slot] != VK_NULL_HANDLE) {
                    std::memcpy(video_staging_mapped_[slot], src_ptr, static_cast<size_t>(sz));
                    pending_video_upload_ = PendingVideoUpload{true, video_staging_[slot], vt.img, vw, vh};
                    video_tex_seq_ = new_seq;
                    last_video_slot_ = slot;
                }
            }
            const auto& active = video_tex_[last_video_slot_];
            return (active.desc != VK_NULL_HANDLE) ? &active : nullptr;
        }
        if (auto it = img_cache_.find(path); it != img_cache_.end()) return &it->second;
        if (img_cache_.size() >= 240) return nullptr;
        auto dec = CacheManager::instance().peek_decoded_rgba_async(path);
        if (!dec || dec->width == 0 || dec->height == 0 || dec->rgba.empty()) return nullptr;

        VkDeviceSize sz = static_cast<VkDeviceSize>(dec->width) * dec->height * 4;
        VkBuffer stg = VK_NULL_HANDLE;
        VkDeviceMemory stg_mem = VK_NULL_HANDLE;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = sz; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(device_, &bci, nullptr, &stg) != VK_SUCCESS) return nullptr;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device_, stg, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(device_, &mai, nullptr, &stg_mem) != VK_SUCCESS) { vkDestroyBuffer(device_, stg, nullptr); return nullptr; }
        vkBindBufferMemory(device_, stg, stg_mem, 0);
        void* mapped = nullptr;
        vkMapMemory(device_, stg_mem, 0, sz, 0, &mapped);
        std::memcpy(mapped, dec->rgba.data(), static_cast<size_t>(sz));
        vkUnmapMemory(device_, stg_mem);

        DeskTexEntry ent{};
        ent.w = dec->width; ent.h = dec->height;
        ent.crop_u0 = dec->crop_u0; ent.crop_v0 = dec->crop_v0;
        ent.crop_u1 = dec->crop_u1; ent.crop_v1 = dec->crop_v1;

        uint32_t mip_levels = static_cast<uint32_t>(std::floor(std::log2(std::max(ent.w, ent.h)))) + 1;
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(phys_dev_, VK_FORMAT_R8G8B8A8_UNORM, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) == 0 ||
            (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) == 0 ||
            (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) == 0) {
            mip_levels = 1;
        }

        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D; ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {ent.w, ent.h, 1}; ici.mipLevels = mip_levels; ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (vkCreateImage(device_, &ici, nullptr, &ent.img) != VK_SUCCESS) {
            vkDestroyBuffer(device_, stg, nullptr); vkFreeMemory(device_, stg_mem, nullptr); return nullptr;
        }
        VkMemoryRequirements imr{};
        vkGetImageMemoryRequirements(device_, ent.img, &imr);
        VkMemoryAllocateInfo imai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        imai.allocationSize = imr.size;
        imai.memoryTypeIndex = find_mem_type(imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vkAllocateMemory(device_, &imai, nullptr, &ent.mem);
        vkBindImageMemory(device_, ent.img, ent.mem, 0);

        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = cmd_pool_; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1;
        VkCommandBuffer tcb = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(device_, &cbai, &tcb);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(tcb, &bi);

        // Transition all mip levels to TRANSFER_DST_OPTIMAL
        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.image = ent.img; b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1};
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(tcb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);

        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {ent.w, ent.h, 1};
        vkCmdCopyBufferToImage(tcb, stg, ent.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

        // Generate full GPU mipmap chain via linear vkCmdBlitImage for razor-sharp downscaling
        int32_t mip_w = static_cast<int32_t>(ent.w);
        int32_t mip_h = static_cast<int32_t>(ent.h);
        VkImageMemoryBarrier mb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        mb.image = ent.img;
        mb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        for (uint32_t i = 1; i < mip_levels; ++i) {
            mb.subresourceRange.baseMipLevel = i - 1;
            mb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            mb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(tcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &mb);

            VkImageBlit blit{};
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {mip_w, mip_h, 1};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1};
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {std::max(1, mip_w / 2), std::max(1, mip_h / 2), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
            vkCmdBlitImage(tcb, ent.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           ent.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

            mb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            mb.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            mb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(tcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &mb);

            mip_w = std::max(1, mip_w / 2);
            mip_h = std::max(1, mip_h / 2);
        }

        mb.subresourceRange.baseMipLevel = mip_levels - 1;
        mb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        mb.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(tcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &mb);

        vkEndCommandBuffer(tcb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1; si.pCommandBuffers = &tcb;
        vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue_);
        vkFreeCommandBuffers(device_, cmd_pool_, 1, &tcb);
        vkDestroyBuffer(device_, stg, nullptr);
        vkFreeMemory(device_, stg_mem, nullptr);

        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = ent.img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1};
        vkCreateImageView(device_, &ivci, nullptr, &ent.view);

        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = desc_pool_; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &desc_layout_;
        vkAllocateDescriptorSets(device_, &dsai, &ent.desc);
        VkDescriptorImageInfo dii{sampler_, ent.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wds.dstSet = ent.desc; wds.dstBinding = 0; wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wds.pImageInfo = &dii;
        vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);

        auto [ins, _] = img_cache_.emplace(path, ent);
        return &ins->second;
    }

    DesktopPlatform& platform_;
    const DesktopWindow* window_ = nullptr;
    bool ready_ = false;
    float dpr_ = 1.0f;
    uint32_t configured_hz_ = 0;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_dev_ = VK_NULL_HANDLE;
    uint32_t q_family_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swap_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent_{};
    std::vector<VkImage> swap_imgs_;
    std::vector<VkImageView> swap_views_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers_;

    VkDescriptorSetLayout desc_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkPipelineLayout ui_pipe_layout_ = VK_NULL_HANDLE;
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    std::array<VkPipeline, 3> ui_pipelines_{};
    VkPipeline ui_pipeline_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;

    VkImage atlas_img_ = VK_NULL_HANDLE;
    VkDeviceMemory atlas_mem_ = VK_NULL_HANDLE;
    VkImageView atlas_view_ = VK_NULL_HANDLE;
    VkDescriptorSet atlas_desc_ = VK_NULL_HANDLE;
    VkBuffer atlas_staging_ = VK_NULL_HANDLE;
    VkDeviceMemory atlas_staging_mem_ = VK_NULL_HANDLE;
    void* atlas_staging_mapped_ = nullptr;

    VkImage white_img_ = VK_NULL_HANDLE;
    VkDeviceMemory white_mem_ = VK_NULL_HANDLE;
    VkImageView white_view_ = VK_NULL_HANDLE;
    VkDescriptorSet white_desc_ = VK_NULL_HANDLE;

    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, kMaxFrames> cmd_bufs_{};
    std::array<VkSemaphore, kMaxFrames> img_avail_{};
    std::array<VkSemaphore, kMaxFrames> render_done_{};
    std::array<VkFence, kMaxFrames> in_flight_{};
    std::array<VkBuffer, kMaxFrames> vbos_{};
    std::array<VkDeviceMemory, kMaxFrames> vbo_mems_{};
    std::array<void*, kMaxFrames> vbo_mapped_{};
    std::array<VkDeviceSize, kMaxFrames> vbo_caps_{};
    uint32_t cur_frame_ = 0;

    pixelzero::render::GpuGlyphAtlas atlas_;
    bool atlas_ever_uploaded_ = false;
    std::unordered_map<std::string, DeskTexEntry> img_cache_;
    struct PendingVideoUpload {
        bool valid = false;
        VkBuffer staging = VK_NULL_HANDLE;
        VkImage img = VK_NULL_HANDLE;
        uint32_t w = 0;
        uint32_t h = 0;
    };
    std::array<DeskTexEntry, kMaxFrames> video_tex_{};
    std::array<VkFormat, kMaxFrames> video_tex_fmt_{VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    std::array<VkBuffer, kMaxFrames> video_staging_{};
    std::array<VkDeviceMemory, kMaxFrames> video_staging_mem_{};
    std::array<void*, kMaxFrames> video_staging_mapped_{};
    std::array<VkDeviceSize, kMaxFrames> video_staging_cap_{};
    uint32_t last_video_slot_ = 0;
    PendingVideoUpload pending_video_upload_{};
    uint64_t video_tex_seq_ = 0;
    std::vector<uint8_t> video_scratch_rgba_;

    pixelzero::render::CompiledFrame compiled_;
};

} // namespace

std::unique_ptr<IRenderer> create_vulkan_desktop_renderer(DesktopPlatform& platform) {
    return std::make_unique<VulkanDesktopRenderer>(platform);
}

namespace {
struct VulkanDesktopAutoReg {
    VulkanDesktopAutoReg() {
        register_desktop_renderer_factory(&create_vulkan_desktop_renderer);
    }
};
static VulkanDesktopAutoReg g_vk_desktop_autoreg{};
} // namespace

} // namespace pixelzero::platform

#endif // PIXELZERO_DESKTOP_VULKAN
