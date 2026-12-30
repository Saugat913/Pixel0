#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(PIXELZERO_DESKTOP_VULKAN)

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"

#if defined(PIXELZERO_HAS_AOT_SPIRV)
#  include "ui_quad_frag_spv.hpp"
#  include "ui_quad_vert_spv.hpp"
#endif

#include "ft2build.h"
#include "google_sans_embedded.hpp"
#include "lucide_icons.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pixelzero::platform {

namespace {

constexpr uint32_t kMaxFrames = 3;
constexpr uint32_t kAtlasSize = 2048;

struct DeskUiVertex {
    float pos[2];
    float local_pos[2];
    float half_size[2];
    float uv[2];
    float color[4];
    float border_col[4];
    float params[4]; // x=corner_radius, y=border_width, z=softness, w=mode(0=SDF,1=RGBA,2=GlyphR8)
};

struct DeskUiPush {
    float viewport[2];
};

struct DeskGlyphKey {
    uint32_t cp = 0;
    uint16_t px = 16;
    bool bold = false;
    bool operator==(const DeskGlyphKey& o) const noexcept {
        return cp == o.cp && px == o.px && bold == o.bold;
    }
};

struct DeskGlyphKeyHash {
    size_t operator()(const DeskGlyphKey& k) const noexcept {
        return (static_cast<size_t>(k.cp) * 1315423911u) ^ (static_cast<size_t>(k.px) << 1) ^ (k.bold ? 1u : 0u);
    }
};

struct DeskGlyphInfo {
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    int gw = 0, gh = 0;
    int bearing_x = 0, bearing_y = 0;
    float advance_x = 0.0f;
};

static std::array<float, 4> to_f4(Color c, float op) {
    return {c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, (c.a / 255.0f) * op};
}

class VulkanDesktopRenderer final : public DesktopRendererSurface {
public:
    explicit VulkanDesktopRenderer(DesktopPlatform& platform) : platform_(platform) {}
    ~VulkanDesktopRenderer() override { shutdown(); }

    [[nodiscard]] RendererBackendKind backend_kind() const noexcept override {
        return RendererBackendKind::Vulkan;
    }

    [[nodiscard]] bool is_ready() const noexcept override { return ready_; }

    Status initialize(const DesktopWindow& window) override {
        if (ready_) return Status::Ok();
        uint32_t w = window.framebuffer_width();
        uint32_t h = window.framebuffer_height();
        if (w == 0 || h == 0) {
            return Status::Ok(); // Defer until non-zero framebuffer
        }
        dpr_ = std::max(0.5f, window.content_scale_x());
        window_ = &window;

        if (!init_freetype()) {
            return Status::Internal("Failed to initialize FreeType for desktop Vulkan");
        }
        if (!create_instance()) {
            shutdown();
            return Status::Internal("Failed to create Vulkan instance");
        }
        auto surf_st = platform_.create_vulkan_surface(window, instance_, &surface_);
        if (!surf_st.ok() || surface_ == VK_NULL_HANDLE) {
            shutdown();
            return surf_st.ok() ? Status::Internal("Vulkan surface creation failed") : surf_st;
        }
        if (!pick_device_and_create() || !create_swapchain_and_pass(w, h) ||
            !create_descriptor_and_pipeline() || !create_sync_and_commands() || !create_atlas_and_white_tex()) {
            shutdown();
            return Status::Internal("Failed to initialize desktop Vulkan renderer pipeline");
        }
        ready_ = true;
        return Status::Ok();
    }

    void resize(uint32_t fb_w, uint32_t fb_h, float dpr) override {
        float new_dpr = std::max(0.5f, dpr);
        if (std::abs(new_dpr - dpr_) > 0.01f) {
            dpr_ = new_dpr;
            // Re-rasterize glyph atlas at new OS DPI scale cleanly
            std::fill(atlas_cpu_.begin(), atlas_cpu_.end(), 0);
            glyph_cache_.clear();
            shelf_x_ = 2; shelf_y_ = 2; shelf_row_h_ = 0;
            atlas_dirty_ = true;
        }
        if (fb_w == 0 || fb_h == 0 || !ready_) return;
        if (fb_w == extent_.width && fb_h == extent_.height) return;
        vkDeviceWaitIdle(device_);
        destroy_swapchain_resources();
        (void)create_swapchain_and_pass(fb_w, fb_h);
    }

