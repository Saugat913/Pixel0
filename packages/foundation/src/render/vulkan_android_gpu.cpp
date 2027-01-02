#if defined(__ANDROID__)

#define VK_USE_PLATFORM_ANDROID_KHR 1
#include "vulkan_android_gpu.hpp"

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#define VK_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "PixelZeroVulkan", __VA_ARGS__)
#define VK_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "PixelZeroVulkan", __VA_ARGS__)

namespace pixelzero::render {

namespace {

struct UiPushConstants {
    float viewport[2];
};

using LiquidGlassPC = LiquidGlassUniforms;

struct GpuImageTex {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorSet desc = VK_NULL_HANDLE;
    VkPipeline custom_pipe = VK_NULL_HANDLE;
    VkPipelineLayout custom_pipe_layout = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
    uint64_t last_used_frame = 0;
};

struct PendingUpload {
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    VkImage dst_img = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
};

} // namespace

struct VulkanAndroidGpu::Impl {
    static constexpr uint32_t kAtlasSize = 2048;
    static constexpr size_t kMaxFrames = 3;
    static constexpr size_t kMaxImageTextures = 256;
    static constexpr size_t kMaxComplexTextTextures = 256;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys_dev = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;

    VkDescriptorSetLayout desc_layout = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;

    // White 1x1 RGBA8 texture & R8 2048x2048 Glyph Atlas
    VkImage white_img = VK_NULL_HANDLE;
    VkDeviceMemory white_mem = VK_NULL_HANDLE;
    VkImageView white_view = VK_NULL_HANDLE;
    VkDescriptorSet white_desc = VK_NULL_HANDLE;

    VkImage atlas_img = VK_NULL_HANDLE;
    VkDeviceMemory atlas_mem = VK_NULL_HANDLE;
    VkImageView atlas_view = VK_NULL_HANDLE;
    VkDescriptorSet atlas_desc = VK_NULL_HANDLE;
    VkBuffer atlas_staging = VK_NULL_HANDLE;
    VkDeviceMemory atlas_staging_mem = VK_NULL_HANDLE;
    void* atlas_mapped = nullptr;
    GpuGlyphAtlas atlas;
    std::unordered_map<std::string, GpuImageTex> image_cache;
    std::unordered_map<std::string, GpuImageTex> complex_text_cache;
    struct PendingVideoUpload {
        bool valid = false;
        VkBuffer staging_buf = VK_NULL_HANDLE;
        VkImage dst_img = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    std::array<GpuImageTex, kMaxFrames> video_tex{};
    std::array<VkBuffer, kMaxFrames> video_staging{};
    std::array<VkDeviceMemory, kMaxFrames> video_staging_mem{};
    std::array<void*, kMaxFrames> video_staging_mapped{};
    std::array<VkDeviceSize, kMaxFrames> video_staging_cap{};
    size_t last_video_slot = 0;
    uint64_t video_tex_seq = 0;
    std::vector<uint8_t> video_scratch_rgba;
    // Zero-copy Android AHardwareBuffer -> Vulkan YCbCr video import (1080p60 / 4K60, zero CPU copies!)
    struct YcbcrPipeline {
        VkSamplerYcbcrConversion conv = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout desc_layout = VK_NULL_HANDLE;
        VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    bool ahb_video_supported = false;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID pfn_get_ahb_props = nullptr;
    PFN_vkCreateSamplerYcbcrConversion pfn_create_ycbcr = nullptr;
    PFN_vkDestroySamplerYcbcrConversion pfn_destroy_ycbcr = nullptr;
    std::unordered_map<uint64_t, YcbcrPipeline> ycbcr_pipes;
    std::array<GpuImageTex, kMaxFrames> ahb_tex{};
    std::array<std::shared_ptr<void>, kMaxFrames> ahb_handles{};
    size_t last_ahb_slot = 0;
    uint64_t ahb_video_seq = 0;
    VkImage pending_ahb_barrier_img = VK_NULL_HANDLE;

    PendingVideoUpload pending_video_upload{};
    std::vector<PendingUpload> pending_uploads;
    uint32_t uploads_this_frame = 0;
    uint64_t frame_counter = 0;

    VkBuffer quad_ibo = VK_NULL_HANDLE;
    VkDeviceMemory quad_ibo_mem = VK_NULL_HANDLE;
    size_t quad_ibo_quad_cap = 0;

    // Persistent per-frame compiled geometry buffer (shared vulkan_common compiler)
    CompiledFrame compiled_frame;
    uint32_t configured_hz = 0;

    // Surface & Swapchain
    ANativeWindow* native_win = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent2D swap_extent{0, 0};
    bool supports_transfer_src = false;
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkFramebuffer> framebuffers;

    VkRenderPass clear_pass = VK_NULL_HANDLE;
    VkRenderPass load_pass = VK_NULL_HANDLE;
    VkPipelineLayout ui_layout = VK_NULL_HANDLE;
    VkPipeline ui_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout glass_layout = VK_NULL_HANDLE;
    VkPipeline glass_pipeline = VK_NULL_HANDLE;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;

    struct FrameSync {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore img_avail = VK_NULL_HANDLE;
        VkSemaphore render_done = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkBuffer vbo = VK_NULL_HANDLE;
        VkDeviceMemory vbo_mem = VK_NULL_HANDLE;
        void* vbo_mapped = nullptr;
        size_t vbo_cap = 0;
        VkImage backdrop_img = VK_NULL_HANDLE;
        VkDeviceMemory backdrop_mem = VK_NULL_HANDLE;
        VkImageView backdrop_view = VK_NULL_HANDLE;
        VkDescriptorSet backdrop_desc = VK_NULL_HANDLE;
        bool backdrop_valid = false;
        uint64_t backdrop_gen = 0;
        std::vector<VkBuffer> retired_buffers;
        std::vector<VkDeviceMemory> retired_memories;
        std::vector<VkImage> retired_images;
        std::vector<VkImageView> retired_views;
        std::vector<VkDescriptorSet> retired_descs;
        std::vector<std::shared_ptr<void>> retired_gpu_handles;
    };
    std::array<FrameSync, kMaxFrames> frames{};
    size_t frame_idx = 0;

    void drain_retired(FrameSync& f) {
        for (auto ds : f.retired_descs) {
            if (ds) vkFreeDescriptorSets(device, desc_pool, 1, &ds);
        }
        f.retired_descs.clear();
        for (auto iv : f.retired_views) {
            if (iv) vkDestroyImageView(device, iv, nullptr);
        }
        f.retired_views.clear();
        for (auto img : f.retired_images) {
            if (img) vkDestroyImage(device, img, nullptr);
        }
        f.retired_images.clear();
        for (auto buf : f.retired_buffers) {
            if (buf) vkDestroyBuffer(device, buf, nullptr);
        }
        f.retired_buffers.clear();
        for (auto mem : f.retired_memories) {
            if (mem) vkFreeMemory(device, mem, nullptr);
        }
        f.retired_memories.clear();
        // Release AHardwareBuffer handles strictly AFTER their VkDeviceMemory is freed
        f.retired_gpu_handles.clear();
    }

    void ensure_quad_ibo(size_t quad_count, FrameSync* retire_slot = nullptr) {
        if (quad_count <= quad_ibo_quad_cap && quad_ibo != VK_NULL_HANDLE) return;
        size_t new_cap = std::max<size_t>(16384, std::max(quad_count * 2, quad_ibo_quad_cap * 2));
        if (quad_ibo != VK_NULL_HANDLE) {
            if (retire_slot) {
                retire_slot->retired_buffers.push_back(quad_ibo);
                retire_slot->retired_memories.push_back(quad_ibo_mem);
            } else {
                vkDestroyBuffer(device, quad_ibo, nullptr);
                vkFreeMemory(device, quad_ibo_mem, nullptr);
            }
            quad_ibo = VK_NULL_HANDLE;
            quad_ibo_mem = VK_NULL_HANDLE;
        }
        VkDeviceSize byte_sz = static_cast<VkDeviceSize>(new_cap) * 6 * sizeof(uint32_t);
        if (!create_buffer(byte_sz, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           quad_ibo, quad_ibo_mem)) {
            return;
        }
        void* ptr = nullptr;
        vkMapMemory(device, quad_ibo_mem, 0, byte_sz, 0, &ptr);
        auto* idx = static_cast<uint32_t*>(ptr);
        for (size_t q = 0; q < new_cap; ++q) {
            uint32_t base = static_cast<uint32_t>(q * 4);
            idx[q * 6 + 0] = base + 0;
            idx[q * 6 + 1] = base + 1;
            idx[q * 6 + 2] = base + 2;
            idx[q * 6 + 3] = base + 0;
            idx[q * 6 + 4] = base + 2;
            idx[q * 6 + 5] = base + 3;
        }
        vkUnmapMemory(device, quad_ibo_mem);
        quad_ibo_quad_cap = new_cap;
    }

    void retire_texture(const GpuImageTex& t) {
        auto& f = frames[frame_idx];
        if (t.desc) f.retired_descs.push_back(t.desc);
        if (t.view) f.retired_views.push_back(t.view);
        if (t.img)  f.retired_images.push_back(t.img);
        if (t.mem)  f.retired_memories.push_back(t.mem);
    }

    void evict_lru_if_needed(std::unordered_map<std::string, GpuImageTex>& cache, size_t max_entries) {
        while (cache.size() >= max_entries) {
            auto victim = cache.end();
            uint64_t oldest = UINT64_MAX;
            for (auto it = cache.begin(); it != cache.end(); ++it) {
                // Never evict a texture already referenced in the current frame
                if (it->second.last_used_frame < frame_counter && it->second.last_used_frame < oldest) {
                    oldest = it->second.last_used_frame;
                    victim = it;
                }
            }
            if (victim == cache.end()) break;
            retire_texture(victim->second);
            cache.erase(victim);
        }
    }

