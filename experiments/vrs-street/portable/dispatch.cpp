// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Short-lived Vulkan 1.1 test process for Mesa lavapipe.
// Bindings b0-b2, t0-t1 and u0-u1 use Vulkan slots 0-2, 4-5 and 6-7.
// Linear host-coherent images permit exact texture uploads and direct readback.
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <fstream>
#include <vector>
#include <cstring>

static void check(VkResult result, const char* call, int line) {
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "%s -> %d at line %d\n", call, result, line);
        std::exit(EXIT_FAILURE);
    }
}
#define VK(x) check((x), #x, __LINE__)

using uint = uint32_t;
struct Res {
    VkDeviceMemory mem;
    VkBuffer buf;
    VkImage image;
    VkImageView view;
    uint8_t* ptr;
    size_t stride;
};
struct Context {
    VkInstance inst;
    VkDescriptorSetLayout dsl;
    VkDescriptorPool dp;
    VkPhysicalDevice gpu;
    VkDevice dev;
    VkQueue queue;
    VkDescriptorSet ds;
    VkPipelineLayout lay;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    struct Passes { VkPipeline probe, classify, expand; };
    Passes passes[2];
    Res r[8];
    VkDeviceMemory allocate(VkMemoryRequirements req) {
        VkPhysicalDeviceMemoryProperties prop;
        vkGetPhysicalDeviceMemoryProperties(gpu, &prop);
        unsigned flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint i = 0; i<prop.memoryTypeCount; ++i) {
            if (!(req.memoryTypeBits&(1u<<i)) || (prop.memoryTypes[i].propertyFlags&flags)!=flags) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = i;
            VkDeviceMemory m;
            VK(vkAllocateMemory(dev, &ai, nullptr, &m));
            return m;
        }
        std::exit(EXIT_FAILURE);
    }

    void uniform(uint binding, uint sz) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sz;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        Res &b = r[binding];
        VK(vkCreateBuffer(dev, &bi, nullptr, &b.buf));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, b.buf, &req);
        b.mem = allocate(req);
        VK(vkBindBufferMemory(dev, b.buf, b.mem, 0));
        VK(vkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, (void**)&b.ptr));
        VkDescriptorBufferInfo info{b.buf, 0, sz};
        VkWriteDescriptorSet upd{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        upd.dstSet = ds;
        upd.dstBinding = binding;
        upd.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        upd.descriptorCount = 1;
        upd.pBufferInfo = &info;
        vkUpdateDescriptorSets(dev, 1, &upd, 0, nullptr);
    }

    void release(Res &b) {
        if (!b.mem) return;
        vkUnmapMemory(dev, b.mem);
        vkDestroyImageView(dev, b.view, nullptr);
        vkDestroyImage(dev, b.image, nullptr);
        vkDestroyBuffer(dev, b.buf, nullptr);
        vkFreeMemory(dev, b.mem, nullptr);
        b = {};
    }

    void shutdown() {
        // Each run waits for completion before it reads the outputs.
        vkDestroyCommandPool(dev, pool, nullptr);
        vkDestroyDescriptorPool(dev, dp, nullptr);
        for (auto &b : r) release(b);
        for (auto &p : passes) {
            vkDestroyPipeline(dev, p.probe, nullptr);
            vkDestroyPipeline(dev, p.classify, nullptr);
            vkDestroyPipeline(dev, p.expand, nullptr);
        }
        vkDestroyPipelineLayout(dev, lay, nullptr);
        vkDestroyDescriptorSetLayout(dev, dsl, nullptr);
        vkDestroyDevice(dev, nullptr);
        vkDestroyInstance(inst, nullptr);
    }

    void image(uint binding, uint w, uint h, VkFormat fmt) {
        Res &b = r[binding];
        release(b);
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = fmt;
        ci.extent = {w, h, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_LINEAR;
        ci.usage = binding >= 6 ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        VkImageFormatProperties props;
        VK(vkGetPhysicalDeviceImageFormatProperties(gpu, fmt, ci.imageType, ci.tiling, ci.usage, 0, &props));
        VK(vkCreateImage(dev, &ci, nullptr, &b.image));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, b.image, &req);
        b.mem = allocate(req);
        VK(vkBindImageMemory(dev, b.image, b.mem, 0));
        VK(vkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, (void**)&b.ptr));
        VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout l;
        vkGetImageSubresourceLayout(dev, b.image, &sub, &l);
        b.ptr += l.offset;
        b.stride = l.rowPitch;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = b.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK(vkCreateImageView(dev, &vi, nullptr, &b.view));
        VkDescriptorImageInfo info{nullptr, b.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet upd{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        upd.dstSet = ds;
        upd.dstBinding = binding;
        upd.descriptorCount = 1;
        upd.descriptorType = binding >= 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        upd.pImageInfo = &info;
        vkUpdateDescriptorSets(dev, 1, &upd, 0, nullptr);
    }

    VkPipeline pipeline(const char* prefix, const char* name) {
        std::string file = std::string(prefix)+"."+name+".spv";
        std::ifstream f(file, std::ios::binary|std::ios::ate);
        const std::streamoff bytes = f.tellg();
        if (bytes <= 0 || bytes % 4) {
            std::fprintf(stderr, "Invalid SPIR-V file %s\n", file.c_str());
            std::exit(EXIT_FAILURE);
        }
        f.seekg(0);
        std::vector<uint> v(bytes/4);
        if (!f.read(reinterpret_cast<char*>(v.data()), bytes)) std::exit(EXIT_FAILURE);
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        si.codeSize = bytes;
        si.pCode = v.data();
        VkShaderModule module;
        VK(vkCreateShaderModule(dev, &si, nullptr, &module));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.layout = lay;
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = name;
        VkPipeline result;
        VK(vkCreateComputePipelines(dev, nullptr, 1, &ci, nullptr, &result));
        vkDestroyShaderModule(dev, module, nullptr);
        return result;
    }

    void init(const char* a, const char* b) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ci.pApplicationInfo = &app;
        VK(vkCreateInstance(&ci, nullptr, &inst));
        uint n = 0;
        VK(vkEnumeratePhysicalDevices(inst, &n, nullptr));
        if (n != 1) {
            std::fprintf(stderr, "Select a single CPU device with VK_DRIVER_FILES.\n");
            std::exit(EXIT_FAILURE);
        }
        VK(vkEnumeratePhysicalDevices(inst, &n, &gpu));
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(gpu, &props);
        std::fprintf(stderr, "Vulkan %s\n", props.deviceName);
        if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
            std::fprintf(stderr, "Select a software Vulkan driver with VK_DRIVER_FILES.\n");
            std::exit(EXIT_FAILURE);
        }
        uint familyCount = 1;
        VkQueueFamilyProperties family{};
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &familyCount, &family);
        if (!familyCount || !(family.queueFlags & VK_QUEUE_COMPUTE_BIT)) {
            std::fprintf(stderr, "Expected a compute queue in family 0.\n");
            std::exit(EXIT_FAILURE);
        }
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        float pri = 1.0f;
        qi.queueCount = 1;
        qi.pQueuePriorities = &pri;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        VK(vkCreateDevice(gpu, &di, nullptr, &dev));
        vkGetDeviceQueue(dev, 0, 0, &queue);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VK(vkCreateCommandPool(dev, &pi, nullptr, &pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.commandBufferCount = 1;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        VK(vkAllocateCommandBuffers(dev, &ai, &cmd));
        VkDescriptorSetLayoutBinding bindings[7]{};
        for (uint i = 0; i<7; ++i) {
            auto &t = bindings[i];
            t.binding = i >= 3 ? i+1 : i;
            t.descriptorCount = 1;
            t.descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER :
                               i < 5 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            t.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 7;
        li.pBindings = bindings;
        VK(vkCreateDescriptorSetLayout(dev, &li, nullptr, &dsl));
        VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}
        };
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 3;
        dpi.pPoolSizes = sizes;
        VK(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = dp;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &dsl;
        VK(vkAllocateDescriptorSets(dev, &dai, &ds));
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &dsl;
        VK(vkCreatePipelineLayout(dev, &pli, nullptr, &lay));
        passes[0] = {nullptr, pipeline(a, "Classify"), pipeline(a, "ExpandDetail")};
        passes[1] = {pipeline(b, "Probe"), pipeline(b, "Classify"), pipeline(b, "ExpandDetail")};
        uniform(0, 640);
        uniform(1, 16);
        uniform(2, 16);
    }

    unsigned w = 0, h = 0, t = 0;
    void run(uint cfg, uint width, uint height, uint tile, uint reset, uint coarseCode,
             const void* frame, const void* hdr, const void* d, void* c, void* rates) {
        const uint col = (width+tile-1)/tile, row = (height+tile-1)/tile;
        bool fresh = w != width || h != height || t != tile;
        if (fresh) {
            w = width;
            h = height;
            t = tile;
            image(4, w, h, VK_FORMAT_R16G16B16A16_SFLOAT);
            image(5, w, h, VK_FORMAT_R32_SFLOAT);
            // The first two regions hold the mask and optional probe.
            // Reserve a third region for the separate instrumented run.
            image(6, 3*col, row, VK_FORMAT_R32_UINT);
            image(7, col, row, VK_FORMAT_R32_UINT);
        }
        uint map[4] = {w, h, t, reset};
        std::memcpy(r[0].ptr, frame, 640);
        std::memcpy(r[1].ptr, map, sizeof(map));
        // RateCB at b2 is the only difference between the normal and 1x1 runs.
        std::memcpy(r[2].ptr, &coarseCode, sizeof(coarseCode));
        for (unsigned y = 0; y<h; ++y) {
            std::memcpy(r[4].ptr+y*r[4].stride, (const char*)hdr+8*y*w, 8*w);
            std::memcpy(r[5].ptr+y*r[5].stride, (const char*)d+4*y*w, 4*w);
        }
        // Poison outputs so missed dispatches or writes fail validation.
        for (unsigned y = 0; y < row; ++y) {
            std::memset(r[6].ptr + y*r[6].stride, 0xCC, 8*col);
            std::memset(r[7].ptr + y*r[7].stride, 0xCC, 4*col);
            std::memset(r[6].ptr + y*r[6].stride + 8*col, 0, 4*col);
        }
        VK(vkResetCommandBuffer(cmd, 0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &begin));
        VkImageMemoryBarrier barriers[4]{};
        for (unsigned i = 0; i<4; i++) {
            auto &v = barriers[i];
            v.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            v.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
            v.dstAccessMask = VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
            v.oldLayout = fresh ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_GENERAL;
            v.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            v.srcQueueFamilyIndex = v.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            v.image = r[i+4].image;
            v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 4, barriers);
        // The baseline has no Probe. For the patch, publish its writes before Classify.
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lay, 0, 1, &ds, 0, nullptr);
        if (passes[cfg].probe) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, passes[cfg].probe);
            vkCmdDispatch(cmd, (col+7)/8, (row+7)/8, 1);
            VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            bar.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &bar, 0, nullptr, 0, nullptr);
        }

        // Classify dispatches one workgroup per VRS tile.
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, passes[cfg].classify);
        vkCmdDispatch(cmd, col, row, 1);
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &bar, 0, nullptr, 0, nullptr);

        // ExpandDetail dispatches one thread per VRS tile.
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, passes[cfg].expand);
        vkCmdDispatch(cmd, (col+7)/8, (row+7)/8, 1);
        bar.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &bar, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cmd));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        VK(vkQueueSubmit(queue, 1, &si, nullptr));
        VK(vkQueueWaitIdle(queue));
        for (unsigned y = 0; y<row; ++y) {
            std::memcpy((char*)c+4*y*col, r[6].ptr+y*r[6].stride, 4*col);
            std::memcpy((char*)rates+4*y*col, r[7].ptr+y*r[7].stride, 4*col);
            std::memcpy((char*)c+4*(row+y)*col, r[6].ptr+y*r[6].stride+8*col, 4*col);
        }
    }
} ctx;

extern "C" void init(const char* base, const char* patch) {
    ctx.init(base, patch);
}

extern "C" void run(uint cfg, uint w, uint h, uint t, uint reset, uint coarseCode,
                    const void* frame, const void* hdr, const void* depth, void* mask, void* rates) {
    ctx.run(cfg, w, h, t, reset, coarseCode, frame, hdr, depth, mask, rates);
}

extern "C" void stopDispatch() {
    ctx.shutdown();
}