    bool render_snapshot(const FrameSnapshot& snap) override {
        if (!ready_ || extent_.width == 0 || extent_.height == 0) return false;

        uint32_t fi = cur_frame_;
        VkResult wr = vkWaitForFences(device_, 1, &in_flight_[fi], VK_TRUE, 200'000'000ULL);
        if (wr != VK_SUCCESS) {
            std::fprintf(stderr, "[pixelzero vulkan] vkWaitForFences failed: %d\n", static_cast<int>(wr));
            return false;
        }

        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000ULL, img_avail_[fi], VK_NULL_HANDLE, &img_idx);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            if (window_ && window_->framebuffer_width() > 0 && window_->framebuffer_height() > 0) {
                resize(window_->framebuffer_width(), window_->framebuffer_height(), dpr_);
            }
            return false;
        }
        if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
            std::fprintf(stderr, "[pixelzero vulkan] vkAcquireNextImageKHR failed: %d\n", static_cast<int>(acq));
            return false;
        }

        vkResetCommandBuffer(cmd_bufs_[fi], 0);

        // Build vertex geometry on CPU into persistent scratch vector
        build_vertices(snap);

        if (!ensure_vbo_capacity(fi, std::max<size_t>(1, verts_.size()) * sizeof(DeskUiVertex))) {
            return false;
        }
        if (!verts_.empty()) {
            std::memcpy(vbo_mapped_[fi], verts_.data(), verts_.size() * sizeof(DeskUiVertex));
        }

        VkCommandBuffer cb = cmd_bufs_[fi];
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &bi);

        if (atlas_dirty_) {
            upload_atlas_inline(cb);
            atlas_dirty_ = false;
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

        if (ui_pipeline_ != VK_NULL_HANDLE && !steps_.empty()) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ui_pipeline_);
            VkViewport vp{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f, 1.0f};
            vkCmdSetViewport(cb, 0, 1, &vp);
            DeskUiPush pc{{static_cast<float>(extent_.width), static_cast<float>(extent_.height)}};
            vkCmdPushConstants(cb, ui_pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cb, 0, 1, &vbos_[fi], &off);

            for (const auto& st : steps_) {
                if (st.scissor.extent.width == 0 || st.scissor.extent.height == 0) continue;
                vkCmdSetScissor(cb, 0, 1, &st.scissor);
                VkDescriptorSet ds = (st.custom_desc != VK_NULL_HANDLE)
                    ? st.custom_desc
                    : (st.use_atlas ? atlas_desc_ : white_desc_);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ui_pipe_layout_, 0, 1, &ds, 0, nullptr);
                vkCmdDraw(cb, st.count_v, 1, st.first_v, 0);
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
            return false;
        }

        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &render_done_[fi];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &img_idx;
        VkResult pr = vkQueuePresentKHR(queue_, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
            if (window_ && window_->framebuffer_width() > 0 && window_->framebuffer_height() > 0) {
                resize(window_->framebuffer_width(), window_->framebuffer_height(), dpr_);
            }
        } else if (pr != VK_SUCCESS) {
            std::fprintf(stderr, "[pixelzero vulkan] vkQueuePresentKHR failed: %d\n", static_cast<int>(pr));
        }

        cur_frame_ = (cur_frame_ + 1) % kMaxFrames;
        return true;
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
            if (ui_pipeline_) vkDestroyPipeline(device_, ui_pipeline_, nullptr);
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
        if (ft_bold_) { FT_Done_Face(ft_bold_); ft_bold_ = nullptr; }
        if (ft_reg_) { FT_Done_Face(ft_reg_); ft_reg_ = nullptr; }
        if (ft_lib_) { FT_Done_FreeType(ft_lib_); ft_lib_ = nullptr; }
        window_ = nullptr;
    }