    uint32_t target_w = 0;
    uint32_t target_h = 0;
    float dpr = 1.0f;
    bool device_ready = false;
    bool swapchain_ready = false;
    bool swapchain_dirty = false;
    uint32_t last_glass_passes = 0;
    uint64_t backdrop_generation = 0;

    uint32_t find_mem_type(uint32_t type_bits, VkMemoryPropertyFlags props) {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(phys_dev, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) {
                return i;
            }
        }
        return 0;
    }

    bool create_buffer(VkDeviceSize sz, VkBufferUsageFlags usage, VkMemoryPropertyFlags props,
                       VkBuffer& out_buf, VkDeviceMemory& out_mem) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = sz;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bci, nullptr, &out_buf) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, out_buf, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, props);
        if (vkAllocateMemory(device, &mai, nullptr, &out_mem) != VK_SUCCESS) return false;
        vkBindBufferMemory(device, out_buf, out_mem, 0);
        return true;
    }

    bool create_image_2d(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                         VkImage& out_img, VkDeviceMemory& out_mem, VkImageView& out_view) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {w, h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device, &ici, nullptr, &out_img) != VK_SUCCESS) return false;

        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(device, out_img, &mr);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(device, &mai, nullptr, &out_mem) != VK_SUCCESS) return false;
        vkBindImageMemory(device, out_img, out_mem, 0);

        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = out_img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = fmt;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        return vkCreateImageView(device, &ivci, nullptr, &out_view) == VK_SUCCESS;
    }

    VkDescriptorSet alloc_texture_desc(VkImageView view) {
        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = desc_pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &desc_layout;
        if (vkAllocateDescriptorSets(device, &dsai, &ds) != VK_SUCCESS) return VK_NULL_HANDLE;

        VkDescriptorImageInfo dii{};
        dii.sampler = sampler;
        dii.imageView = view;
        dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wds.dstSet = ds;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds.pImageInfo = &dii;
        vkUpdateDescriptorSets(device, 1, &wds, 0, nullptr);
        return ds;
    }

    void record_upload_image(VkCommandBuffer cmd, VkBuffer src_buf, VkImage dst_img, uint32_t w, uint32_t h) {
        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.srcAccessMask = 0;
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.image = dst_img;
        b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b1);

        VkBufferImageCopy bic{};
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd, src_buf, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b2);
    }

    // Partial row-band upload for the R8 glyph atlas (uploads only modified rows instead of full 4 MiB!)
    void record_upload_atlas_band(VkCommandBuffer cmd, VkBuffer src_buf, VkImage dst_img,
                                  VkDeviceSize buf_offset, uint32_t y_offset, uint32_t w, uint32_t h,
                                  bool full_reset) {
        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.srcAccessMask = full_reset ? 0 : VK_ACCESS_SHADER_READ_BIT;
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b1.oldLayout = full_reset ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.image = dst_img;
        b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd,
                             full_reset ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b1);

        VkBufferImageCopy bic{};
        bic.bufferOffset = buf_offset;
        bic.bufferRowLength = w;
        bic.bufferImageHeight = h;
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageOffset = {0, static_cast<int32_t>(y_offset), 0};
        bic.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd, src_buf, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b2);
    }

    bool init_device() {
#if !defined(PIXELZERO_HAS_AOT_SPIRV) || !PIXELZERO_HAS_AOT_SPIRV
        return false;
#else
        if (device_ready) return true;

        (void)atlas.initialize();

        VkApplicationInfo app_info{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app_info.pApplicationName = "PixelZero";
        app_info.apiVersion = VK_API_VERSION_1_1;

        const char* inst_exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app_info;
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = inst_exts;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
            VK_LOGE("vkCreateInstance failed");
            return false;
        }

        uint32_t dev_count = 0;
        vkEnumeratePhysicalDevices(instance, &dev_count, nullptr);
        if (dev_count == 0) return false;
        std::vector<VkPhysicalDevice> devs(dev_count);
        vkEnumeratePhysicalDevices(instance, &dev_count, devs.data());
        phys_dev = devs[0];

        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qf_count, qfs.data());
        for (uint32_t i = 0; i < qf_count; ++i) {
            if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { queue_family = i; break; }
        }

        float q_prio = 1.0f;
        VkDeviceQueueCreateInfo dqci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        dqci.queueFamilyIndex = queue_family;
        dqci.queueCount = 1;
        dqci.pQueuePriorities = &q_prio;

        uint32_t ext_count = 0;
        vkEnumerateDeviceExtensionProperties(phys_dev, nullptr, &ext_count, nullptr);
        std::vector<VkExtensionProperties> avail_exts(ext_count);
        if (ext_count > 0) vkEnumerateDeviceExtensionProperties(phys_dev, nullptr, &ext_count, avail_exts.data());
        auto has_dev_ext = [&](const char* name) {
            for (const auto& e : avail_exts) {
                if (std::strcmp(e.extensionName, name) == 0) return true;
            }
            return false;
        };

        std::vector<const char*> dev_exts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        const bool has_ahb_ext = has_dev_ext(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
        if (has_ahb_ext) {
            dev_exts.push_back(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
            if (has_dev_ext(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) {
                dev_exts.push_back(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
            }
        }

        VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr_feats{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
        VkPhysicalDeviceFeatures2 feats2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        feats2.pNext = &ycbcr_feats;
        auto pfn_get_feats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2"));
        if (pfn_get_feats2) {
            pfn_get_feats2(phys_dev, &feats2);
        }
        const bool enable_ycbcr = has_ahb_ext && (ycbcr_feats.samplerYcbcrConversion == VK_TRUE);

        VkPhysicalDeviceSamplerYcbcrConversionFeatures enabled_ycbcr{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
        enabled_ycbcr.samplerYcbcrConversion = enable_ycbcr ? VK_TRUE : VK_FALSE;

        VkPhysicalDeviceFeatures feats{};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.pNext = enable_ycbcr ? &enabled_ycbcr : nullptr;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &dqci;
        dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
        dci.ppEnabledExtensionNames = dev_exts.data();
        dci.pEnabledFeatures = &feats;
        if (vkCreateDevice(phys_dev, &dci, nullptr, &device) != VK_SUCCESS) {
            VK_LOGE("vkCreateDevice failed");
            return false;
        }
        vkGetDeviceQueue(device, queue_family, 0, &queue);

        if (has_ahb_ext) {
            pfn_get_ahb_props = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
                vkGetDeviceProcAddr(device, "vkGetAndroidHardwareBufferPropertiesANDROID"));
            pfn_create_ycbcr = reinterpret_cast<PFN_vkCreateSamplerYcbcrConversion>(
                vkGetDeviceProcAddr(device, "vkCreateSamplerYcbcrConversion"));
            pfn_destroy_ycbcr = reinterpret_cast<PFN_vkDestroySamplerYcbcrConversion>(
                vkGetDeviceProcAddr(device, "vkDestroySamplerYcbcrConversion"));
            ahb_video_supported = (pfn_get_ahb_props != nullptr && pfn_create_ycbcr != nullptr);
            VK_LOGI("Vulkan AHardwareBuffer zero-copy video: %s (ycbcr=%d)",
                    ahb_video_supported ? "ENABLED" : "disabled", enable_ycbcr ? 1 : 0);
        }

        VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = queue_family;
        vkCreateCommandPool(device, &cpci, nullptr, &cmd_pool);

        VkDescriptorSetLayoutBinding bind{};
        bind.binding = 0;
        bind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bind.descriptorCount = 1;
        bind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 1;
        dslci.pBindings = &bind;
        vkCreateDescriptorSetLayout(device, &dslci, nullptr, &desc_layout);

        VkDescriptorPoolSize dps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets = 1024;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &dps;
        vkCreateDescriptorPool(device, &dpci, nullptr, &desc_pool);

        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(device, &sci, nullptr, &sampler);

        // 1) White 1x1 texture
        create_image_2d(1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        white_img, white_mem, white_view);
        white_desc = alloc_texture_desc(white_view);

        VkBuffer wbuf = VK_NULL_HANDLE;
        VkDeviceMemory wmem = VK_NULL_HANDLE;
        create_buffer(4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, wbuf, wmem);
        void* wptr = nullptr;
        vkMapMemory(device, wmem, 0, 4, 0, &wptr);
        uint32_t white_px = 0xFFFFFFFFu;
        std::memcpy(wptr, &white_px, 4);
        vkUnmapMemory(device, wmem);

        // 2) R8 2048x2048 Glyph Atlas
        create_image_2d(kAtlasSize, kAtlasSize, VK_FORMAT_R8_UNORM,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        atlas_img, atlas_mem, atlas_view);
        atlas_desc = alloc_texture_desc(atlas_view);
        create_buffer(static_cast<VkDeviceSize>(kAtlasSize) * kAtlasSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      atlas_staging, atlas_staging_mem);
        vkMapMemory(device, atlas_staging_mem, 0, static_cast<VkDeviceSize>(kAtlasSize) * kAtlasSize, 0, &atlas_mapped);

        // Upload initial white + empty atlas
        VkCommandBuffer init_cmd = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        vkAllocateCommandBuffers(device, &cbai, &init_cmd);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(init_cmd, &cbbi);
        record_upload_image(init_cmd, wbuf, white_img, 1, 1);
        record_upload_image(init_cmd, atlas_staging, atlas_img, kAtlasSize, kAtlasSize);
        vkEndCommandBuffer(init_cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &init_cmd;
        vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue);
        vkFreeCommandBuffers(device, cmd_pool, 1, &init_cmd);
        vkDestroyBuffer(device, wbuf, nullptr);
        vkFreeMemory(device, wmem, nullptr);
        atlas.clear_dirty();

        // 3) Shared reusable quad index buffer (4 vertices per quad -> 33% less VBO bandwidth!)
        ensure_quad_ibo(16384);

        // 4) Per-frame command buffers, sync, and VBOs
        for (auto& f : frames) {
            vkAllocateCommandBuffers(device, &cbai, &f.cmd);
            VkSemaphoreCreateInfo sem_ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            vkCreateSemaphore(device, &sem_ci, nullptr, &f.img_avail);
            vkCreateSemaphore(device, &sem_ci, nullptr, &f.render_done);
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence(device, &fci, nullptr, &f.fence);
            f.vbo_cap = 32768;
            create_buffer(f.vbo_cap * sizeof(UiVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          f.vbo, f.vbo_mem);
            vkMapMemory(device, f.vbo_mem, 0, f.vbo_cap * sizeof(UiVertex), 0, &f.vbo_mapped);
        }

        device_ready = true;
        VK_LOGI("Vulkan 1.1 hardware GPU renderer initialized!");
        return true;
#endif
    }

    void cleanup_swapchain() {
        if (!device) return;
        vkDeviceWaitIdle(device);
        for (auto& f : frames) {
            if (f.backdrop_desc) { vkFreeDescriptorSets(device, desc_pool, 1, &f.backdrop_desc); f.backdrop_desc = VK_NULL_HANDLE; }
            if (f.backdrop_view) { vkDestroyImageView(device, f.backdrop_view, nullptr); f.backdrop_view = VK_NULL_HANDLE; }
            if (f.backdrop_img)  { vkDestroyImage(device, f.backdrop_img, nullptr); f.backdrop_img = VK_NULL_HANDLE; }
            if (f.backdrop_mem)  { vkFreeMemory(device, f.backdrop_mem, nullptr); f.backdrop_mem = VK_NULL_HANDLE; }
            f.backdrop_valid = false;
            f.backdrop_gen = 0;
        }

        if (ui_pipeline)    { vkDestroyPipeline(device, ui_pipeline, nullptr); ui_pipeline = VK_NULL_HANDLE; }
        if (ui_layout)      { vkDestroyPipelineLayout(device, ui_layout, nullptr); ui_layout = VK_NULL_HANDLE; }
        if (glass_pipeline) { vkDestroyPipeline(device, glass_pipeline, nullptr); glass_pipeline = VK_NULL_HANDLE; }
        if (glass_layout)   { vkDestroyPipelineLayout(device, glass_layout, nullptr); glass_layout = VK_NULL_HANDLE; }
        if (clear_pass)     { vkDestroyRenderPass(device, clear_pass, nullptr); clear_pass = VK_NULL_HANDLE; }
        if (load_pass)      { vkDestroyRenderPass(device, load_pass, nullptr); load_pass = VK_NULL_HANDLE; }

        for (auto fb : framebuffers) vkDestroyFramebuffer(device, fb, nullptr);
        framebuffers.clear();
        for (auto iv : swap_views) vkDestroyImageView(device, iv, nullptr);
        swap_views.clear();
        swap_images.clear();
        if (swapchain) { vkDestroySwapchainKHR(device, swapchain, nullptr); swapchain = VK_NULL_HANDLE; }
        swapchain_ready = false;
    }

    VkShaderModule make_shader(const uint32_t* code, size_t byte_len) {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = byte_len;
        smci.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        vkCreateShaderModule(device, &smci, nullptr, &mod);
        return mod;
    }

    bool build_swapchain() {
#if !defined(PIXELZERO_HAS_AOT_SPIRV) || !PIXELZERO_HAS_AOT_SPIRV
        return false;
#else
        cleanup_swapchain();
        if (!surface || target_w == 0 || target_h == 0) return false;

        VkBool32 present_ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(phys_dev, queue_family, surface, &present_ok);
        if (!present_ok) return false;

        VkSurfaceCapabilitiesKHR caps{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_dev, surface, &caps);

        uint32_t fmt_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev, surface, &fmt_count, nullptr);
        if (fmt_count == 0) return false;
        std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev, surface, &fmt_count, fmts.data());
        VkSurfaceFormatKHR chosen = fmts[0];
        for (const auto& f : fmts) {
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) {
                chosen = f; break;
            }
        }
        swap_format = chosen.format;

        swap_extent.width = std::clamp(target_w, caps.minImageExtent.width, caps.maxImageExtent.width);
        swap_extent.height = std::clamp(target_h, caps.minImageExtent.height, caps.maxImageExtent.height);

        uint32_t img_count = caps.minImageCount + 1;
        if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

        supports_transfer_src = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;

        VkCompositeAlphaFlagBitsKHR comp_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
            comp_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        }
        VkSurfaceTransformFlagBitsKHR pre_transform =
            (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                : caps.currentTransform;

        // Prefer MAILBOX for lowest latency without tearing; fall back to guaranteed FIFO
        VkPresentModeKHR chosen_present = VK_PRESENT_MODE_FIFO_KHR;
        uint32_t pm_count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(phys_dev, surface, &pm_count, nullptr);
        if (pm_count > 0) {
            std::vector<VkPresentModeKHR> pms(pm_count);
            vkGetPhysicalDeviceSurfacePresentModesKHR(phys_dev, surface, &pm_count, pms.data());
            for (auto pm : pms) {
                if (pm == VK_PRESENT_MODE_MAILBOX_KHR) {
                    chosen_present = VK_PRESENT_MODE_MAILBOX_KHR;
                    break;
                }
            }
        }

        VkSwapchainCreateInfoKHR swci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        swci.surface = surface;
        swci.minImageCount = img_count;
        swci.imageFormat = swap_format;
        swci.imageColorSpace = chosen.colorSpace;
        swci.imageExtent = swap_extent;
        swci.imageArrayLayers = 1;
        swci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                          (supports_transfer_src ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
        swci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        swci.preTransform = pre_transform;
        swci.compositeAlpha = comp_alpha;
        swci.presentMode = chosen_present;
        swci.clipped = VK_TRUE;
        if (vkCreateSwapchainKHR(device, &swci, nullptr, &swapchain) != VK_SUCCESS) {
            VK_LOGE("vkCreateSwapchainKHR failed");
            return false;
        }

        uint32_t actual_imgs = 0;
        vkGetSwapchainImagesKHR(device, swapchain, &actual_imgs, nullptr);
        swap_images.resize(actual_imgs);
        vkGetSwapchainImagesKHR(device, swapchain, &actual_imgs, swap_images.data());

        // Render passes: both leave finalLayout = COLOR_ATTACHMENT_OPTIMAL so backdrop copy works cleanly!
        auto make_rp = [&](VkAttachmentLoadOp load_op, VkImageLayout init_layout) {
            VkAttachmentDescription att{};
            att.format = swap_format;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = load_op;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = init_layout;
            att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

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
            VkRenderPass rp = VK_NULL_HANDLE;
            vkCreateRenderPass(device, &rpci, nullptr, &rp);
            return rp;
        };
        clear_pass = make_rp(VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED);
        load_pass  = make_rp(VK_ATTACHMENT_LOAD_OP_LOAD,  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

        swap_views.resize(actual_imgs);
        framebuffers.resize(actual_imgs);
        for (uint32_t i = 0; i < actual_imgs; ++i) {
            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = swap_images[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = swap_format;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(device, &ivci, nullptr, &swap_views[i]);

            VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbci.renderPass = clear_pass;
            fbci.attachmentCount = 1;
            fbci.pAttachments = &swap_views[i];
            fbci.width = swap_extent.width;
            fbci.height = swap_extent.height;
            fbci.layers = 1;
            vkCreateFramebuffer(device, &fbci, nullptr, &framebuffers[i]);
        }

        // Per-frame-in-flight Backdrop copy textures for Liquid Glass (eliminates Frame 0/1 race!)
        if (supports_transfer_src) {
            for (auto& f : frames) {
                create_image_2d(swap_extent.width, swap_extent.height, swap_format,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                f.backdrop_img, f.backdrop_mem, f.backdrop_view);
                f.backdrop_desc = alloc_texture_desc(f.backdrop_view);
                f.backdrop_valid = false;
            f.backdrop_gen = 0;
            }
        }

        // Build UI Quad Pipeline + Liquid Glass Pipeline from AOT glslc SPIR-V!
        auto ui_vs_spv = AotShaders::ui_quad_vert_spv();
        auto ui_fs_spv = AotShaders::ui_quad_frag_spv();
        auto lg_vs_spv = AotShaders::liquid_glass_vert_spv();
        auto lg_fs_spv = AotShaders::liquid_glass_frag_spv();
        if (ui_vs_spv.empty() || ui_fs_spv.empty() || lg_vs_spv.empty() || lg_fs_spv.empty()) return false;
        VkShaderModule ui_vs = make_shader(ui_vs_spv.data(), ui_vs_spv.size() * sizeof(uint32_t));
        VkShaderModule ui_fs = make_shader(ui_fs_spv.data(), ui_fs_spv.size() * sizeof(uint32_t));
        VkShaderModule lg_vs = make_shader(lg_vs_spv.data(), lg_vs_spv.size() * sizeof(uint32_t));
        VkShaderModule lg_fs = make_shader(lg_fs_spv.data(), lg_fs_spv.size() * sizeof(uint32_t));

        VkPushConstantRange ui_pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(UiPushConstants)};
        VkPipelineLayoutCreateInfo ui_plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ui_plci.setLayoutCount = 1;
        ui_plci.pSetLayouts = &desc_layout;
        ui_plci.pushConstantRangeCount = 1;
        ui_plci.pPushConstantRanges = &ui_pcr;
        vkCreatePipelineLayout(device, &ui_plci, nullptr, &ui_layout);

        VkPushConstantRange lg_pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(LiquidGlassPC)};
        VkPipelineLayoutCreateInfo lg_plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        lg_plci.setLayoutCount = 1;
        lg_plci.pSetLayouts = &desc_layout;
        lg_plci.pushConstantRangeCount = 1;
        lg_plci.pPushConstantRanges = &lg_pcr;
        vkCreatePipelineLayout(device, &lg_plci, nullptr, &glass_layout);

        VkVertexInputBindingDescription vib{0, sizeof(UiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[7] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, pos)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, local_pos)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, half_size)},
            {3, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, uv)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, color)},
            {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, border_col)},
            {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, params)},
        };

        VkPipelineVertexInputStateCreateInfo ui_vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        ui_vi.vertexBindingDescriptionCount = 1;
        ui_vi.pVertexBindingDescriptions = &vib;
        ui_vi.vertexAttributeDescriptionCount = 7;
        ui_vi.pVertexAttributeDescriptions = attrs;

        VkPipelineVertexInputStateCreateInfo empty_vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};

        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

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
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;

        VkDynamicState dyns[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyns;

        if (pipeline_cache == VK_NULL_HANDLE) {
            VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
            (void)vkCreatePipelineCache(device, &pcci, nullptr, &pipeline_cache);
        }

        auto build_pipe = [&](VkShaderModule vs, VkShaderModule fs, const VkPipelineVertexInputStateCreateInfo* vi, VkPipelineLayout layout) {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
            VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gpci.stageCount = 2;
            gpci.pStages = stages;
            gpci.pVertexInputState = vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vp;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &ds;
            gpci.layout = layout;
            gpci.renderPass = clear_pass;
            VkPipeline out = VK_NULL_HANDLE;
            vkCreateGraphicsPipelines(device, pipeline_cache, 1, &gpci, nullptr, &out);
            return out;
        };

        ui_pipeline = build_pipe(ui_vs, ui_fs, &ui_vi, ui_layout);
        glass_pipeline = build_pipe(lg_vs, lg_fs, &empty_vi, glass_layout);

        vkDestroyShaderModule(device, ui_vs, nullptr);
        vkDestroyShaderModule(device, ui_fs, nullptr);
        vkDestroyShaderModule(device, lg_vs, nullptr);
        vkDestroyShaderModule(device, lg_fs, nullptr);

        // Impeller-style shader/atlas warmup compilation before first visible frame
        {
            FrameSnapshot warmup = build_shader_warmup_snapshot(64, 64);
            FrameCompilerCallbacks cbs{};
            cbs.enable_glass_steps = true;
            CompiledFrame wframe{};
            compile_frame_snapshot(warmup, 64, 64, 1.0f, QuadTopology::Indexed4, atlas, cbs, wframe);
        }

        swapchain_ready = (ui_pipeline != VK_NULL_HANDLE && glass_pipeline != VK_NULL_HANDLE);
        VK_LOGI("Vulkan swapchain ready: %ux%u (dpr=%.2f, transferSrc=%d)",
                swap_extent.width, swap_extent.height, dpr, supports_transfer_src ? 1 : 0);
        return swapchain_ready;
#endif
    }

    const YcbcrPipeline* get_or_create_ycbcr_pipeline(const VkAndroidHardwareBufferFormatPropertiesANDROID& fp) {
        if (fp.externalFormat == 0 || clear_pass == VK_NULL_HANDLE) return nullptr;
        if (auto it = ycbcr_pipes.find(fp.externalFormat); it != ycbcr_pipes.end()) {
            return &it->second;
        }
#if !defined(PIXELZERO_HAS_AOT_SPIRV) || !PIXELZERO_HAS_AOT_SPIRV
        return nullptr;
#else
        YcbcrPipeline yp{};
        VkExternalFormatANDROID ext_fmt{VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID};
        ext_fmt.externalFormat = fp.externalFormat;

        VkSamplerYcbcrConversionCreateInfo yci{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO};
        yci.pNext = &ext_fmt;
        yci.format = VK_FORMAT_UNDEFINED;
        yci.ycbcrModel = fp.suggestedYcbcrModel;
        yci.ycbcrRange = fp.suggestedYcbcrRange;
        yci.components = fp.samplerYcbcrConversionComponents;
        yci.xChromaOffset = fp.suggestedXChromaOffset;
        yci.yChromaOffset = fp.suggestedYChromaOffset;
        yci.chromaFilter = VK_FILTER_LINEAR;
        yci.forceExplicitReconstruction = VK_FALSE;
        if (!pfn_create_ycbcr || pfn_create_ycbcr(device, &yci, nullptr, &yp.conv) != VK_SUCCESS) {
            return nullptr;
        }

        VkSamplerYcbcrConversionInfo yinfo{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO};
        yinfo.conversion = yp.conv;

        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.pNext = &yinfo;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.unnormalizedCoordinates = VK_FALSE;
        if (vkCreateSampler(device, &sci, nullptr, &yp.sampler) != VK_SUCCESS) {
            if (pfn_destroy_ycbcr) pfn_destroy_ycbcr(device, yp.conv, nullptr);
            return nullptr;
        }

        VkDescriptorSetLayoutBinding bind{};
        bind.binding = 0;
        bind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bind.descriptorCount = 1;
        bind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bind.pImmutableSamplers = &yp.sampler;
        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 1;
        dslci.pBindings = &bind;
        if (vkCreateDescriptorSetLayout(device, &dslci, nullptr, &yp.desc_layout) != VK_SUCCESS) {
            vkDestroySampler(device, yp.sampler, nullptr);
            if (pfn_destroy_ycbcr) pfn_destroy_ycbcr(device, yp.conv, nullptr);
            return nullptr;
        }

        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(UiPushConstants)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &yp.desc_layout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(device, &plci, nullptr, &yp.pipe_layout) != VK_SUCCESS) {
            vkDestroyDescriptorSetLayout(device, yp.desc_layout, nullptr);
            vkDestroySampler(device, yp.sampler, nullptr);
            if (pfn_destroy_ycbcr) pfn_destroy_ycbcr(device, yp.conv, nullptr);
            return nullptr;
        }

        auto mk_mod = [&](const uint32_t* words, size_t n) {
            VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            smci.codeSize = n * sizeof(uint32_t);
            smci.pCode = words;
            VkShaderModule m = VK_NULL_HANDLE;
            vkCreateShaderModule(device, &smci, nullptr, &m);
            return m;
        };
        auto ui_vs_spv = AotShaders::ui_quad_vert_spv();
        auto ui_fs_spv = AotShaders::ui_quad_frag_spv();
        VkShaderModule vs = mk_mod(ui_vs_spv.data(), ui_vs_spv.size());
        VkShaderModule fs = mk_mod(ui_fs_spv.data(), ui_fs_spv.size());

        VkVertexInputBindingDescription vib{0, sizeof(UiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[7] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, pos)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, local_pos)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, half_size)},
            {3, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(UiVertex, uv)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, color)},
            {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, border_col)},
            {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(UiVertex, params)},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vib;
        vi.vertexAttributeDescriptionCount = 7; vi.pVertexAttributeDescriptions = attrs;
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1; vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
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
        VkDynamicState dyns[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2; ds.pDynamicStates = dyns;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
        VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gpci.stageCount = 2; gpci.pStages = stages;
        gpci.pVertexInputState = &vi; gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp; gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms; gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &ds; gpci.layout = yp.pipe_layout;
        gpci.renderPass = clear_pass;
        vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, nullptr, &yp.pipeline);
        vkDestroyShaderModule(device, vs, nullptr);
        vkDestroyShaderModule(device, fs, nullptr);
        if (yp.pipeline == VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device, yp.pipe_layout, nullptr);
            vkDestroyDescriptorSetLayout(device, yp.desc_layout, nullptr);
            vkDestroySampler(device, yp.sampler, nullptr);
            if (pfn_destroy_ycbcr) pfn_destroy_ycbcr(device, yp.conv, nullptr);
            return nullptr;
        }
        auto [ins, _] = ycbcr_pipes.emplace(fp.externalFormat, yp);
        return &ins->second;