private:
    struct Step {
        uint32_t first_v = 0;
        uint32_t count_v = 0;
        bool use_atlas = false;
        VkDescriptorSet custom_desc = VK_NULL_HANDLE;
        VkRect2D scissor{};
    };

    struct DeskTexEntry {
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet desc = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        float crop_u0 = 0, crop_v0 = 0, crop_u1 = 1, crop_v1 = 1;
    };

    struct RotXform { float cx, cy, c, s; };

    bool init_freetype() {
        if (ft_lib_) return true;
        if (FT_Init_FreeType(&ft_lib_) != 0) return false;
        FT_New_Memory_Face(ft_lib_,
                           reinterpret_cast<const FT_Byte*>(pixelzero::vendor::fonts::kGoogleSansRegular),
                           static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansRegular_len), 0, &ft_reg_);
        FT_New_Memory_Face(ft_lib_,
                           reinterpret_cast<const FT_Byte*>(pixelzero::vendor::fonts::kGoogleSansBold),
                           static_cast<FT_ULong>(pixelzero::vendor::fonts::kGoogleSansBold_len), 0, &ft_bold_);
        atlas_cpu_.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize, 0);
        return ft_reg_ != nullptr;
    }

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

#if defined(PIXELZERO_HAS_AOT_SPIRV)
        auto make_mod = [&](const uint32_t* words, size_t count) -> VkShaderModule {
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = count * sizeof(uint32_t);
            ci.pCode = words;
            VkShaderModule m = VK_NULL_HANDLE;
            vkCreateShaderModule(device_, &ci, nullptr, &m);
            return m;
        };
        VkShaderModule vm = make_mod(pixelzero::shaders::kUiQuadVertSpv, std::size(pixelzero::shaders::kUiQuadVertSpv));
        VkShaderModule fm = make_mod(pixelzero::shaders::kUiQuadFragSpv, std::size(pixelzero::shaders::kUiQuadFragSpv));
        if (!vm || !fm) return false;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", nullptr};

        VkVertexInputBindingDescription vbd{0, sizeof(DeskUiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[7] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(DeskUiVertex, pos)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(DeskUiVertex, local_pos)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(DeskUiVertex, half_size)},
            {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(DeskUiVertex, uv)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(DeskUiVertex, color)},
            {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(DeskUiVertex, border_col)},
            {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(DeskUiVertex, params)},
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

        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        cba.colorWriteMask = 0xF;

        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1; cb.pAttachments = &cba;

        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;

        VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gpci.stageCount = 2; gpci.pStages = stages;
        gpci.pVertexInputState = &vi; gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vps; gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms; gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &ds; gpci.layout = ui_pipe_layout_;
        gpci.renderPass = render_pass_;
        VkResult r = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &ui_pipeline_);
        vkDestroyShaderModule(device_, vm, nullptr);
        vkDestroyShaderModule(device_, fm, nullptr);
        if (r != VK_SUCCESS) return false;