#endif
    }

    const GpuImageTex* get_or_upload_image(const std::string& path) {
        if (path.empty()) return nullptr;
        if (path == VideoPlayer::kTextureUri) {
            // 1) True Zero-Copy AHardwareBuffer -> Vulkan VkImage import (zero CPU copies, native 1080p60/4K60!)
            if (ahb_video_supported && pfn_get_ahb_props) {
                uint64_t new_seq = 0;
                uint32_t vw = 0, vh = 0;
                std::shared_ptr<void> new_ahb;
                if (VideoPlayer::instance().peek_gpu_frame_if_newer(ahb_video_seq, new_seq, vw, vh, new_ahb) && new_ahb) {
                    auto* ahb = static_cast<AHardwareBuffer*>(new_ahb.get());
                    VkAndroidHardwareBufferFormatPropertiesANDROID fp{
                        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
                    VkAndroidHardwareBufferPropertiesANDROID props{
                        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
                    props.pNext = &fp;
                    if (pfn_get_ahb_props(device, ahb, &props) == VK_SUCCESS) {
                        const bool is_ext = (fp.format == VK_FORMAT_UNDEFINED && fp.externalFormat != 0);
                        const YcbcrPipeline* yp = is_ext ? get_or_create_ycbcr_pipeline(fp) : nullptr;
                        if (!is_ext || yp != nullptr) {
                            VkExternalMemoryImageCreateInfo emici{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
                            emici.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
                            VkExternalFormatANDROID ext_fmt{VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID};
                            ext_fmt.externalFormat = fp.externalFormat;
                            if (is_ext) emici.pNext = &ext_fmt;

                            AHardwareBuffer_Desc desc{};
                            AHardwareBuffer_describe(ahb, &desc);
                            uint32_t iw = desc.width > 0 ? desc.width : vw;
                            uint32_t ih = desc.height > 0 ? desc.height : vh;

                            VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                            ici.pNext = &emici;
                            ici.imageType = VK_IMAGE_TYPE_2D;
                            ici.format = is_ext ? VK_FORMAT_UNDEFINED : fp.format;
                            ici.extent = {iw, ih, 1};
                            ici.mipLevels = 1;
                            ici.arrayLayers = 1;
                            ici.samples = VK_SAMPLE_COUNT_1_BIT;
                            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                            ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
                            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

                            VkImage img = VK_NULL_HANDLE;
                            if (vkCreateImage(device, &ici, nullptr, &img) == VK_SUCCESS) {
                                VkImportAndroidHardwareBufferInfoANDROID imp{
                                    VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
                                imp.buffer = ahb;
                                VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
                                ded.pNext = &imp;
                                ded.image = img;
                                VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                                mai.pNext = &ded;
                                mai.allocationSize = props.allocationSize;
                                mai.memoryTypeIndex = find_mem_type(props.memoryTypeBits, 0);

                                VkDeviceMemory mem = VK_NULL_HANDLE;
                                if (vkAllocateMemory(device, &mai, nullptr, &mem) == VK_SUCCESS &&
                                    vkBindImageMemory(device, img, mem, 0) == VK_SUCCESS) {
                                    VkSamplerYcbcrConversionInfo yinfo{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO};
                                    yinfo.conversion = is_ext ? yp->conv : VK_NULL_HANDLE;
                                    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                                    ivci.pNext = is_ext ? &yinfo : nullptr;
                                    ivci.image = img;
                                    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                                    ivci.format = is_ext ? VK_FORMAT_UNDEFINED : fp.format;
                                    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                                    VkImageView iv = VK_NULL_HANDLE;
                                    if (vkCreateImageView(device, &ivci, nullptr, &iv) == VK_SUCCESS) {
                                        VkDescriptorSet ds = VK_NULL_HANDLE;
                                        VkDescriptorSetLayout dsl = is_ext ? yp->desc_layout : desc_layout;
                                        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                                        dsai.descriptorPool = desc_pool;
                                        dsai.descriptorSetCount = 1;
                                        dsai.pSetLayouts = &dsl;
                                        if (vkAllocateDescriptorSets(device, &dsai, &ds) == VK_SUCCESS) {
                                            VkDescriptorImageInfo dii{};
                                            dii.sampler = is_ext ? VK_NULL_HANDLE : sampler;
                                            dii.imageView = iv;
                                            dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                                            VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                                            wds.dstSet = ds; wds.dstBinding = 0; wds.descriptorCount = 1;
                                            wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                                            wds.pImageInfo = &dii;
                                            vkUpdateDescriptorSets(device, 1, &wds, 0, nullptr);

                                            const size_t slot = frame_idx;
                                            if (ahb_tex[slot].img != VK_NULL_HANDLE) {
                                                retire_texture(ahb_tex[slot]);
                                            }
                                            if (ahb_handles[slot]) {
                                                frames[slot].retired_gpu_handles.push_back(std::move(ahb_handles[slot]));
                                            }
                                            ahb_tex[slot] = GpuImageTex{
                                                img, mem, iv, ds,
                                                is_ext ? yp->pipeline : VK_NULL_HANDLE,
                                                is_ext ? yp->pipe_layout : VK_NULL_HANDLE,
                                                vw, vh, 0.0f, 0.0f,
                                                std::min(1.0f, static_cast<float>(vw) / static_cast<float>(std::max(1u, iw))),
                                                std::min(1.0f, static_cast<float>(vh) / static_cast<float>(std::max(1u, ih))),
                                                frame_counter
                                            };
                                            ahb_handles[slot] = std::move(new_ahb);
                                            pending_ahb_barrier_img = img;
                                            ahb_video_seq = new_seq;
                                            last_ahb_slot = slot;
                                        } else {
                                            vkDestroyImageView(device, iv, nullptr);
                                            vkDestroyImage(device, img, nullptr);
                                            vkFreeMemory(device, mem, nullptr);
                                        }
                                    } else {
                                        vkDestroyImage(device, img, nullptr);
                                        vkFreeMemory(device, mem, nullptr);
                                    }
                                } else {
                                    if (mem) vkFreeMemory(device, mem, nullptr);
                                    vkDestroyImage(device, img, nullptr);
                                }
                            }
                        }
                    }
                }
                if (ahb_tex[last_ahb_slot].desc != VK_NULL_HANDLE) {
                    ahb_tex[last_ahb_slot].last_used_frame = frame_counter;
                    return &ahb_tex[last_ahb_slot];
                }
            }

            // 2) Fallback RGBA8 path (API < 29 or non-AHB Vulkan driver)
            uint64_t new_seq = 0;
            uint32_t vw = 0, vh = 0;
            if (VideoPlayer::instance().copy_frame_if_newer(video_tex_seq, new_seq, vw, vh, video_scratch_rgba)) {
                // Upload into the current fenced frame-in-flight slot so we NEVER overwrite a VkImage
                // that an earlier frame in flight is still sampling on the GPU!
                const size_t slot = frame_idx;
                auto& vt = video_tex[slot];
                if (vt.img == VK_NULL_HANDLE || vt.width != vw || vt.height != vh) {
                    if (vt.img != VK_NULL_HANDLE) {
                        retire_texture(vt);
                        vt = GpuImageTex{};
                    }
                    vt.width = vw;
                    vt.height = vh;
                    vt.crop_u0 = 0.0f; vt.crop_v0 = 0.0f;
                    vt.crop_u1 = 1.0f; vt.crop_v1 = 1.0f;
                    if (!create_image_2d(vw, vh, VK_FORMAT_R8G8B8A8_UNORM,
                                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                         vt.img, vt.mem, vt.view)) {
                        vt = GpuImageTex{};
                        return (video_tex[last_video_slot].desc != VK_NULL_HANDLE) ? &video_tex[last_video_slot] : nullptr;
                    }
                    vt.desc = alloc_texture_desc(vt.view);
                    if (vt.desc == VK_NULL_HANDLE) {
                        vkDestroyImageView(device, vt.view, nullptr);
                        vkDestroyImage(device, vt.img, nullptr);
                        vkFreeMemory(device, vt.mem, nullptr);
                        vt = GpuImageTex{};
                        return (video_tex[last_video_slot].desc != VK_NULL_HANDLE) ? &video_tex[last_video_slot] : nullptr;
                    }
                }
                VkDeviceSize sz = static_cast<VkDeviceSize>(vw) * vh * 4;
                if (video_staging_cap[slot] < sz || video_staging[slot] == VK_NULL_HANDLE) {
                    if (video_staging_mapped[slot]) {
                        vkUnmapMemory(device, video_staging_mem[slot]);
                        video_staging_mapped[slot] = nullptr;
                    }
                    if (video_staging[slot]) frames[slot].retired_buffers.push_back(video_staging[slot]);
                    if (video_staging_mem[slot]) frames[slot].retired_memories.push_back(video_staging_mem[slot]);
                    video_staging[slot] = VK_NULL_HANDLE;
                    video_staging_mem[slot] = VK_NULL_HANDLE;
                    video_staging_cap[slot] = 0;
                    if (create_buffer(sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                      video_staging[slot], video_staging_mem[slot])) {
                        vkMapMemory(device, video_staging_mem[slot], 0, sz, 0, &video_staging_mapped[slot]);
                        video_staging_cap[slot] = sz;
                    }
                }
                if (video_staging_mapped[slot] && video_staging[slot] != VK_NULL_HANDLE) {
                    std::memcpy(video_staging_mapped[slot], video_scratch_rgba.data(), static_cast<size_t>(sz));
                    pending_video_upload = PendingVideoUpload{true, video_staging[slot], vt.img, vw, vh};
                    video_tex_seq = new_seq;
                    last_video_slot = slot;
                }
            }
            auto& active = video_tex[last_video_slot];
            active.last_used_frame = frame_counter;
            return (active.desc != VK_NULL_HANDLE) ? &active : nullptr;
        }
        if (auto it = image_cache.find(path); it != image_cache.end()) {
            it->second.last_used_frame = frame_counter;
            return &it->second;
        }
        // Async upload budget: up to 3 GPU texture uploads per frame with ZERO vkQueueWaitIdle stalls!
        if (uploads_this_frame >= 3) return nullptr;
        auto decoded = CacheManager::instance().peek_decoded_rgba_async(path);
        if (!decoded || decoded->width == 0 || decoded->height == 0 || decoded->rgba.empty()) {
            return nullptr;
        }
        evict_lru_if_needed(image_cache, kMaxImageTextures);
        if (image_cache.size() >= kMaxImageTextures) return nullptr;

        GpuImageTex tex{};
        tex.width = decoded->width;
        tex.height = decoded->height;
        tex.crop_u0 = decoded->crop_u0;
        tex.crop_v0 = decoded->crop_v0;
        tex.crop_u1 = decoded->crop_u1;
        tex.crop_v1 = decoded->crop_v1;
        tex.last_used_frame = frame_counter;
        if (!create_image_2d(tex.width, tex.height, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             tex.img, tex.mem, tex.view)) {
            return nullptr;
        }
        tex.desc = alloc_texture_desc(tex.view);
        if (tex.desc == VK_NULL_HANDLE) {
            vkDestroyImageView(device, tex.view, nullptr);
            vkDestroyImage(device, tex.img, nullptr);
            vkFreeMemory(device, tex.mem, nullptr);
            return nullptr;
        }

        VkDeviceSize sz = static_cast<VkDeviceSize>(tex.width) * tex.height * 4;
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceMemory smem = VK_NULL_HANDLE;
        if (!create_buffer(sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           sbuf, smem)) {
            retire_texture(tex);
            return nullptr;
        }
        void* ptr = nullptr;
        vkMapMemory(device, smem, 0, sz, 0, &ptr);
        std::memcpy(ptr, decoded->rgba.data(), static_cast<size_t>(sz));
        vkUnmapMemory(device, smem);

        ++uploads_this_frame;
        pending_uploads.push_back(PendingUpload{sbuf, smem, tex.img, tex.width, tex.height});

        auto [ins, _] = image_cache.emplace(path, tex);
        return &ins->second;
    }

    const GpuImageTex* get_or_raster_complex_line(const std::string& text, uint16_t px_size, bool bold) {
        if (text.empty()) return nullptr;
        std::string key = std::to_string(px_size) + (bold ? ":B:" : ":R:") + text;
        if (auto it = complex_text_cache.find(key); it != complex_text_cache.end()) {
            it->second.last_used_frame = frame_counter;
            return &it->second;
        }
        evict_lru_if_needed(complex_text_cache, kMaxComplexTextTextures);
        if (complex_text_cache.size() >= kMaxComplexTextTextures) return nullptr;

        auto bmp = CacheManager::instance().rasterize_complex_text(text, static_cast<float>(px_size), bold);
        if (!bmp.has_value() || bmp->width == 0 || bmp->height == 0 || bmp->rgba.empty()) {
            return nullptr;
        }

        GpuImageTex tex{};
        tex.width = bmp->width;
        tex.height = bmp->height;
        tex.last_used_frame = frame_counter;
        if (!create_image_2d(tex.width, tex.height, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             tex.img, tex.mem, tex.view)) {
            return nullptr;
        }
        tex.desc = alloc_texture_desc(tex.view);
        if (tex.desc == VK_NULL_HANDLE) {
            vkDestroyImageView(device, tex.view, nullptr);
            vkDestroyImage(device, tex.img, nullptr);
            vkFreeMemory(device, tex.mem, nullptr);
            return nullptr;
        }

        VkDeviceSize sz = static_cast<VkDeviceSize>(tex.width) * tex.height * 4;
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceMemory smem = VK_NULL_HANDLE;
        if (!create_buffer(sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           sbuf, smem)) {
            retire_texture(tex);
            return nullptr;
        }
        void* ptr = nullptr;
        vkMapMemory(device, smem, 0, sz, 0, &ptr);
        std::memcpy(ptr, bmp->rgba.data(), static_cast<size_t>(sz));
        vkUnmapMemory(device, smem);

        pending_uploads.push_back(PendingUpload{sbuf, smem, tex.img, tex.width, tex.height});

        auto [ins, _] = complex_text_cache.emplace(std::move(key), tex);
        return &ins->second;
    }
};

VulkanAndroidGpu::VulkanAndroidGpu() : impl_(std::make_unique<Impl>()) {}

VulkanAndroidGpu::~VulkanAndroidGpu() {
    destroy_surface();
    if (impl_->device) {
        vkDeviceWaitIdle(impl_->device);
        for (auto& u : impl_->pending_uploads) {
            if (u.staging_buf) vkDestroyBuffer(impl_->device, u.staging_buf, nullptr);
            if (u.staging_mem) vkFreeMemory(impl_->device, u.staging_mem, nullptr);
        }
        impl_->pending_uploads.clear();
        for (auto& f : impl_->frames) {
            impl_->drain_retired(f);
            if (f.vbo_mapped) vkUnmapMemory(impl_->device, f.vbo_mem);
            if (f.vbo) vkDestroyBuffer(impl_->device, f.vbo, nullptr);
            if (f.vbo_mem) vkFreeMemory(impl_->device, f.vbo_mem, nullptr);
            if (f.img_avail) vkDestroySemaphore(impl_->device, f.img_avail, nullptr);
            if (f.render_done) vkDestroySemaphore(impl_->device, f.render_done, nullptr);
            if (f.fence) vkDestroyFence(impl_->device, f.fence, nullptr);
        }
        for (auto& [k, t] : impl_->image_cache) {
            if (t.desc) vkFreeDescriptorSets(impl_->device, impl_->desc_pool, 1, &t.desc);
            if (t.view) vkDestroyImageView(impl_->device, t.view, nullptr);
            if (t.img) vkDestroyImage(impl_->device, t.img, nullptr);
            if (t.mem) vkFreeMemory(impl_->device, t.mem, nullptr);
        }
        impl_->image_cache.clear();
        if (impl_->quad_ibo) vkDestroyBuffer(impl_->device, impl_->quad_ibo, nullptr);
        if (impl_->quad_ibo_mem) vkFreeMemory(impl_->device, impl_->quad_ibo_mem, nullptr);
        if (impl_->atlas_mapped) vkUnmapMemory(impl_->device, impl_->atlas_staging_mem);
        if (impl_->atlas_staging) vkDestroyBuffer(impl_->device, impl_->atlas_staging, nullptr);
        if (impl_->atlas_staging_mem) vkFreeMemory(impl_->device, impl_->atlas_staging_mem, nullptr);
        if (impl_->atlas_view) vkDestroyImageView(impl_->device, impl_->atlas_view, nullptr);
        if (impl_->atlas_img) vkDestroyImage(impl_->device, impl_->atlas_img, nullptr);
        if (impl_->atlas_mem) vkFreeMemory(impl_->device, impl_->atlas_mem, nullptr);
        if (impl_->white_view) vkDestroyImageView(impl_->device, impl_->white_view, nullptr);
        if (impl_->white_img) vkDestroyImage(impl_->device, impl_->white_img, nullptr);
        if (impl_->white_mem) vkFreeMemory(impl_->device, impl_->white_mem, nullptr);
        for (auto& [k, t] : impl_->complex_text_cache) {
            if (t.desc) vkFreeDescriptorSets(impl_->device, impl_->desc_pool, 1, &t.desc);
            if (t.view) vkDestroyImageView(impl_->device, t.view, nullptr);
            if (t.img) vkDestroyImage(impl_->device, t.img, nullptr);
            if (t.mem) vkFreeMemory(impl_->device, t.mem, nullptr);
        }
        impl_->complex_text_cache.clear();
        if (impl_->pipeline_cache) vkDestroyPipelineCache(impl_->device, impl_->pipeline_cache, nullptr);
        if (impl_->sampler) vkDestroySampler(impl_->device, impl_->sampler, nullptr);
        if (impl_->desc_pool) vkDestroyDescriptorPool(impl_->device, impl_->desc_pool, nullptr);
        if (impl_->desc_layout) vkDestroyDescriptorSetLayout(impl_->device, impl_->desc_layout, nullptr);
        if (impl_->cmd_pool) vkDestroyCommandPool(impl_->device, impl_->cmd_pool, nullptr);
        vkDestroyDevice(impl_->device, nullptr);
    }
    if (impl_->instance) vkDestroyInstance(impl_->instance, nullptr);
    impl_->atlas.shutdown();
}

Status VulkanAndroidGpu::initialize(const SurfaceHandle& surface) {
    auto* win = static_cast<ANativeWindow*>(surface.native_handle);
    if (!win || surface.width == 0 || surface.height == 0) {
        return Status::InvalidArgument("VulkanAndroidGpu requires a valid ANativeWindow and non-zero dimensions");
    }
    if (!initialize_for_window(win, surface.width, surface.height, surface.dpr)) {
        return Status::Internal("Failed to initialize Android Vulkan surface/swapchain");
    }
    return Status::Ok();
}

bool VulkanAndroidGpu::initialize_for_window(ANativeWindow* window, uint32_t phys_w, uint32_t phys_h, float dpr) {
    if (!window || phys_w == 0 || phys_h == 0) return false;
    if (!impl_->init_device()) return false;
    destroy_surface();

    impl_->native_win = window;
    impl_->target_w = phys_w;
    impl_->target_h = phys_h;
    impl_->dpr = std::max(1.0f, dpr);

    VkAndroidSurfaceCreateInfoKHR asci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    asci.window = window;
    if (vkCreateAndroidSurfaceKHR(impl_->instance, &asci, nullptr, &impl_->surface) != VK_SUCCESS) {
        VK_LOGE("vkCreateAndroidSurfaceKHR failed");
        return false;
    }
    return impl_->build_swapchain();
}

Status VulkanAndroidGpu::resize(uint32_t phys_w, uint32_t phys_h, float dpr) {
    if (phys_w == 0 || phys_h == 0) return Status::Ok();
    impl_->dpr = std::max(1.0f, dpr);
    if (phys_w != impl_->target_w || phys_h != impl_->target_h) {
        impl_->target_w = phys_w;
        impl_->target_h = phys_h;
        if (impl_->surface && !impl_->build_swapchain()) {
            return Status::Internal("Failed to rebuild Android Vulkan swapchain on resize");
        }
    }
    return Status::Ok();
}

Status VulkanAndroidGpu::configure_pacing(const FramePacer& pacer) {
    impl_->configured_hz = pacer.is_display_link_paused() ? 0 : pacer.target_hz();
    return Status::Ok();
}

void VulkanAndroidGpu::shutdown() {
    destroy_surface();
}

void VulkanAndroidGpu::destroy_surface() {
    impl_->cleanup_swapchain();
    if (impl_->surface && impl_->instance) {
        vkDestroySurfaceKHR(impl_->instance, impl_->surface, nullptr);
        impl_->surface = VK_NULL_HANDLE;
    }
    impl_->native_win = nullptr;
}

bool VulkanAndroidGpu::is_ready() const noexcept {
    return impl_->device_ready && impl_->swapchain_ready;
}

bool VulkanAndroidGpu::supports_ahb_video() const noexcept {
    return impl_ && impl_->ahb_video_supported;
}

uint32_t VulkanAndroidGpu::last_glass_passes() const noexcept {
    return impl_ ? impl_->last_glass_passes : 0;
}

uint32_t VulkanAndroidGpu::dynamic_texture_count() const noexcept {
    return impl_ ? static_cast<uint32_t>(impl_->image_cache.size() + impl_->complex_text_cache.size()) : 0;
}

Result<RenderFrameStats> VulkanAndroidGpu::render_frame(const FrameSnapshot& snapshot) {
    if (!is_ready()) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "Android Vulkan renderer not ready"));
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto& d = *impl_;

    // 0) Ensure swapchain is ready & wait (bounded) for this frame slot's fence BEFORE building draws
    //    so retired resources from 3 frames ago are safely freed before allocating new textures/VBOs!
    if (d.swapchain_dirty || !d.swapchain_ready) {
        if (!d.build_swapchain()) {
            return Err<RenderFrameStats>(Status::Internal("Failed to rebuild Android Vulkan swapchain"));
        }
        d.swapchain_dirty = false;
    }

    auto& f = d.frames[d.frame_idx];
    VkResult fence_res = vkWaitForFences(d.device, 1, &f.fence, VK_TRUE, 100'000'000ULL);
    if (fence_res != VK_SUCCESS) {
        // Bounded timeout or device error: skip frame safely without resetting fence or freezing loop
        return Err<RenderFrameStats>(Status::Internal("Android Vulkan vkWaitForFences failed"));
    }
    d.drain_retired(f);
    ++d.frame_counter;
    d.uploads_this_frame = 0;

    // 1) Compile FrameSnapshot commands via shared vulkan_common compiler (Indexed4 topology)
    FrameCompilerCallbacks cbs{};
    cbs.enable_glass_steps = (d.supports_transfer_src && d.frames[0].backdrop_img != VK_NULL_HANDLE);
    cbs.snap_glyph_pixels = false;
    cbs.resolve_image = [&d](const std::string& path, ResolvedTexture& out) -> bool {
        const auto* tex = d.get_or_upload_image(path);
        if (!tex || tex->desc == VK_NULL_HANDLE) return false;
        out.texture_id = reinterpret_cast<uint64_t>(tex->desc);
        out.pipeline_tag = (tex->custom_pipe != VK_NULL_HANDLE && tex->custom_pipe_layout != VK_NULL_HANDLE)
            ? reinterpret_cast<uint64_t>(tex)
            : 0;
        out.width = tex->width;
        out.height = tex->height;
        out.crop_u0 = tex->crop_u0;
        out.crop_v0 = tex->crop_v0;
        out.crop_u1 = tex->crop_u1;
        out.crop_v1 = tex->crop_v1;
        return true;
    };
    cbs.resolve_complex_text = [&d](const std::string& text, uint16_t px_size, bool bold, ResolvedTexture& out) -> bool {
        const auto* ctex = d.get_or_raster_complex_line(text, px_size, bold);
        if (!ctex || ctex->desc == VK_NULL_HANDLE) return false;
        out.texture_id = reinterpret_cast<uint64_t>(ctex->desc);
        out.width = ctex->width;
        out.height = ctex->height;
        return true;
    };
    compile_frame_snapshot(snapshot, d.swap_extent.width, d.swap_extent.height, d.dpr,
                           QuadTopology::Indexed4, d.atlas, cbs, d.compiled_frame);

    const auto& verts = d.compiled_frame.vertices;
    const auto& steps = d.compiled_frame.steps;

    // 2) Acquire swapchain image & record Vulkan command buffer
    uint32_t img_idx = 0;
    VkResult acq = vkAcquireNextImageKHR(d.device, d.swapchain, 100'000'000ULL, f.img_avail, VK_NULL_HANDLE, &img_idx);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
        if (!d.build_swapchain()) {
            return Err<RenderFrameStats>(Status::Internal("Failed to rebuild Android Vulkan swapchain on acquire"));
        }
        acq = vkAcquireNextImageKHR(d.device, d.swapchain, 100'000'000ULL, f.img_avail, VK_NULL_HANDLE, &img_idx);
    }
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
        return Err<RenderFrameStats>(Status::Internal("Android Vulkan vkAcquireNextImageKHR failed"));
    }

    vkResetFences(d.device, 1, &f.fence);
    vkResetCommandBuffer(f.cmd, 0);

    // Grow-only VBO with deferred retirement of the old buffer
    if (verts.size() > f.vbo_cap) {
        if (f.vbo_mapped) vkUnmapMemory(d.device, f.vbo_mem);
        if (f.vbo) f.retired_buffers.push_back(f.vbo);
        if (f.vbo_mem) f.retired_memories.push_back(f.vbo_mem);
        f.vbo = VK_NULL_HANDLE;
        f.vbo_mem = VK_NULL_HANDLE;
        f.vbo_mapped = nullptr;
        f.vbo_cap = std::max(verts.size() * 2, f.vbo_cap * 2);
        d.create_buffer(f.vbo_cap * sizeof(UiVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        f.vbo, f.vbo_mem);
        vkMapMemory(d.device, f.vbo_mem, 0, f.vbo_cap * sizeof(UiVertex), 0, &f.vbo_mapped);
    }
    if (!verts.empty()) {
        d.ensure_quad_ibo(verts.size() / 4, &f);
        std::memcpy(f.vbo_mapped, verts.data(), verts.size() * sizeof(UiVertex));
    }

    VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &cbbi);

    // Zero-copy AHardwareBuffer layout transition (UNDEFINED -> SHADER_READ_ONLY_OPTIMAL, zero bytes copied!)
    if (d.pending_ahb_barrier_img != VK_NULL_HANDLE) {
        VkImageMemoryBarrier ab{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ab.srcAccessMask = 0;
        ab.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ab.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ab.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ab.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ab.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ab.image = d.pending_ahb_barrier_img;
        ab.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &ab);
        d.pending_ahb_barrier_img = VK_NULL_HANDLE;
    }

    // Record persistent-staged video upload inline (zero per-frame allocation, zero GPU read/write hazard)
    if (d.pending_video_upload.valid) {
        d.record_upload_image(f.cmd, d.pending_video_upload.staging_buf, d.pending_video_upload.dst_img,
                              d.pending_video_upload.width, d.pending_video_upload.height);
        d.pending_video_upload.valid = false;
    }

    // Record all async pending image / complex-text uploads into this frame's command buffer (ZERO vkQueueWaitIdle!)
    if (!d.pending_uploads.empty()) {
        for (const auto& u : d.pending_uploads) {
            d.record_upload_image(f.cmd, u.staging_buf, u.dst_img, u.width, u.height);
            f.retired_buffers.push_back(u.staging_buf);
            f.retired_memories.push_back(u.staging_mem);
        }
        d.pending_uploads.clear();
    }

    // Partial row-band upload for R8 glyph atlas (full upload only on atlas reset)
    if (d.atlas.has_dirty_upload()) {
        const bool full = d.atlas.was_full_reset();
        const uint32_t y0 = full ? 0u : std::min(d.atlas.dirty_y0(), Impl::kAtlasSize);
        const uint32_t y1 = full ? Impl::kAtlasSize : std::min(Impl::kAtlasSize, d.atlas.dirty_y1());
        if (y1 > y0 && !d.atlas.pixels().empty()) {
            const size_t row_off = static_cast<size_t>(y0) * Impl::kAtlasSize;
            const size_t byte_len = static_cast<size_t>(y1 - y0) * Impl::kAtlasSize;
            std::memcpy(static_cast<uint8_t*>(d.atlas_mapped) + row_off, d.atlas.pixels().data() + row_off, byte_len);
            d.record_upload_atlas_band(f.cmd, d.atlas_staging, d.atlas_img,
                                       static_cast<VkDeviceSize>(row_off), y0, Impl::kAtlasSize, y1 - y0, full);
        }
        d.atlas.clear_dirty();
    }

    VkViewport viewport{0.0f, 0.0f, static_cast<float>(d.swap_extent.width), static_cast<float>(d.swap_extent.height), 0.0f, 1.0f};
    UiPushConstants ui_pc{{viewport.width, viewport.height}};

    auto begin_pass = [&](VkRenderPass rp, bool do_clear) {
        VkClearValue cv{};
        cv.color = {{snapshot.clear_color.r / 255.0f, snapshot.clear_color.g / 255.0f,
                     snapshot.clear_color.b / 255.0f, 1.0f}};
        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rpbi.renderPass = rp;
        rpbi.framebuffer = d.framebuffers[img_idx];
        rpbi.renderArea = {{0, 0}, d.swap_extent};
        rpbi.clearValueCount = do_clear ? 1 : 0;
        rpbi.pClearValues = do_clear ? &cv : nullptr;
        vkCmdBeginRenderPass(f.cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdSetViewport(f.cmd, 0, 1, &viewport);
    };

    begin_pass(d.clear_pass, true);
    VkDeviceSize vbo_off = 0;
    uint32_t glass_passes = 0;
    uint32_t draw_calls = 0;
    bool ui_bound = false;
    VkDescriptorSet bound_ds = VK_NULL_HANDLE;
    VkRect2D bound_scissor{{INT32_MIN, INT32_MIN}, {0, 0}};

    for (size_t si = 0; si < steps.size(); ) {
        const auto& step = steps[si];
        VkRect2D sc{{step.scissor.x, step.scissor.y}, {step.scissor.w, step.scissor.h}};
        if (step.kind == RenderStep::Kind::Quads) {
            if (step.pipeline_tag != 0) {
                const auto* tex = reinterpret_cast<const GpuImageTex*>(step.pipeline_tag);
                if (tex && tex->custom_pipe != VK_NULL_HANDLE && tex->custom_pipe_layout != VK_NULL_HANDLE) {
                    VkDescriptorSet cds = reinterpret_cast<VkDescriptorSet>(step.texture_id);
                    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tex->custom_pipe);
                    vkCmdPushConstants(f.cmd, tex->custom_pipe_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(UiPushConstants), &ui_pc);
                    vkCmdBindVertexBuffers(f.cmd, 0, 1, &f.vbo, &vbo_off);
                    vkCmdBindIndexBuffer(f.cmd, d.quad_ibo, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tex->custom_pipe_layout, 0, 1, &cds, 0, nullptr);
                    vkCmdSetScissor(f.cmd, 0, 1, &sc);
                    uint32_t first_idx = (step.first_vertex / 4) * 6;
                    uint32_t idx_count = (step.vertex_count / 4) * 6;
                    vkCmdDrawIndexed(f.cmd, idx_count, 1, first_idx, 0, 0);
                    ++draw_calls;
                    ui_bound = false;
                    bound_ds = VK_NULL_HANDLE;
                    bound_scissor = {{INT32_MIN, INT32_MIN}, {0, 0}};
                    ++si;
                    continue;
                }
            }
            if (!ui_bound) {
                vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d.ui_pipeline);
                vkCmdPushConstants(f.cmd, d.ui_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(UiPushConstants), &ui_pc);
                vkCmdBindVertexBuffers(f.cmd, 0, 1, &f.vbo, &vbo_off);
                vkCmdBindIndexBuffer(f.cmd, d.quad_ibo, 0, VK_INDEX_TYPE_UINT32);
                ui_bound = true;
                bound_ds = VK_NULL_HANDLE;
                bound_scissor = {{INT32_MIN, INT32_MIN}, {0, 0}};
            }
            VkDescriptorSet ds = (step.texture_id != 0)
                ? reinterpret_cast<VkDescriptorSet>(step.texture_id)
                : (step.use_atlas ? d.atlas_desc : d.white_desc);
            if (ds != bound_ds) {
                vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d.ui_layout, 0, 1, &ds, 0, nullptr);
                bound_ds = ds;
            }
            if (sc.offset.x != bound_scissor.offset.x ||
                sc.offset.y != bound_scissor.offset.y ||
                sc.extent.width != bound_scissor.extent.width ||
                sc.extent.height != bound_scissor.extent.height) {
                vkCmdSetScissor(f.cmd, 0, 1, &sc);
                bound_scissor = sc;
            }
            uint32_t first_idx = (step.first_vertex / 4) * 6;
            uint32_t idx_count = (step.vertex_count / 4) * 6;
            vkCmdDrawIndexed(f.cmd, idx_count, 1, first_idx, 0, 0);
            ++draw_calls;
            ++si;
        } else {
            // Merge consecutive glass steps into a SINGLE render-pass break & union backdrop copy,
            // and SKIP the backdrop copy completely when all steps are cached (backdrop_dirty == false)
            // and this frame slot's backdrop matches the latest backdrop_generation!
            size_t glass_end = si;
            bool any_backdrop_dirty = false;
            int32_t ux0 = static_cast<int32_t>(d.swap_extent.width);
            int32_t uy0 = static_cast<int32_t>(d.swap_extent.height);
            int32_t ux1 = 0;
            int32_t uy1 = 0;
            while (glass_end < steps.size() && steps[glass_end].kind == RenderStep::Kind::Glass) {
                const auto& g = steps[glass_end];
                if (g.backdrop_dirty) any_backdrop_dirty = true;
                float pad = std::ceil(g.glass.optics_b[0] * 3.0f + g.glass.optics_b[2] +
                                      g.glass.optics_a[1] + 16.0f);
                int32_t gx0 = std::clamp<int32_t>(static_cast<int32_t>(std::floor(g.glass.rect[0] - pad)),
                                                  0, static_cast<int32_t>(d.swap_extent.width));
                int32_t gy0 = std::clamp<int32_t>(static_cast<int32_t>(std::floor(g.glass.rect[1] - pad)),
                                                  0, static_cast<int32_t>(d.swap_extent.height));
                int32_t gx1 = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(g.glass.rect[2] + pad)),
                                                  gx0, static_cast<int32_t>(d.swap_extent.width));
                int32_t gy1 = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(g.glass.rect[3] + pad)),
                                                  gy0, static_cast<int32_t>(d.swap_extent.height));
                ux0 = std::min(ux0, gx0);
                uy0 = std::min(uy0, gy0);
                ux1 = std::max(ux1, gx1);
                uy1 = std::max(uy1, gy1);
                ++glass_end;
            }

            if (any_backdrop_dirty) {
                ++d.backdrop_generation;
            }
            const bool need_backdrop_copy =
                any_backdrop_dirty || !f.backdrop_valid || (f.backdrop_gen != d.backdrop_generation);

            ui_bound = false;
            if (need_backdrop_copy) {
                ++glass_passes;
                vkCmdEndRenderPass(f.cmd);

                VkImageMemoryBarrier pre[2]{};
                pre[0] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                pre[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                pre[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[0].image = d.swap_images[img_idx];
                pre[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                pre[1] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                pre[1].srcAccessMask = f.backdrop_valid ? VK_ACCESS_SHADER_READ_BIT : 0;
                pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                pre[1].oldLayout = f.backdrop_valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
                pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[1].image = f.backdrop_img;
                pre[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                vkCmdPipelineBarrier(f.cmd,
                                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 2, pre);

                if (ux1 > ux0 && uy1 > uy0) {
                    VkImageCopy ic{};
                    ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    ic.srcOffset = {ux0, uy0, 0};
                    ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    ic.dstOffset = {ux0, uy0, 0};
                    ic.extent = {static_cast<uint32_t>(ux1 - ux0), static_cast<uint32_t>(uy1 - uy0), 1};
                    vkCmdCopyImage(f.cmd, d.swap_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   f.backdrop_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
                }
                f.backdrop_valid = true;
                f.backdrop_gen = d.backdrop_generation;

                VkImageMemoryBarrier post[2] = {pre[0], pre[1]};
                post[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                post[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                post[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

                post[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                post[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                post[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

                vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     0, 0, nullptr, 0, nullptr, 2, post);

                begin_pass(d.load_pass, false);
            }
            vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d.glass_pipeline);
            vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d.glass_layout,
                                    0, 1, &f.backdrop_desc, 0, nullptr);
            for (size_t gi = si; gi < glass_end; ++gi) {
                VkRect2D gsc{{steps[gi].scissor.x, steps[gi].scissor.y}, {steps[gi].scissor.w, steps[gi].scissor.h}};
                vkCmdPushConstants(f.cmd, d.glass_layout,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                   0, sizeof(LiquidGlassPC), &steps[gi].glass);
                vkCmdSetScissor(f.cmd, 0, 1, &gsc);
                vkCmdDraw(f.cmd, 6, 1, 0, 0);
                ++draw_calls;
            }
            si = glass_end;
        }
    }
    d.last_glass_passes = glass_passes;

    vkCmdEndRenderPass(f.cmd);

    // Transition swapchain image COLOR_ATTACHMENT_OPTIMAL -> PRESENT_SRC_KHR
    VkImageMemoryBarrier pres_b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    pres_b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    pres_b.dstAccessMask = 0;
    pres_b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    pres_b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    pres_b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pres_b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pres_b.image = d.swap_images[img_idx];
    pres_b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &pres_b);

    vkEndCommandBuffer(f.cmd);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &f.img_avail;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f.cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &f.render_done;
    if (vkQueueSubmit(d.queue, 1, &si, f.fence) != VK_SUCCESS) {
        return Err<RenderFrameStats>(Status::Internal("Android Vulkan vkQueueSubmit failed"));
    }

    const auto t_pre_present = std::chrono::steady_clock::now();
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &f.render_done;
    pi.swapchainCount = 1;
    pi.pSwapchains = &d.swapchain;
    pi.pImageIndices = &img_idx;
    VkResult pres = vkQueuePresentKHR(d.queue, &pi);
    if (pres == VK_ERROR_OUT_OF_DATE_KHR) {
        d.swapchain_dirty = true;
    }

    d.frame_idx = (d.frame_idx + 1) % Impl::kMaxFrames;

    const auto t1 = std::chrono::steady_clock::now();
    RenderFrameStats stats{};
    stats.frame_index = snapshot.frame_index;
    stats.draw_calls = draw_calls;
    stats.vertex_count = static_cast<uint32_t>(verts.size());
    stats.glass_blur_passes = glass_passes;
    stats.glass_cached_hits = d.compiled_frame.glass_cached_hits;
    stats.damage_rect_count = d.compiled_frame.damage_rect_count;
    stats.damage_culled_commands = d.compiled_frame.damage_culled_commands;
    stats.dynamic_texture_count = dynamic_texture_count();
    stats.raster_ms = std::chrono::duration<double, std::milli>(t_pre_present - t0).count();
    stats.present_ms = std::chrono::duration<double, std::milli>(t1 - t_pre_present).count();
    stats.gpu_submit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return stats;
}

} // namespace pixelzero::render

#endif // __ANDROID__