#endif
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
        atlas_dirty_ = true;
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
        std::memcpy(atlas_staging_mapped_, atlas_cpu_.data(), atlas_cpu_.size());
        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.image = atlas_img_;
        b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);

        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {kAtlasSize, kAtlasSize, 1};
        vkCmdCopyBufferToImage(cb, atlas_staging_, atlas_img_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

        VkImageMemoryBarrier b2{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b2.image = atlas_img_;
        b2.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b2);
    }

    const DeskGlyphInfo* get_or_raster_glyph(uint32_t cp, uint16_t px, bool bold) {
        DeskGlyphKey key{cp, px, bold};
        if (auto it = glyph_cache_.find(key); it != glyph_cache_.end()) return &it->second;
        FT_Face face = (bold && ft_bold_) ? ft_bold_ : ft_reg_;
        if (!face) return nullptr;
        FT_Set_Pixel_Sizes(face, 0, px);
        if (FT_Load_Char(face, cp, FT_LOAD_RENDER) != 0) return nullptr;
        const auto& bm = face->glyph->bitmap;
        uint32_t gw = bm.width, gh = bm.rows;
        if (gw > 0 && gh > 0) {
            if (shelf_x_ + gw + 2 >= kAtlasSize) { shelf_x_ = 2; shelf_y_ += shelf_row_h_ + 2; shelf_row_h_ = 0; }
            if (shelf_y_ + gh + 2 >= kAtlasSize) {
                std::fill(atlas_cpu_.begin(), atlas_cpu_.end(), 0);
                glyph_cache_.clear();
                shelf_x_ = 2; shelf_y_ = 2; shelf_row_h_ = 0;
            }
            for (uint32_t r = 0; r < gh; ++r) {
                std::memcpy(atlas_cpu_.data() + static_cast<size_t>(shelf_y_ + r) * kAtlasSize + shelf_x_,
                            bm.buffer + static_cast<size_t>(r) * gw, gw);
            }
            atlas_dirty_ = true;
        }
        DeskGlyphInfo info{};
        info.gw = static_cast<int>(gw);
        info.gh = static_cast<int>(gh);
        info.bearing_x = face->glyph->bitmap_left;
        info.bearing_y = face->glyph->bitmap_top;
        info.advance_x = static_cast<float>(face->glyph->advance.x) / 64.0f;
        if (gw > 0 && gh > 0) {
            info.u0 = static_cast<float>(shelf_x_) / kAtlasSize;
            info.v0 = static_cast<float>(shelf_y_) / kAtlasSize;
            info.u1 = static_cast<float>(shelf_x_ + gw) / kAtlasSize;
            info.v1 = static_cast<float>(shelf_y_ + gh) / kAtlasSize;
            shelf_x_ += gw + 2;
            shelf_row_h_ = std::max(shelf_row_h_, gh);
        }
        auto [ins, _] = glyph_cache_.emplace(key, info);
        return &ins->second;
    }

    void emit_quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                   const std::array<float, 4>& c0, const std::array<float, 4>& c1,
                   const std::array<float, 4>& bc, float rad, float bw, float mode) {
        if (w <= 0.0f || h <= 0.0f) return;
        float hw = w * 0.5f, hh = h * 0.5f;
        auto mk = [&](float px, float py, float lx, float ly, float u, float v, const std::array<float, 4>& col) {
            DeskUiVertex vt{};
            vt.pos[0] = px; vt.pos[1] = py;
            vt.local_pos[0] = lx; vt.local_pos[1] = ly;
            vt.half_size[0] = hw; vt.half_size[1] = hh;
            vt.uv[0] = u; vt.uv[1] = v;
            std::memcpy(vt.color, col.data(), 16);
            std::memcpy(vt.border_col, bc.data(), 16);
            vt.params[0] = rad; vt.params[1] = bw; vt.params[2] = 0.0f; vt.params[3] = mode;
            return vt;
        };
        auto tl = mk(x, y, -hw, -hh, u0, v0, c0);
        auto tr = mk(x + w, y, hw, -hh, u1, v0, c0);
        auto br = mk(x + w, y + h, hw, hh, u1, v1, c1);
        auto bl = mk(x, y + h, -hw, hh, u0, v1, c1);
        verts_.push_back(tl); verts_.push_back(tr); verts_.push_back(br);
        verts_.push_back(tl); verts_.push_back(br); verts_.push_back(bl);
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

    void emit_capsule(float x1, float y1, float x2, float y2, float sw, const std::array<float, 4>& col) {
        float dx = x2 - x1, dy = y2 - y1;
        float len = std::sqrt(dx * dx + dy * dy);
        float half_t = std::max(0.75f, sw * 0.5f);
        if (len < 0.001f) {
            emit_quad(x1 - half_t, y1 - half_t, half_t * 2, half_t * 2, 0, 0, 1, 1, col, col, col, half_t, 0, 0);
            return;
        }
        float ux = dx / len, uy = dy / len;
        float nx = -uy * half_t, ny = ux * half_t;
        float ax = x1 - ux * half_t, ay = y1 - uy * half_t;
        float bx = x2 + ux * half_t, by = y2 + uy * half_t;
        float hw = len * 0.5f + half_t;
        float hh = half_t;
        std::array<float, 4> zc{0, 0, 0, 0};
        auto mk = [&](float px, float py, float lx, float ly) {
            DeskUiVertex vt{};
            vt.pos[0] = px; vt.pos[1] = py;
            vt.local_pos[0] = lx; vt.local_pos[1] = ly;
            vt.half_size[0] = hw; vt.half_size[1] = hh;
            std::memcpy(vt.color, col.data(), 16);
            std::memcpy(vt.border_col, zc.data(), 16);
            vt.params[0] = half_t; vt.params[1] = 0.0f; vt.params[2] = 0.0f; vt.params[3] = 0.0f;
            return vt;
        };
        auto v0 = mk(ax + nx, ay + ny, -hw, -hh);
        auto v1 = mk(bx + nx, by + ny, hw, -hh);
        auto v2 = mk(bx - nx, by - ny, hw, hh);
        auto v3 = mk(ax - nx, ay - ny, -hw, hh);
        verts_.push_back(v0); verts_.push_back(v1); verts_.push_back(v2);
        verts_.push_back(v0); verts_.push_back(v2); verts_.push_back(v3);
    }

    void build_vertices(const FrameSnapshot& snap) {
        verts_.clear();
        steps_.clear();
        float s = (snap.viewport_width > 0)
            ? (static_cast<float>(extent_.width) / static_cast<float>(snap.viewport_width))
            : dpr_;
        if (s < 0.5f || !std::isfinite(s)) s = dpr_;
        VkRect2D full{{0, 0}, extent_};
        std::vector<VkRect2D> clips{full};
        std::vector<float> ops{1.0f};
        std::vector<RotXform> rots;

        auto push_step = [&](bool use_atlas, uint32_t fv, VkDescriptorSet custom_ds = VK_NULL_HANDLE) {
            uint32_t cnt = static_cast<uint32_t>(verts_.size()) - fv;
            if (cnt == 0) return;
            if (!rots.empty()) {
                for (auto it = rots.rbegin(); it != rots.rend(); ++it) {
                    for (uint32_t i = fv; i < fv + cnt; ++i) {
                        float dx = verts_[i].pos[0] - it->cx;
                        float dy = verts_[i].pos[1] - it->cy;
                        verts_[i].pos[0] = it->cx + dx * it->c - dy * it->s;
                        verts_[i].pos[1] = it->cy + dx * it->s + dy * it->c;
                    }
                }
            }
            const auto& sc = clips.back();
            if (!steps_.empty() && steps_.back().use_atlas == use_atlas &&
                steps_.back().custom_desc == custom_ds &&
                std::memcmp(&steps_.back().scissor, &sc, sizeof(VkRect2D)) == 0 &&
                steps_.back().first_v + steps_.back().count_v == fv) {
                steps_.back().count_v += cnt;
            } else {
                steps_.push_back(Step{fv, cnt, use_atlas, custom_ds, sc});
            }
        };

        std::array<float, 4> zc{0, 0, 0, 0};
        for (const auto& cmd : snap.commands) {
            if (cmd.type == DrawCommandType::PushClip) {
                int32_t x0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.x * s)), 0, static_cast<int32_t>(extent_.width));
                int32_t y0 = std::clamp(static_cast<int32_t>(std::floor(cmd.bounds.y * s)), 0, static_cast<int32_t>(extent_.height));
                int32_t x1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.right() * s)), 0, static_cast<int32_t>(extent_.width));
                int32_t y1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.bounds.bottom() * s)), 0, static_cast<int32_t>(extent_.height));
                const auto& p = clips.back();
                int32_t ix0 = std::max(x0, p.offset.x);
                int32_t iy0 = std::max(y0, p.offset.y);
                int32_t ix1 = std::min(x1, p.offset.x + static_cast<int32_t>(p.extent.width));
                int32_t iy1 = std::min(y1, p.offset.y + static_cast<int32_t>(p.extent.height));
                clips.push_back(VkRect2D{{ix0, iy0}, {static_cast<uint32_t>(std::max(0, ix1 - ix0)), static_cast<uint32_t>(std::max(0, iy1 - iy0))}});
                continue;
            }
            if (cmd.type == DrawCommandType::PopClip) { if (clips.size() > 1) clips.pop_back(); continue; }
            if (cmd.type == DrawCommandType::PushOpacity) { ops.push_back(ops.back() * cmd.opacity); continue; }
            if (cmd.type == DrawCommandType::PopOpacity) { if (ops.size() > 1) ops.pop_back(); continue; }
            if (cmd.type == DrawCommandType::PushRotation) {
                rots.push_back(RotXform{(cmd.bounds.x + cmd.bounds.w * 0.5f) * s, (cmd.bounds.y + cmd.bounds.h * 0.5f) * s,
                                        std::cos(cmd.icon_rotation), std::sin(cmd.icon_rotation)});
                continue;
            }
            if (cmd.type == DrawCommandType::PopRotation) { if (!rots.empty()) rots.pop_back(); continue; }

            float op = ops.back() * cmd.opacity;
            if (op <= 0.004f) continue;
            Rect pr{cmd.bounds.x * s, cmd.bounds.y * s, cmd.bounds.w * s, cmd.bounds.h * s};

            if (cmd.type == DrawCommandType::RoundedRect || cmd.type == DrawCommandType::LiquidGlassPanel) {
                uint32_t fv = static_cast<uint32_t>(verts_.size());
                auto c0 = to_f4(cmd.fill_color, op);
                auto c1 = cmd.has_gradient ? to_f4(cmd.gradient_end_color, op) : c0;
                auto bc = to_f4(cmd.border_color, op);
                emit_quad(pr.x, pr.y, pr.w, pr.h, 0, 0, 1, 1, c0, c1, bc, cmd.radii.tl * s, cmd.border_width * s, 0.0f);
                push_step(false, fv);
            } else if (cmd.type == DrawCommandType::ImageQuad && !cmd.image_path.empty()) {
                if (const auto* tex = get_or_upload_image(cmd.image_path)) {
                    uint32_t fv = static_cast<uint32_t>(verts_.size());
                    float cu0 = tex->crop_u0, cv0 = tex->crop_v0, cu1 = tex->crop_u1, cv1 = tex->crop_v1;
                    float cw = std::max(1.0f, (cu1 - cu0) * static_cast<float>(tex->w));
                    float ch = std::max(1.0f, (cv1 - cv0) * static_cast<float>(tex->h));
                    float tex_asp = cw / ch;
                    float box_asp = pr.w / std::max(1.0f, pr.h);
                    float u0 = cu0, v0 = cv0, u1 = cu1, v1 = cv1;
                    if (tex_asp > box_asp) {
                        float keep = (cu1 - cu0) * (box_asp / tex_asp);
                        float mid = (cu0 + cu1) * 0.5f;
                        u0 = mid - keep * 0.5f; u1 = mid + keep * 0.5f;
                    } else if (tex_asp < box_asp) {
                        float keep = (cv1 - cv0) * (tex_asp / box_asp);
                        float mid = (cv0 + cv1) * 0.5f;
                        v0 = mid - keep * 0.5f; v1 = mid + keep * 0.5f;
                    }
                    std::array<float, 4> wc{1, 1, 1, op};
                    std::array<float, 4> bc{1, 1, 1, 0.14f * op};
                    emit_quad(pr.x, pr.y, pr.w, pr.h, u0, v0, u1, v1, wc, wc, bc, cmd.radii.tl * s, 0.5f * s, 1.0f);
                    push_step(false, fv, tex->desc);
                }
            } else if (cmd.type == DrawCommandType::GlyphRun) {
                // Exact 1:1 physical-pixel FreeType rasterization + integer pixel snapping = razor-sharp native text at every DPI!
                uint16_t px = static_cast<uint16_t>(std::max(10, static_cast<int>(std::round(cmd.font_size * s))));
                float gs = (cmd.glyph_scale > 0.05f) ? cmd.glyph_scale : 1.0f;
                FT_Face face = (cmd.font_bold && ft_bold_) ? ft_bold_ : ft_reg_;
                if (!face) continue;
                FT_Set_Pixel_Sizes(face, 0, px);
                float base_y = std::round(pr.y + static_cast<float>(face->ascender) * gs);
                float pen_x = std::round(pr.x);
                auto fg = to_f4(cmd.fill_color, op);
                uint32_t fv = static_cast<uint32_t>(verts_.size());
                for (const auto& gq : cmd.glyphs) {
                    const auto* gi = get_or_raster_glyph(gq.codepoint, px, cmd.font_bold);
                    if (!gi) continue;
                    if (gi->gw > 0 && gi->gh > 0) {
                        float gx = std::round(pen_x + gi->bearing_x * gs);
                        float gy = std::round(base_y - gi->bearing_y * gs);
                        emit_quad(gx, gy,
                                  gi->gw * gs, gi->gh * gs, gi->u0, gi->v0, gi->u1, gi->v1,
                                  fg, fg, zc, 0, 0, 2.0f);
                    }
                    pen_x += gi->advance_x * gs;
                }
                push_step(true, fv);
            } else if (cmd.type == DrawCommandType::VectorIcon) {
                auto prims = vendor::lucide::get_primitives(static_cast<vendor::lucide::LucideId>(cmd.icon_id));
                if (prims.empty()) continue;
                float sx = pr.w / 24.0f, sy = pr.h / 24.0f, unit = std::min(sx, sy);
                float sw = std::max(1.2f, cmd.stroke_width * unit);
                auto fg = to_f4(cmd.fill_color, op);
                uint32_t fv = static_cast<uint32_t>(verts_.size());
                const bool has_rot = std::abs(cmd.icon_rotation) > 1e-4f;
                const float rc = has_rot ? std::cos(cmd.icon_rotation) : 1.0f;
                const float rs = has_rot ? std::sin(cmd.icon_rotation) : 0.0f;
                auto rot_pt = [&](float lx, float ly, float& ox, float& oy) {
                    if (!has_rot) { ox = pr.x + lx * sx; oy = pr.y + ly * sy; return; }
                    float dx = lx - 12.0f, dy = ly - 12.0f;
                    ox = pr.x + (12.0f + dx * rc - dy * rs) * sx;
                    oy = pr.y + (12.0f + dx * rs + dy * rc) * sy;
                };
                for (const auto& p : prims) {
                    if (p.kind == vendor::lucide::PrimitiveKind::Line) {
                        float ax, ay, bx, by;
                        rot_pt(p.x1, p.y1, ax, ay);
                        rot_pt(p.x2, p.y2, bx, by);
                        emit_capsule(ax, ay, bx, by, sw, fg);
                    } else if (p.kind == vendor::lucide::PrimitiveKind::Circle) {
                        float cx = pr.x + p.x1 * sx, cy = pr.y + p.y1 * sy, rad = p.x2 * unit + sw * 0.5f;
                        emit_quad(cx - rad, cy - rad, rad * 2, rad * 2, 0, 0, 1, 1, zc, zc, fg, rad, sw, 0.0f);
                    } else if (p.kind == vendor::lucide::PrimitiveKind::RoundedRect) {
                        emit_quad(pr.x + p.x1 * sx - sw * 0.5f, pr.y + p.y1 * sy - sw * 0.5f,
                                  p.x2 * sx + sw, p.y2 * sy + sw, 0, 0, 1, 1, zc, zc, fg, p.r * unit + sw * 0.5f, sw, 0.0f);
                    }
                }
                push_step(false, fv);
            }
        }
    }

    DesktopPlatform& platform_;
    const DesktopWindow* window_ = nullptr;
    bool ready_ = false;
    float dpr_ = 1.0f;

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

    FT_Library ft_lib_ = nullptr;
    FT_Face ft_reg_ = nullptr;
    FT_Face ft_bold_ = nullptr;
    std::vector<uint8_t> atlas_cpu_;
    std::unordered_map<DeskGlyphKey, DeskGlyphInfo, DeskGlyphKeyHash> glyph_cache_;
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
    uint32_t shelf_x_ = 2, shelf_y_ = 2, shelf_row_h_ = 0;
    bool atlas_dirty_ = true;

    std::vector<DeskUiVertex> verts_;
    std::vector<Step> steps_;
};

} // namespace

std::unique_ptr<DesktopRendererSurface> create_vulkan_desktop_renderer(DesktopPlatform& platform) {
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
