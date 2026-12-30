/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bench_common.h"
#include "scene_desc.h"
#include "material_bank.h"
#include "shaders_spv.h"
#include "shaders_mesh_spv.h"

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "crowd_vulkan.h"
#include "gpu_passes.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace nagi {

#define VK_FN(name) PFN_##name name = nullptr

struct VkApi {
    HMODULE dll = nullptr;
    VK_FN(vkGetInstanceProcAddr);
    VK_FN(vkCreateInstance);
    VK_FN(vkDestroyInstance);
    VK_FN(vkEnumeratePhysicalDevices);
    VK_FN(vkGetPhysicalDeviceProperties);
    VK_FN(vkGetPhysicalDeviceFeatures);
    VK_FN(vkGetPhysicalDeviceMemoryProperties);
    VK_FN(vkGetPhysicalDeviceQueueFamilyProperties);
    VK_FN(vkEnumerateDeviceExtensionProperties);
    VK_FN(vkGetPhysicalDeviceFeatures2);
    VK_FN(vkGetPhysicalDeviceProperties2);
    VK_FN(vkCreateDevice);
    VK_FN(vkGetDeviceProcAddr);
    VK_FN(vkCreateWin32SurfaceKHR);
    VK_FN(vkDestroySurfaceKHR);
    VK_FN(vkGetPhysicalDeviceSurfaceSupportKHR);
    VK_FN(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    VK_FN(vkGetPhysicalDeviceSurfaceFormatsKHR);
    VK_FN(vkGetPhysicalDeviceSurfacePresentModesKHR);

    // Device functions
    VK_FN(vkDestroyDevice);
    VK_FN(vkGetDeviceQueue);
    VK_FN(vkDeviceWaitIdle);
    VK_FN(vkCreateSwapchainKHR);
    VK_FN(vkDestroySwapchainKHR);
    VK_FN(vkGetSwapchainImagesKHR);
    VK_FN(vkAcquireNextImageKHR);
    VK_FN(vkQueuePresentKHR);
    VK_FN(vkCreateImage);
    VK_FN(vkDestroyImage);
    VK_FN(vkGetImageMemoryRequirements);
    VK_FN(vkBindImageMemory);
    VK_FN(vkCreateImageView);
    VK_FN(vkDestroyImageView);
    VK_FN(vkCreateBuffer);
    VK_FN(vkDestroyBuffer);
    VK_FN(vkGetBufferMemoryRequirements);
    VK_FN(vkBindBufferMemory);
    VK_FN(vkAllocateMemory);
    VK_FN(vkFreeMemory);
    VK_FN(vkMapMemory);
    VK_FN(vkUnmapMemory);
    VK_FN(vkCreateSampler);
    VK_FN(vkDestroySampler);
    VK_FN(vkCreateShaderModule);
    VK_FN(vkDestroyShaderModule);
    VK_FN(vkCreateDescriptorSetLayout);
    VK_FN(vkDestroyDescriptorSetLayout);
    VK_FN(vkCreateDescriptorPool);
    VK_FN(vkDestroyDescriptorPool);
    VK_FN(vkAllocateDescriptorSets);
    VK_FN(vkUpdateDescriptorSets);
    VK_FN(vkCreatePipelineLayout);
    VK_FN(vkDestroyPipelineLayout);
    VK_FN(vkCreateRenderPass);
    VK_FN(vkDestroyRenderPass);
    VK_FN(vkCreateFramebuffer);
    VK_FN(vkDestroyFramebuffer);
    VK_FN(vkCreateGraphicsPipelines);
    VK_FN(vkDestroyPipeline);
    VK_FN(vkCreateCommandPool);
    VK_FN(vkDestroyCommandPool);
    VK_FN(vkAllocateCommandBuffers);
    VK_FN(vkResetCommandBuffer);
    VK_FN(vkBeginCommandBuffer);
    VK_FN(vkEndCommandBuffer);
    VK_FN(vkCmdPipelineBarrier);
    VK_FN(vkCmdBeginRenderPass);
    VK_FN(vkCmdEndRenderPass);
    VK_FN(vkCmdBindPipeline);
    VK_FN(vkCmdBindDescriptorSets);
    VK_FN(vkCmdSetViewport);
    VK_FN(vkCmdSetScissor);
    VK_FN(vkCmdBindVertexBuffers);
    VK_FN(vkCmdBindIndexBuffer);
    VK_FN(vkCmdDraw);
    VK_FN(vkCmdDrawIndexed);
    VK_FN(vkCmdDrawMeshTasksEXT);
    VK_FN(vkCmdClearAttachments);
    VK_FN(vkCmdClearColorImage);
    VK_FN(vkCmdClearDepthStencilImage);
    VK_FN(vkCmdCopyBuffer);
    VK_FN(vkCmdCopyBufferToImage);
    VK_FN(vkCmdCopyImageToBuffer);
    VK_FN(vkCreateQueryPool);
    VK_FN(vkDestroyQueryPool);
    VK_FN(vkGetQueryPoolResults);
    VK_FN(vkCmdResetQueryPool);
    VK_FN(vkCmdWriteTimestamp);
    VK_FN(vkCreateSemaphore);
    VK_FN(vkDestroySemaphore);
    VK_FN(vkCreateFence);
    VK_FN(vkDestroyFence);
    VK_FN(vkWaitForFences);
    VK_FN(vkResetFences);
    VK_FN(vkQueueSubmit);

    bool LoadGlobal() {
        dll = LoadLibraryA("vulkan-1.dll");
        if (!dll) return false;
        vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress(dll, "vkGetInstanceProcAddr");
        if (!vkGetInstanceProcAddr) return false;
        vkCreateInstance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(nullptr, "vkCreateInstance");
        return vkCreateInstance != nullptr;
    }

    bool LoadInstance(VkInstance inst) {
#define LOAD_I(fn) fn = (PFN_##fn)vkGetInstanceProcAddr(inst, #fn); if (!fn) return false
        LOAD_I(vkDestroyInstance);
        LOAD_I(vkEnumeratePhysicalDevices);
        LOAD_I(vkGetPhysicalDeviceProperties);
        LOAD_I(vkGetPhysicalDeviceFeatures);
        LOAD_I(vkGetPhysicalDeviceMemoryProperties);
        LOAD_I(vkGetPhysicalDeviceQueueFamilyProperties);
        LOAD_I(vkCreateDevice);
        LOAD_I(vkGetDeviceProcAddr);
#undef LOAD_I
        // Optional instance functions (Vulkan 1.1+ features & surface extensions)
        vkEnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)vkGetInstanceProcAddr(inst, "vkEnumerateDeviceExtensionProperties");
        vkGetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceFeatures2");
        vkGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2");
        vkCreateWin32SurfaceKHR = (PFN_vkCreateWin32SurfaceKHR)vkGetInstanceProcAddr(inst, "vkCreateWin32SurfaceKHR");
        vkDestroySurfaceKHR = (PFN_vkDestroySurfaceKHR)vkGetInstanceProcAddr(inst, "vkDestroySurfaceKHR");
        vkGetPhysicalDeviceSurfaceSupportKHR = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceSurfaceSupportKHR");
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        vkGetPhysicalDeviceSurfaceFormatsKHR = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceSurfaceFormatsKHR");
        vkGetPhysicalDeviceSurfacePresentModesKHR = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceSurfacePresentModesKHR");
        return true;
    }

    bool LoadDevice(VkDevice dev, bool needSwap, bool loadMeshExt) {
#define LOAD_D(fn) fn = (PFN_##fn)vkGetDeviceProcAddr(dev, #fn); if (!fn) return false
        LOAD_D(vkDestroyDevice);
        LOAD_D(vkGetDeviceQueue);
        LOAD_D(vkDeviceWaitIdle);
        LOAD_D(vkCreateImage);
        LOAD_D(vkDestroyImage);
        LOAD_D(vkGetImageMemoryRequirements);
        LOAD_D(vkBindImageMemory);
        LOAD_D(vkCreateImageView);
        LOAD_D(vkDestroyImageView);
        LOAD_D(vkCreateBuffer);
        LOAD_D(vkDestroyBuffer);
        LOAD_D(vkGetBufferMemoryRequirements);
        LOAD_D(vkBindBufferMemory);
        LOAD_D(vkAllocateMemory);
        LOAD_D(vkFreeMemory);
        LOAD_D(vkMapMemory);
        LOAD_D(vkUnmapMemory);
        LOAD_D(vkCreateSampler);
        LOAD_D(vkDestroySampler);
        LOAD_D(vkCreateShaderModule);
        LOAD_D(vkDestroyShaderModule);
        LOAD_D(vkCreateDescriptorSetLayout);
        LOAD_D(vkDestroyDescriptorSetLayout);
        LOAD_D(vkCreateDescriptorPool);
        LOAD_D(vkDestroyDescriptorPool);
        LOAD_D(vkAllocateDescriptorSets);
        LOAD_D(vkUpdateDescriptorSets);
        LOAD_D(vkCreatePipelineLayout);
        LOAD_D(vkDestroyPipelineLayout);
        LOAD_D(vkCreateRenderPass);
        LOAD_D(vkDestroyRenderPass);
        LOAD_D(vkCreateFramebuffer);
        LOAD_D(vkDestroyFramebuffer);
        LOAD_D(vkCreateGraphicsPipelines);
        LOAD_D(vkDestroyPipeline);
        LOAD_D(vkCreateCommandPool);
        LOAD_D(vkDestroyCommandPool);
        LOAD_D(vkAllocateCommandBuffers);
        LOAD_D(vkResetCommandBuffer);
        LOAD_D(vkBeginCommandBuffer);
        LOAD_D(vkEndCommandBuffer);
        LOAD_D(vkCmdPipelineBarrier);
        LOAD_D(vkCmdBeginRenderPass);
        LOAD_D(vkCmdEndRenderPass);
        LOAD_D(vkCmdBindPipeline);
        LOAD_D(vkCmdBindDescriptorSets);
        LOAD_D(vkCmdSetViewport);
        LOAD_D(vkCmdSetScissor);
        LOAD_D(vkCmdBindVertexBuffers);
        LOAD_D(vkCmdBindIndexBuffer);
        LOAD_D(vkCmdDraw);
        LOAD_D(vkCmdDrawIndexed);
        LOAD_D(vkCmdClearAttachments);
        LOAD_D(vkCmdClearColorImage);
        LOAD_D(vkCmdClearDepthStencilImage);
        LOAD_D(vkCmdCopyBuffer);
        LOAD_D(vkCmdCopyBufferToImage);
        LOAD_D(vkCmdCopyImageToBuffer);
        LOAD_D(vkCreateQueryPool);
        LOAD_D(vkDestroyQueryPool);
        LOAD_D(vkGetQueryPoolResults);
        LOAD_D(vkCmdResetQueryPool);
        LOAD_D(vkCmdWriteTimestamp);
        LOAD_D(vkCreateSemaphore);
        LOAD_D(vkDestroySemaphore);
        LOAD_D(vkCreateFence);
        LOAD_D(vkDestroyFence);
        LOAD_D(vkWaitForFences);
        LOAD_D(vkResetFences);
        LOAD_D(vkQueueSubmit);
        if (needSwap) {
            LOAD_D(vkCreateSwapchainKHR);
            LOAD_D(vkDestroySwapchainKHR);
            LOAD_D(vkGetSwapchainImagesKHR);
            LOAD_D(vkAcquireNextImageKHR);
            LOAD_D(vkQueuePresentKHR);
        }
#undef LOAD_D
        if (loadMeshExt) {
            vkCmdDrawMeshTasksEXT = (PFN_vkCmdDrawMeshTasksEXT)vkGetDeviceProcAddr(dev, "vkCmdDrawMeshTasksEXT");
        } else {
            vkCmdDrawMeshTasksEXT = nullptr;
        }
        return true;
    }
};

struct VkImageRes {
    VkImage        img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView    view = VK_NULL_HANDLE;
};

struct VkBufRes {
    VkBuffer       buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
};

static VkFormat MapDxgiToVkFormat(uint32_t dxgiFmt) {
    switch (dxgiFmt) {
    case DxgiFmt::BC7UnormSrgb:      return VK_FORMAT_BC7_SRGB_BLOCK;
    case DxgiFmt::BC7Unorm:          return VK_FORMAT_BC7_UNORM_BLOCK;
    case DxgiFmt::BC5Unorm:          return VK_FORMAT_BC5_UNORM_BLOCK;
    case DxgiFmt::BC4Unorm:          return VK_FORMAT_BC4_UNORM_BLOCK;
    case DxgiFmt::R8G8B8A8UnormSrgb: return VK_FORMAT_R8G8B8A8_SRGB;
    case DxgiFmt::R8G8B8A8Unorm:     return VK_FORMAT_R8G8B8A8_UNORM;
    case DxgiFmt::R16G16B16A16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case DxgiFmt::R32Float:          return VK_FORMAT_R32_SFLOAT;
    default:                         return VK_FORMAT_UNDEFINED;
    }
}

static VkDeviceSize AlignUp(VkDeviceSize v, VkDeviceSize a) {
    return ((v + a - 1u) / a) * a;
}

class VulkanBackend final : public IBenchBackend {
public:
    static constexpr uint32_t     kFrames = 2u;
    static constexpr uint32_t     kNumDescSets = 14u;
    static constexpr uint32_t     kShadowMapSize = 2048u;
    static constexpr VkDeviceSize kMotionFrameBytes = (VkDeviceSize)kMaxMotionVehicles * sizeof(nagi::vehicle::MotionPair);
    static_assert(kMotionFrameBytes == 90112u, "MotionPair frame slice must be 90112 bytes");

    ~VulkanBackend() override { Shutdown(); }

    ApiKind GetApi() const override { return ApiKind::Vulkan; }
    GpuInfo GetGpuInfo() const override { return m_gpuInfo; }
    bool UsedMeshShaders() const override { return m_meshPipelineReady; }
    const char* ActiveShaderModel() const override { return m_meshPipelineReady ? "VK-MS1.6" : "VK1.1"; }
    FrameTimes GetFrameTimes() const override { return m_times; }
    double GetInitLoadMs() const override { return m_initLoadMs; }
    double GetLastSwitchUploadMs() const override { return m_lastSwitchUploadMs; }
    const std::string& GetLastError() const override { return m_lastError; }
    void SetCrowd(CrowdSim* sim) override { m_crowd = sim; }
    void SetCrowdFrame(const CrowdFrame* frame) override { m_crowdFrame = frame; }
    void SetPassLog(GpuPassLog* log) override { m_passLog = log; }

    void FlushPassLog() override {
        WaitIdle();
        if (m_tsPool != VK_NULL_HANDLE) {
            for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
        }
    }

    bool InitDevice(HWND hwnd, const BenchConfig& cfg, std::string& outError) override {
        const double initStartMs = CrowdNowMs();
        m_lastError.clear();
        m_cfg = cfg;
        m_width = cfg.width;
        m_height = cfg.height;
        m_halfW = std::max<uint32_t>(1u, m_width / 2u);
        m_halfH = std::max<uint32_t>(1u, m_height / 2u);
        m_cubeSize = GetCubemapSize(cfg.preset);

        auto fail = [&](const std::string& msg) {
            outError = msg;
            m_lastError = msg;
            return false;
        };

        if (!m_vk.LoadGlobal()) return fail("Failed to load vulkan-1.dll");

        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "Nagi Bench";
        app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        app.pEngineName = "Nagi";
        app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        app.apiVersion = VK_API_VERSION_1_3;

        std::vector<const char*> instExts;
        if (!cfg.offscreen) {
            instExts.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
            instExts.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
        }
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = (uint32_t)instExts.size();
        ici.ppEnabledExtensionNames = instExts.empty() ? nullptr : instExts.data();

        m_vkApi13 = true;
        if (m_vk.vkCreateInstance(&ici, nullptr, &m_inst) != VK_SUCCESS) {
            m_vkApi13 = false;
            app.apiVersion = VK_API_VERSION_1_1;
            if (m_vk.vkCreateInstance(&ici, nullptr, &m_inst) != VK_SUCCESS) {
                return fail("vkCreateInstance failed");
            }
        }
        if (!m_vk.LoadInstance(m_inst)) return fail("Failed to load Vulkan instance functions");

        if (!cfg.offscreen) {
            VkWin32SurfaceCreateInfoKHR sci{};
            sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
            sci.hinstance = GetModuleHandleW(nullptr);
            sci.hwnd = hwnd;
            if (!m_vk.vkCreateWin32SurfaceKHR ||
                m_vk.vkCreateWin32SurfaceKHR(m_inst, &sci, nullptr, &m_surface) != VK_SUCCESS) {
                return fail("vkCreateWin32SurfaceKHR failed");
            }
        }

        // Enumerate physical devices & match filter
        uint32_t pdCount = 0;
        m_vk.vkEnumeratePhysicalDevices(m_inst, &pdCount, nullptr);
        if (pdCount == 0) return fail("No Vulkan physical devices found");
        std::vector<VkPhysicalDevice> pds(pdCount);
        m_vk.vkEnumeratePhysicalDevices(m_inst, &pdCount, pds.data());

        uint32_t hwIndex = 0;
        for (VkPhysicalDevice pd : pds) {
            VkPhysicalDeviceProperties props{};
            m_vk.vkGetPhysicalDeviceProperties(pd, &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;

            uint32_t qCount = 0;
            m_vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, nullptr);
            std::vector<VkQueueFamilyProperties> qps(qCount);
            m_vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, qps.data());
            uint32_t foundQ = UINT32_MAX;
            for (uint32_t qi = 0; qi < qCount; ++qi) {
                if ((qps[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) continue;
                if (!cfg.offscreen) {
                    VkBool32 sup = VK_FALSE;
                    m_vk.vkGetPhysicalDeviceSurfaceSupportKHR(pd, qi, m_surface, &sup);
                    if (!sup) continue;
                }
                foundQ = qi;
                break;
            }
            if (foundQ == UINT32_MAX) continue;

            std::string name = props.deviceName;
            if (AdapterMatchesFilter(name, hwIndex, cfg.adapterFilter)) {
                m_phys = pd;
                m_qFamily = foundQ;
                m_tsValidBits = qps[foundQ].timestampValidBits;
                m_gpuInfo.name = name;
                m_gpuInfo.vendorId = props.vendorID;
                m_gpuInfo.deviceId = props.deviceID;
                break;
            }
            hwIndex++;
        }
        if (m_phys == VK_NULL_HANDLE) return fail("No matching Vulkan hardware GPU found");

        m_vk.vkGetPhysicalDeviceMemoryProperties(m_phys, &m_memProps);
        VkPhysicalDeviceProperties physProps{};
        m_vk.vkGetPhysicalDeviceProperties(m_phys, &physProps);
        {
            const VkDeviceSize uboAlign = std::max<VkDeviceSize>(256u, physProps.limits.minUniformBufferOffsetAlignment);
            m_frameStride = AlignUp(sizeof(FrameCB), uboAlign);
            m_boneStride = AlignUp(sizeof(BoneCB), uboAlign);
            m_ssboAlign = std::max<VkDeviceSize>(256u, physProps.limits.minStorageBufferOffsetAlignment);
            m_motionStride = AlignUp(kMotionFrameBytes, m_ssboAlign);
            m_tsPeriodNs = physProps.limits.timestampPeriod;
        }

        // Query core 1.0 features and enable samplerAnisotropy + textureCompressionBC when supported.
        VkPhysicalDeviceFeatures supportedFeats{};
        m_vk.vkGetPhysicalDeviceFeatures(m_phys, &supportedFeats);
        m_hasAniso = (supportedFeats.samplerAnisotropy == VK_TRUE);
        m_maxAniso = m_hasAniso ? std::min(8.0f, physProps.limits.maxSamplerAnisotropy) : 1.0f;
        m_hasBc = (supportedFeats.textureCompressionBC == VK_TRUE);

        VkPhysicalDeviceFeatures enabledFeats{};
        enabledFeats.samplerAnisotropy = m_hasAniso ? VK_TRUE : VK_FALSE;
        enabledFeats.textureCompressionBC = m_hasBc ? VK_TRUE : VK_FALSE;

        float qPrio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = m_qFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &qPrio;

        std::vector<const char*> devExts;
        if (!cfg.offscreen) devExts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

        // Probe Vulkan 1.3 + Native FP16 + Subgroup Ballot/Arithmetic/Quad + VK_EXT_mesh_shader (SPIR-V 1.6)
        const bool allowSm69 = (cfg.smTarget != ShaderModelTarget::Sm50);
        const bool wantMeshExt = allowSm69 && cfg.enableMeshShaders && !cfg.noModel && (cfg.crowd.fans == 0u);
        bool enableMeshExt = false;
        bool enableFp16 = false;
        bool enableDemote = false;
        VkPhysicalDeviceVulkan12Features vk12FeatEnable{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceVulkan13Features vk13FeatEnable{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatEnable{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
        void* pNextChain = nullptr;

        if (allowSm69 && m_vkApi13 && physProps.apiVersion >= VK_API_VERSION_1_3 &&
            m_vk.vkGetPhysicalDeviceFeatures2 && m_vk.vkGetPhysicalDeviceProperties2) {
            VkPhysicalDeviceSubgroupProperties subProps{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
            VkPhysicalDeviceProperties2 props2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
            props2.pNext = &subProps;
            m_vk.vkGetPhysicalDeviceProperties2(m_phys, &props2);
            const VkSubgroupFeatureFlags kReqSub =
                VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
            const bool hasSubgroup = ((subProps.supportedOperations & kReqSub) == kReqSub) &&
                                     (subProps.quadOperationsInAllStages == VK_TRUE);

            VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
            VkPhysicalDeviceVulkan13Features vk13FeatQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
            VkPhysicalDeviceVulkan12Features vk12FeatQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
            vk12FeatQuery.pNext = &vk13FeatQuery;

            bool hasMeshExt = false;
            if (wantMeshExt && m_vk.vkEnumerateDeviceExtensionProperties) {
                uint32_t extCount = 0;
                if (m_vk.vkEnumerateDeviceExtensionProperties(m_phys, nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
                    std::vector<VkExtensionProperties> exts(extCount);
                    if (m_vk.vkEnumerateDeviceExtensionProperties(m_phys, nullptr, &extCount, exts.data()) == VK_SUCCESS) {
                        for (const auto& e : exts) {
                            if (std::strcmp(e.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0) {
                                hasMeshExt = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (hasMeshExt) vk13FeatQuery.pNext = &meshFeatQuery;

            VkPhysicalDeviceFeatures2 feat2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            feat2.pNext = &vk12FeatQuery;
            m_vk.vkGetPhysicalDeviceFeatures2(m_phys, &feat2);

            if (vk12FeatQuery.shaderFloat16 == VK_TRUE && hasSubgroup) {
                enableFp16 = true;
                vk12FeatEnable.shaderFloat16 = VK_TRUE;
                vk12FeatEnable.pNext = pNextChain;
                pNextChain = &vk12FeatEnable;
                if (vk13FeatQuery.shaderDemoteToHelperInvocation == VK_TRUE) {
                    enableDemote = true;
                    vk13FeatEnable.shaderDemoteToHelperInvocation = VK_TRUE;
                    vk13FeatEnable.pNext = pNextChain;
                    pNextChain = &vk13FeatEnable;
                }
                if (hasMeshExt && meshFeatQuery.taskShader == VK_TRUE && meshFeatQuery.meshShader == VK_TRUE) {
                    enableMeshExt = true;
                    meshFeatEnable.taskShader = VK_TRUE;
                    meshFeatEnable.meshShader = VK_TRUE;
                    meshFeatEnable.pNext = pNextChain;
                    pNextChain = &meshFeatEnable;
                    devExts.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
                }
            }
        }

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = pNextChain;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.pEnabledFeatures = &enabledFeats;
        dci.enabledExtensionCount = (uint32_t)devExts.size();
        dci.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();

        VkResult devRes = m_vk.vkCreateDevice(m_phys, &dci, nullptr, &m_dev);
        if (devRes != VK_SUCCESS && (enableMeshExt || enableFp16)) {
            if (enableMeshExt) devExts.pop_back();
            enableMeshExt = false;
            enableFp16 = false;
            enableDemote = false;
            dci.pNext = nullptr;
            dci.enabledExtensionCount = (uint32_t)devExts.size();
            dci.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();
            devRes = m_vk.vkCreateDevice(m_phys, &dci, nullptr, &m_dev);
        }
        if (devRes != VK_SUCCESS) return fail("vkCreateDevice failed");
        if (!m_vk.LoadDevice(m_dev, !cfg.offscreen, enableMeshExt)) {
            return fail("Failed to load Vulkan device functions");
        }
        m_fp16SubgroupReady = enableFp16;
        m_demoteReady = enableDemote;
        m_meshExtReady = (enableMeshExt && m_vk.vkCmdDrawMeshTasksEXT != nullptr);
        m_vk.vkGetDeviceQueue(m_dev, m_qFamily, 0, &m_queue);

        // Swapchain or offscreen backbuffer
        m_backFmt = VK_FORMAT_B8G8R8A8_UNORM;
        if (!cfg.offscreen) {
            VkSurfaceCapabilitiesKHR caps{};
            m_vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_phys, m_surface, &caps);

            uint32_t fmtCount = 0;
            m_vk.vkGetPhysicalDeviceSurfaceFormatsKHR(m_phys, m_surface, &fmtCount, nullptr);
            if (fmtCount == 0) return fail("No Vulkan surface formats available");
            std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
            m_vk.vkGetPhysicalDeviceSurfaceFormatsKHR(m_phys, m_surface, &fmtCount, fmts.data());
            VkSurfaceFormatKHR chosenFmt = fmts[0];
            for (const auto& f : fmts) {
                if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                    chosenFmt = f;
                    break;
                }
            }
            m_backFmt = chosenFmt.format;

            uint32_t pmCount = 0;
            m_vk.vkGetPhysicalDeviceSurfacePresentModesKHR(m_phys, m_surface, &pmCount, nullptr);
            std::vector<VkPresentModeKHR> pms(pmCount);
            m_vk.vkGetPhysicalDeviceSurfacePresentModesKHR(m_phys, m_surface, &pmCount, pms.data());
            VkPresentModeKHR chosenPm = VK_PRESENT_MODE_FIFO_KHR;
            if (!cfg.vsync) {
                for (auto pm : pms) {
                    if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) { chosenPm = pm; break; }
                    if (pm == VK_PRESENT_MODE_MAILBOX_KHR)   { chosenPm = pm; }
                }
            }

            uint32_t desired = std::max(3u, caps.minImageCount);
            if (caps.maxImageCount > 0 && desired > caps.maxImageCount) desired = caps.maxImageCount;

            VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) {
                usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                m_backCanCopy = true;
            }

            VkSwapchainCreateInfoKHR swci{};
            swci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
            swci.surface = m_surface;
            swci.minImageCount = desired;
            swci.imageFormat = chosenFmt.format;
            swci.imageColorSpace = chosenFmt.colorSpace;
            swci.imageExtent = { m_width, m_height };
            swci.imageArrayLayers = 1;
            swci.imageUsage = usage;
            swci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
            swci.preTransform = caps.currentTransform;
            swci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
            swci.presentMode = chosenPm;
            swci.clipped = VK_TRUE;

            if (m_vk.vkCreateSwapchainKHR(m_dev, &swci, nullptr, &m_swap) != VK_SUCCESS) {
                return fail("vkCreateSwapchainKHR failed");
            }
            uint32_t scCount = 0;
            m_vk.vkGetSwapchainImagesKHR(m_dev, m_swap, &scCount, nullptr);
            m_swapImgs.resize(scCount);
            m_vk.vkGetSwapchainImagesKHR(m_dev, m_swap, &scCount, m_swapImgs.data());
            m_swapViews.resize(scCount);
            for (uint32_t i = 0; i < scCount; ++i) {
                VkImageViewCreateInfo iv{};
                iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                iv.image = m_swapImgs[i];
                iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
                iv.format = m_backFmt;
                iv.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                if (m_vk.vkCreateImageView(m_dev, &iv, nullptr, &m_swapViews[i]) != VK_SUCCESS) {
                    return fail("vkCreateImageView(swapchain) failed");
                }
            }
        } else {
            m_backCanCopy = true;
            if (!CreateImage(m_width, m_height, m_backFmt,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, m_offscreenBack)) {
                return fail("Failed to create Vulkan offscreen color target");
            }
            m_swapImgs.push_back(m_offscreenBack.img);
            m_swapViews.push_back(m_offscreenBack.view);
        }

        // Shared persistent render targets (HDR Scene, Post A/B, Bloom A/B, Flare A/B, Depth, Cubemap, Road, Shadow)
        if (!CreateImage(m_width, m_height, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_sceneHdr) ||
            !CreateImage(m_width, m_height, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_postHdrA) ||
            !CreateImage(m_width, m_height, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_postHdrB) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_bloomA) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_bloomB) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_flareA) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_flareB) ||
            !CreateImage(m_width, m_height, VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_DEPTH_BIT, m_depth) ||
            !CreateImage(m_cubeSize, m_cubeSize, VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_DEPTH_BIT, m_cubeDepth) ||
            !CreateCubeImage(m_cubeSize, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             m_envCube, m_envCubeFaceViews) ||
            !CreateCubeImage(1u, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             m_dummyCube, nullptr) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, m_road) ||
            !CreateImage(m_halfW, m_halfH, VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         VK_IMAGE_ASPECT_DEPTH_BIT, m_roadDepth) ||
            !CreateImageEx(kShadowMapSize, kShadowMapSize, 1u, 1u, VK_FORMAT_D32_SFLOAT, 0,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY, m_shadowRt)) {
            return fail("Failed to create Vulkan shared render targets");
        }
        {
            VkImageViewCreateInfo sfv{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            sfv.image = m_shadowRt.img;
            sfv.viewType = VK_IMAGE_VIEW_TYPE_2D;
            sfv.format = VK_FORMAT_D32_SFLOAT;
            sfv.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
            if (m_vk.vkCreateImageView(m_dev, &sfv, nullptr, &m_shadowFbView) != VK_SUCCESS) {
                return fail("vkCreateImageView(shadow framebuffer) failed");
            }
        }

        // Samplers: s0 (gLinearClamp, full mip chain), s1 (gAnisoWrap, 8x aniso), s2 (gShadowCmp, <= white border)
        {
            VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            sci.magFilter = VK_FILTER_LINEAR;
            sci.minFilter = VK_FILTER_LINEAR;
            sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.minLod = 0.0f;
            sci.maxLod = VK_LOD_CLAMP_NONE;
            if (m_vk.vkCreateSampler(m_dev, &sci, nullptr, &m_sampler) != VK_SUCCESS) {
                return fail("vkCreateSampler(s0 gLinearClamp) failed");
            }

            VkSamplerCreateInfo asci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            asci.magFilter = VK_FILTER_LINEAR;
            asci.minFilter = VK_FILTER_LINEAR;
            asci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            asci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
            asci.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
            asci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
            asci.anisotropyEnable = m_hasAniso ? VK_TRUE : VK_FALSE;
            asci.maxAnisotropy = m_maxAniso;
            asci.minLod = 0.0f;
            asci.maxLod = VK_LOD_CLAMP_NONE;
            if (m_vk.vkCreateSampler(m_dev, &asci, nullptr, &m_anisoWrapSampler) != VK_SUCCESS) {
                return fail("vkCreateSampler(s1 gAnisoWrap) failed");
            }

            VkSamplerCreateInfo csci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            csci.magFilter = VK_FILTER_LINEAR;
            csci.minFilter = VK_FILTER_LINEAR;
            csci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            csci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            csci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            csci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            csci.compareEnable = VK_TRUE;
            csci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            csci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
            csci.minLod = 0.0f;
            csci.maxLod = VK_LOD_CLAMP_NONE;
            if (m_vk.vkCreateSampler(m_dev, &csci, nullptr, &m_shadowCmpSampler) != VK_SUCCESS) {
                return fail("vkCreateSampler(s2 gShadowCmp) failed");
            }
        }

        // Command pool + primary command buffers
        VkCommandPoolCreateInfo cpci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = m_qFamily;
        if (m_vk.vkCreateCommandPool(m_dev, &cpci, nullptr, &m_cmdPool) != VK_SUCCESS) {
            return fail("vkCreateCommandPool failed");
        }

        VkCommandBufferAllocateInfo cbai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cbai.commandPool = m_cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = kFrames;
        if (m_vk.vkAllocateCommandBuffers(m_dev, &cbai, m_cmds) != VK_SUCCESS) {
            return fail("vkAllocateCommandBuffers failed");
        }

        // Transition shared render targets to valid initial read-only layouts once
        if (!InitSharedImageLayouts(outError)) {
            m_lastError = outError;
            return false;
        }

        // Persistent per-frame UBOs, MotionPair SSBO (t4), and Street streaming staging buffers
        const VkDeviceSize motionTotalBytes = m_motionStride * kFrames;
        if (!CreateBuffer(motionTotalBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_motionBuf)) {
            return fail("Failed to create Vulkan gMotion storage buffer");
        }
        if (m_vk.vkMapMemory(m_dev, m_motionBuf.mem, 0, motionTotalBytes, 0, (void**)&m_motionPtr) != VK_SUCCESS || !m_motionPtr) {
            return fail("Failed to map Vulkan gMotion storage buffer");
        }
        std::memset(m_motionPtr, 0, (size_t)motionTotalBytes);

        for (uint32_t i = 0; i < kFrames; ++i) {
            if (!CreateBuffer(m_frameStride * 7u, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_frameCbBuf[i]) ||
                !CreateBuffer(sizeof(HudCB), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_hudCbBuf[i]) ||
                !CreateBuffer(m_boneStride * kMaxNagiDraws, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_boneCbBuf[i]) ||
                !CreateBuffer(StreetStream::Batch::capacity, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_streetStageBuf[i])) {
                return fail("Failed to create Vulkan per-frame UBOs/staging buffers");
            }
            if (m_vk.vkMapMemory(m_dev, m_frameCbBuf[i].mem, 0, m_frameStride * 7u, 0, (void**)&m_frameCbPtr[i]) != VK_SUCCESS ||
                m_vk.vkMapMemory(m_dev, m_hudCbBuf[i].mem, 0, sizeof(HudCB), 0, (void**)&m_hudCbPtr[i]) != VK_SUCCESS ||
                m_vk.vkMapMemory(m_dev, m_boneCbBuf[i].mem, 0, m_boneStride * kMaxNagiDraws, 0, (void**)&m_boneCbPtr[i]) != VK_SUCCESS ||
                m_vk.vkMapMemory(m_dev, m_streetStageBuf[i].mem, 0, StreetStream::Batch::capacity, 0, (void**)&m_streetStagePtr[i]) != VK_SUCCESS) {
                return fail("Failed to map Vulkan per-frame UBOs/staging buffers");
            }
            std::memset(m_frameCbPtr[i], 0, (size_t)(m_frameStride * 7u));
            std::memset(m_hudCbPtr[i], 0, sizeof(HudCB));
            std::memset(m_boneCbPtr[i], 0, (size_t)(m_boneStride * kMaxNagiDraws));
        }

        // Pre-allocate screenshot readback staging buffer if screenshot capture is requested
        if (!cfg.screenshotPath.empty() && m_backCanCopy) {
            EnsureReadback();
        }

        // Create render passes, framebuffers, descriptor layouts/pools, and pre-compile ALL pipelines upfront
        if (!BuildRenderPassesAndPipelines(outError)) {
            m_lastError = outError;
            return false;
        }

        // Sync objects: per-in-flight acquire/fence (kFrames) + per-swapchain-image present semaphore
        VkSemaphoreCreateInfo semci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (uint32_t i = 0; i < kFrames; ++i) {
            if (m_vk.vkCreateSemaphore(m_dev, &semci, nullptr, &m_imgAvail[i]) != VK_SUCCESS ||
                m_vk.vkCreateFence(m_dev, &fci, nullptr, &m_inFlight[i]) != VK_SUCCESS) {
                return fail("Failed to create Vulkan sync primitives");
            }
        }
        m_renderDone.assign(m_swapImgs.size(), VK_NULL_HANDLE);
        for (size_t i = 0; i < m_renderDone.size(); ++i) {
            if (m_vk.vkCreateSemaphore(m_dev, &semci, nullptr, &m_renderDone[i]) != VK_SUCCESS) {
                return fail("Failed to create Vulkan present semaphores");
            }
        }

        if (!CreatePassTimers(outError)) {
            m_lastError = outError;
            return false;
        }

        if (m_crowd) {
            CrowdVulkanHost host{};
            host.device = m_dev;
            host.queue = m_queue;
            host.queueFamily = m_qFamily;
            host.getProc = m_vk.vkGetDeviceProcAddr;
            host.memory = m_memProps;
            host.color = m_sceneHdr.img;
            host.colorView = m_sceneHdr.view;
            host.depth = m_depth.img;
            host.depthView = m_depth.view;
            host.width = m_width;
            host.height = m_height;
            if (!m_crowdDraws.Initialize(host, *m_crowd, outError)) {
                m_lastError = outError;
                return false;
            }
        }

        m_initLoadMs = CrowdNowMs() - initStartMs;
        return true;
    }

    bool LoadScene(const SceneAssets& assets, std::string& outError) override {
        const double loadStartMs = CrowdNowMs();
        m_lastError.clear();

        auto fail = [&](const std::string& msg) {
            outError = msg;
            m_lastError = msg;
            return false;
        };

        if (m_dev == VK_NULL_HANDLE) return fail("Vulkan device not initialized");

        const uint64_t geomBytes = EstimateGeometryBytes(assets.geom, assets.studio);
        if (!assets.materials.CheckBudget(geomBytes, outError)) {
            m_lastError = outError;
            return false;
        }

        WaitIdle();
        if (m_tsPool != VK_NULL_HANDLE) {
            for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
        }
        DestroySceneResources();

        m_geom = assets.geom;
        m_sceneId = assets.id;
        m_usesRoadFilter = assets.usesRoadFilter;
        m_usesShadowPass = assets.usesShadowPass;
        m_usesStreetStream = assets.usesStreetStream;

        // Allocate dynamic solid instance buffers for scenes that override solid instances per frame
        if (assets.id != SceneId::Concert && !m_geom.solidInstances.empty()) {
            m_dynInstBytes = (VkDeviceSize)m_geom.solidInstances.size() * sizeof(InstanceData);
            for (uint32_t i = 0; i < kFrames; ++i) {
                if (!CreateBuffer(m_dynInstBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  m_dynInstBuf[i])) {
                    DestroySceneResources();
                    return fail("Failed to create Vulkan dynamic solid instance buffer");
                }
                if (m_vk.vkMapMemory(m_dev, m_dynInstBuf[i].mem, 0, m_dynInstBytes, 0, (void**)&m_dynInstPtr[i]) != VK_SUCCESS ||
                    !m_dynInstPtr[i]) {
                    DestroySceneResources();
                    return fail("Failed to map Vulkan dynamic solid instance buffer");
                }
                std::memcpy(m_dynInstPtr[i], m_geom.solidInstances.data(), (size_t)m_dynInstBytes);
            }
        }

        // Upload static geometry, optional Studio model, optional street texture, and MaterialBank (t5..t14)
        if (!UploadSceneAssets(assets, outError)) {
            DestroySceneResources();
            m_lastError = outError;
            return false;
        }

        // Update all per-frame descriptor sets (bindings 0..19) and optional mesh descriptor sets
        UpdateSceneDescriptors();

        m_cubeReady = false;
        m_passFrame = 0;
        m_sceneLoaded = true;
        m_lastSwitchUploadMs = CrowdNowMs() - loadStartMs;
        return true;
    }

    bool WarmupProbeFrame(const FrameInput& input, const StreetStream::Batch& batch) override {
        if (!m_sceneLoaded) {
            m_lastError = "WarmupProbeFrame called before LoadScene";
            return false;
        }
        m_tsSuppress = true;
        m_cubeReady = false;
        const bool ok = RenderFrame(input, batch, 0u, false, std::string());
        WaitIdle();
        m_tsSuppress = false;
        m_passFrame = 0;
        m_cubeReady = false;
        return ok;
    }

    bool RenderFrame(const FrameInput& input, const StreetStream::Batch& batch,
                     uint32_t /*frameIdx*/, bool captureBmp, const std::string& bmpPath) override {
        if (!m_sceneLoaded) {
            m_lastError = "RenderFrame called before LoadScene";
            return false;
        }

        const double frameStart = CrowdNowMs();
        const uint32_t fi = m_frameCounter % kFrames;
        m_vk.vkWaitForFences(m_dev, 1, &m_inFlight[fi], VK_TRUE, UINT64_MAX);
        m_vk.vkResetFences(m_dev, 1, &m_inFlight[fi]);

        uint32_t imgIdx = 0;
        if (m_swap) {
            VkResult ar = m_vk.vkAcquireNextImageKHR(m_dev, m_swap, UINT64_MAX, m_imgAvail[fi], VK_NULL_HANDLE, &imgIdx);
            if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
                m_lastError = "vkAcquireNextImageKHR failed";
                return false;
            }
        }

        m_times = FrameTimes{};
        m_times.waitMs = CrowdNowMs() - frameStart;

        CollectPassTimes(fi);

        const FrameCB& frameCb = input.cb;
        const bool isWorld = input.isStreetWorld;
        const bool roadFilter = (isWorld && m_usesRoadFilter);

        FrameCB cubeFaces[6];
        BuildCubemapFaceConstants(frameCb, m_cubeSize, cubeFaces);
        std::memcpy(m_frameCbPtr[fi], &frameCb, sizeof(FrameCB));
        for (uint32_t f = 0; f < 6u; ++f) {
            std::memcpy(m_frameCbPtr[fi] + (1u + f) * m_frameStride, &cubeFaces[f], sizeof(FrameCB));
        }
        std::memcpy(m_hudCbPtr[fi], &input.hud, sizeof(HudCB));

        const bool drawStudio = (!isWorld && m_studioLoaded && input.boneSetCount >= 2u);
        const uint32_t nagiCount = drawStudio ? std::min(input.boneSetCount, kMaxNagiDraws) : 0u;
        const uint32_t nagiHalf = nagiCount / 2u;
        for (uint32_t i = 0; i < nagiCount; ++i) {
            std::memcpy(m_boneCbPtr[fi] + i * m_boneStride, &input.bones[i], sizeof(BoneCB));
        }

        // Update per-frame MotionPair SSBO (t4)
        if (m_motionPtr && input.motionPairs && !input.motionPairs->empty()) {
            const size_t cnt = std::min<size_t>(input.motionPairs->size(), kMaxMotionVehicles);
            std::memcpy(m_motionPtr + fi * m_motionStride, input.motionPairs->data(),
                        cnt * sizeof(nagi::vehicle::MotionPair));
        }

        // Update per-frame dynamic solid instance buffer for Street/World (Concert keeps static m_geomBuf untouched)
        bool useDynSolidInst = false;
        if (input.solidInstancesOverride && !input.solidInstancesOverride->empty() &&
            m_dynInstBuf[fi].buf != VK_NULL_HANDLE && m_dynInstPtr[fi]) {
            const VkDeviceSize copyBytes = std::min<VkDeviceSize>(
                (VkDeviceSize)input.solidInstancesOverride->size() * sizeof(InstanceData),
                m_dynInstBytes);
            std::memcpy(m_dynInstPtr[fi], input.solidInstancesOverride->data(), (size_t)copyBytes);
            useDynSolidInst = true;
        }

        const VkBuffer     solidInstBuf = useDynSolidInst ? m_dynInstBuf[fi].buf : m_geomBuf.buf;
        const VkDeviceSize solidInstOff = useDynSolidInst ? 0u : m_solidInstOff;

        VkCommandBuffer cmd = m_cmds[fi];
        const double recordStart = CrowdNowMs();
        m_vk.vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        m_vk.vkBeginCommandBuffer(cmd, &bi);

        const bool recordTs = (m_tsPool != VK_NULL_HANDLE && !m_tsSuppress);
        if (recordTs) {
            m_vk.vkCmdResetQueryPool(cmd, m_tsPool, fi * kGpuStampCount, kGpuStampCount);
            Stamp(cmd, fi, 0u);
        }

        // Stage & copy incoming street atlas tiles when streaming is active
        if (batch.count > 0u && m_streetTex.img != VK_NULL_HANDLE && m_streetStagePtr[fi]) {
            batch.Stage(m_streetStagePtr[fi]);
            constexpr VkPipelineStageFlags kStreetStages =
                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            TransitionImage(cmd, m_streetTex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            kStreetStages, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy regions[StreetTile::visible]{};
            const uint32_t copyCount = std::min<uint32_t>(batch.count, StreetTile::visible);
            for (uint32_t j = 0; j < copyCount; ++j) {
                regions[j].bufferOffset = (VkDeviceSize)j * StreetTile::bytes;
                regions[j].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                regions[j].imageOffset = { 0, (int32_t)batch.tiles[j]->top(), 0 };
                regions[j].imageExtent = { StreetTile::width, StreetTile::rows, 1 };
            }
            m_vk.vkCmdCopyBufferToImage(cmd, m_streetStageBuf[fi].buf, m_streetTex.img,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copyCount, regions);
            TransitionImage(cmd, m_streetTex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, kStreetStages,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        }

        // Negative viewport height (Vulkan 1.1) matches D3D11/D3D12 Y-down & CW winding identically
        VkViewport vpFull{ 0.0f, (float)m_height, (float)m_width, -(float)m_height, 0.0f, 1.0f };
        VkRect2D   scFull{ { 0, 0 }, { m_width, m_height } };
        VkViewport vpHalf{ 0.0f, (float)m_halfH, (float)m_halfW, -(float)m_halfH, 0.0f, 1.0f };
        VkRect2D   scHalf{ { 0, 0 }, { m_halfW, m_halfH } };
        VkViewport vpCube{ 0.0f, (float)m_cubeSize, (float)m_cubeSize, -(float)m_cubeSize, 0.0f, 1.0f };
        VkRect2D   scCube{ { 0, 0 }, { m_cubeSize, m_cubeSize } };
        const VkRect2D scEmpty{ { 0, 0 }, { 0, 0 } };
        uint32_t   dynZero2[2] = { 0u, 0u };
        VkBuffer   vbs[2] = { m_geomBuf.buf, solidInstBuf };
        VkDeviceSize offs[2] = { m_vbOff, solidInstOff };

        const VkPipeline pSky        = isWorld ? m_pipeWorldSky        : m_pipeSky;
        const VkPipeline pScene      = isWorld ? m_pipeWorldScene      : m_pipeScene;
        const VkPipeline pMirror     = isWorld ? (roadFilter ? m_pipeWorldMirrorRoad : m_pipeWorldMirrorHdr) : m_pipeSceneMirror;
        const VkPipeline pFloorMain  = isWorld ? (roadFilter ? m_pipeWorldRoad : m_pipeWorldFloor) : m_pipeFloor;
        const VkPipeline pFloorCube  = isWorld ? m_pipeWorldFloor      : m_pipeFloor;
        const VkPipeline pGlassBack  = isWorld ? m_pipeWorldGlassBack  : m_pipeGlassBack;
        const VkPipeline pGlassFront = isWorld ? m_pipeWorldGlassFront : m_pipeGlassFront;
        const VkPipeline pVolumetric = isWorld ? m_pipeWorldVolumetric : m_pipeVolumetric;
        const VkPipeline pParticles  = isWorld ? m_pipeWorldParticles  : m_pipeParticles;
        const bool useMeshNagi = (m_meshPipelineReady && m_meshletBuf.buf != VK_NULL_HANDLE &&
                                  m_meshletCount > 0u && m_vk.vkCmdDrawMeshTasksEXT != nullptr);

        // ---- Pass S: Directional Shadow Map (0 us when inactive / Concert) ----
        if (isWorld && m_usesShadowPass && m_fbShadow != VK_NULL_HANDLE && m_pipeShadow != VK_NULL_HANDLE &&
            !m_geom.solidSlices.empty()) {
            VkClearValue sclear{};
            sclear.depthStencil = { 1.0f, 0 };
            VkViewport vpShadow{ 0.0f, (float)kShadowMapSize, (float)kShadowMapSize, -(float)kShadowMapSize, 0.0f, 1.0f };
            VkRect2D   scShadow{ { 0, 0 }, { kShadowMapSize, kShadowMapSize } };
            VkRenderPassBeginInfo srp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            srp.renderPass = m_rpShadow;
            srp.framebuffer = m_fbShadow;
            srp.renderArea = scShadow;
            srp.clearValueCount = 1;
            srp.pClearValues = &sclear;
            m_vk.vkCmdBeginRenderPass(cmd, &srp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpShadow);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scShadow);
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][13], 2, dynZero2);
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeShadow);
            m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
            m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
            for (const auto& sl : m_geom.solidSlices) {
                if (sl.indexCount > 0u && sl.instanceCount > 0u) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }
            m_vk.vkCmdEndRenderPass(cmd);
        }
        if (recordTs) Stamp(cmd, fi, GpuPass::Shadow);

        // ---- Pass C: Dynamic Reflection Cubemap ----
        CubeRange faces{ 0u, 6u };
        if (isWorld) {
            faces = DriveCubeRange(frameCb, m_cubeReady, m_crowd != nullptr);
        } else {
            faces = (m_crowd && m_cubeReady) ? CubeRange{ 0u, 0u } : CubeRange{ 0u, 6u };
        }
        m_cubeReady = true;
        for (uint32_t f = faces.first; f < faces.end; ++f) {
            const uint32_t faceFrameOff = (uint32_t)((1u + f) * m_frameStride);
            uint32_t faceDynZero[2] = { faceFrameOff, 0u };

            VkClearValue clears[2]{};
            clears[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
            clears[1].depthStencil = { 1.0f, 0 };
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = m_rpScene;
            rp.framebuffer = m_fbCube[f];
            rp.renderArea = scCube;
            rp.clearValueCount = 2;
            rp.pClearValues = clears;
            m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpCube);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scCube);
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][5], 2, faceDynZero);

            // Sky
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pSky);
            m_vk.vkCmdDraw(cmd, 3, 1, 0, 0);

            // Floor + Opaque
            vbs[1] = solidInstBuf;
            offs[1] = solidInstOff;
            m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
            m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
            if (m_geom.floorSlice.indexCount > 0u && m_geom.floorSlice.instanceCount > 0u) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pFloorCube);
                m_vk.vkCmdDrawIndexed(cmd, m_geom.floorSlice.indexCount, m_geom.floorSlice.instanceCount,
                                      m_geom.floorSlice.indexOffset, m_geom.floorSlice.vertexOffset,
                                      m_geom.floorSlice.instanceOffset);
            }
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pScene);
            for (const auto& sl : m_geom.solidSlices) {
                m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }

            // Live-skinned Studio dancers (Concert only)
            if (drawStudio) {
                if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scEmpty);
                if (useMeshNagi) {
                    m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagiMesh);
                    for (uint32_t i = nagiHalf; i < nagiCount; ++i) {
                        uint32_t dyn[2] = { faceFrameOff, (uint32_t)(i * m_boneStride) };
                        m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipeLayout, 0, 1, &m_meshDescSets[fi], 2, dyn);
                        m_vk.vkCmdDrawMeshTasksEXT(cmd, m_meshletGroups, 1, 1);
                    }
                } else {
                    m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagi);
                    VkBuffer nagiVb = m_nagiGeomBuf.buf;
                    VkDeviceSize nagiOff = m_nagiVbOff;
                    m_vk.vkCmdBindVertexBuffers(cmd, 0, 1, &nagiVb, &nagiOff);
                    m_vk.vkCmdBindIndexBuffer(cmd, m_nagiGeomBuf.buf, m_nagiIbOff, VK_INDEX_TYPE_UINT32);
                    for (uint32_t i = nagiHalf; i < nagiCount; ++i) {
                        uint32_t dyn[2] = { faceFrameOff, (uint32_t)(i * m_boneStride) };
                        m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][4], 2, dyn);
                        m_vk.vkCmdDrawIndexed(cmd, m_nagiIndexCount, 1, 0, 0, 0);
                    }
                }
                if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scCube);
            }

            // Glass + Volumetrics
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][5], 2, faceDynZero);
            vbs[1] = solidInstBuf;
            offs[1] = solidInstOff;
            m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
            m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
            if (!m_geom.glassSlices.empty()) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pGlassBack);
                for (const auto& sl : m_geom.glassSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pGlassFront);
                for (const auto& sl : m_geom.glassSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }
            if (!m_geom.volumetricSlices.empty()) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pVolumetric);
                for (const auto& sl : m_geom.volumetricSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }

            m_vk.vkCmdEndRenderPass(cmd);
        }
        if (recordTs) Stamp(cmd, fi, GpuPass::Cubemap);

        // ---- Pass 0+1a+1b+1c+1d+1e: Sky + Reflections + Floor/Road + Opaque + Character + Crowd + Glass + Volumetrics + Particles ----
        {
            VkClearValue clears[2]{};
            clears[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
            clears[1].depthStencil = { 1.0f, 0 };
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = m_rpScene;
            rp.framebuffer = m_fbScene;
            rp.renderArea = scFull;
            rp.clearValueCount = 2;
            rp.pClearValues = clears;
            m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpFull);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][3], 2, dynZero2);

            // Pass 0: Sky
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pSky);
            m_vk.vkCmdDraw(cmd, 3, 1, 0, 0);
            if (recordTs) Stamp(cmd, fi, GpuPass::Sky);

            vbs[1] = solidInstBuf;
            offs[1] = solidInstOff;

            // Pass 1a: Planar Mirror Reflections (either in-place on m_rpScene or half-res m_rpRoad when roadFilter)
            if (roadFilter) {
                m_vk.vkCmdEndRenderPass(cmd);
                VkRenderPassBeginInfo reflection = rp;
                reflection.renderPass = m_rpRoad;
                reflection.framebuffer = m_fbRoad;
                reflection.renderArea = scHalf;
                m_vk.vkCmdBeginRenderPass(cmd, &reflection, VK_SUBPASS_CONTENTS_INLINE);
                m_vk.vkCmdSetViewport(cmd, 0, 1, &vpHalf);
                m_vk.vkCmdSetScissor(cmd, 0, 1, &scHalf);
            }
            if (drawStudio || !m_geom.mirrorSlices.empty()) {
                if (drawStudio) {
                    if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scEmpty);
                    if (useMeshNagi) {
                        m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagiMesh);
                        for (uint32_t i = 0; i < nagiHalf; ++i) {
                            uint32_t dyn[2] = { 0u, (uint32_t)(i * m_boneStride) };
                            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipeLayout, 0, 1, &m_meshDescSets[fi], 2, dyn);
                            m_vk.vkCmdDrawMeshTasksEXT(cmd, m_meshletGroups, 1, 1);
                        }
                    } else {
                        m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagi);
                        VkBuffer nagiVb = m_nagiGeomBuf.buf;
                        VkDeviceSize nagiOff = m_nagiVbOff;
                        m_vk.vkCmdBindVertexBuffers(cmd, 0, 1, &nagiVb, &nagiOff);
                        m_vk.vkCmdBindIndexBuffer(cmd, m_nagiGeomBuf.buf, m_nagiIbOff, VK_INDEX_TYPE_UINT32);
                        for (uint32_t i = 0; i < nagiHalf; ++i) {
                            uint32_t dyn[2] = { 0u, (uint32_t)(i * m_boneStride) };
                            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][4], 2, dyn);
                            m_vk.vkCmdDrawIndexed(cmd, m_nagiIndexCount, 1, 0, 0, 0);
                        }
                    }
                    if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
                }
                if (!m_geom.mirrorSlices.empty()) {
                    m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][3], 2, dynZero2);
                    m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
                    m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
                    m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pMirror);
                    for (const auto& sl : m_geom.mirrorSlices) {
                        m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                }
                if (!roadFilter) {
                    VkClearAttachment ca{};
                    ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                    ca.clearValue.depthStencil = { 1.0f, 0 };
                    VkClearRect cr{ scFull, 0, 1 };
                    m_vk.vkCmdClearAttachments(cmd, 1, &ca, 1, &cr);
                }
            }
            if (roadFilter) {
                m_vk.vkCmdEndRenderPass(cmd);
                rp.renderPass = m_rpSceneLoad;
                m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
                m_vk.vkCmdSetViewport(cmd, 0, 1, &vpFull);
                m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Mirror);

            // Pass 1b: Mirror Floor / Filtered Wet Road
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1,
                                         &m_descSets[fi][roadFilter ? 12 : 3], 2, dynZero2);
            m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
            m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
            if (m_geom.floorSlice.indexCount > 0u && m_geom.floorSlice.instanceCount > 0u) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pFloorMain);
                m_vk.vkCmdDrawIndexed(cmd, m_geom.floorSlice.indexCount, m_geom.floorSlice.instanceCount,
                                      m_geom.floorSlice.indexOffset, m_geom.floorSlice.vertexOffset,
                                      m_geom.floorSlice.instanceOffset);
            }
            if (roadFilter) {
                m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][3], 2, dynZero2);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Floor);

            // Pass 1c: Opaque Geometry
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pScene);
            for (const auto& sl : m_geom.solidSlices) {
                m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Opaque);

            // Pass 1d: Hero Characters (Concert only)
            if (drawStudio) {
                if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scEmpty);
                if (useMeshNagi) {
                    m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagiMesh);
                    for (uint32_t i = nagiHalf; i < nagiCount; ++i) {
                        uint32_t dyn[2] = { 0u, (uint32_t)(i * m_boneStride) };
                        m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipeLayout, 0, 1, &m_meshDescSets[fi], 2, dyn);
                        m_vk.vkCmdDrawMeshTasksEXT(cmd, m_meshletGroups, 1, 1);
                    }
                } else {
                    m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeNagi);
                    VkBuffer nagiVb = m_nagiGeomBuf.buf;
                    VkDeviceSize nagiOff = m_nagiVbOff;
                    m_vk.vkCmdBindVertexBuffers(cmd, 0, 1, &nagiVb, &nagiOff);
                    m_vk.vkCmdBindIndexBuffer(cmd, m_nagiGeomBuf.buf, m_nagiIbOff, VK_INDEX_TYPE_UINT32);
                    for (uint32_t i = nagiHalf; i < nagiCount; ++i) {
                        uint32_t dyn[2] = { 0u, (uint32_t)(i * m_boneStride) };
                        m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][4], 2, dyn);
                        m_vk.vkCmdDrawIndexed(cmd, m_nagiIndexCount, 1, 0, 0, 0);
                    }
                }
                if (m_cfg.geomOnly) m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Character);

            // CPU-limited audience segment (Concert only)
            if (m_crowd && m_crowdFrame && !isWorld) {
                m_vk.vkCmdEndRenderPass(cmd);
                m_vk.vkEndCommandBuffer(cmd);
                VkSubmitInfo sceneSubmit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
                sceneSubmit.commandBufferCount = 1;
                sceneSubmit.pCommandBuffers = &cmd;
                const double t0 = CrowdNowMs();
                if (m_vk.vkQueueSubmit(m_queue, 1, &sceneSubmit, VK_NULL_HANDLE) != VK_SUCCESS) {
                    m_lastError = "vkQueueSubmit(scene) failed";
                    return false;
                }
                m_times.submitMs += CrowdNowMs() - t0;
                cmd = m_crowdDraws.Render(fi, *m_crowdFrame, m_times.submitMs, m_lastError);
                if (!cmd) return false;
                rp.renderPass = m_rpSceneLoad;
                m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
                m_vk.vkCmdSetViewport(cmd, 0, 1, &vpFull);
                m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Crowd);

            // Pass 1e: Glass + Volumetrics
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][3], 2, dynZero2);
            vbs[1] = solidInstBuf;
            offs[1] = solidInstOff;
            m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
            m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
            if (!m_geom.glassSlices.empty()) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pGlassBack);
                for (const auto& sl : m_geom.glassSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pGlassFront);
                for (const auto& sl : m_geom.glassSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Glass);

            if (!m_geom.volumetricSlices.empty()) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pVolumetric);
                for (const auto& sl : m_geom.volumetricSlices) {
                    m_vk.vkCmdDrawIndexed(cmd, sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Volumetrics);

            // Additive Particles (always restore vbs[1] = m_geomBuf.buf!)
            if (m_geom.particleQuad.indexCount > 0u && m_geom.particleQuad.instanceCount > 0u) {
                m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pParticles);
                vbs[1] = m_geomBuf.buf;
                offs[1] = m_partInstOff;
                m_vk.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
                m_vk.vkCmdBindIndexBuffer(cmd, m_geomBuf.buf, m_ibOff, VK_INDEX_TYPE_UINT32);
                m_vk.vkCmdDrawIndexed(cmd, m_geom.particleQuad.indexCount, m_geom.particleQuad.instanceCount,
                                      m_geom.particleQuad.indexOffset, m_geom.particleQuad.vertexOffset, 0);
            }
            if (recordTs) Stamp(cmd, fi, GpuPass::Particles);

            m_vk.vkCmdEndRenderPass(cmd);
        }

        // ---- Pass 2A & 2B: Full-Res SSSS + Bokeh DoF + Motion Blur ----
        auto runFullPostPass = [&](VkFramebuffer fb, VkPipeline pipe, VkDescriptorSet ds) {
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = m_rpHdr;
            rp.framebuffer = fb;
            rp.renderArea = scFull;
            m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpFull);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &ds, 2, dynZero2);
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            m_vk.vkCmdDraw(cmd, 3, 1, 0, 0);
            m_vk.vkCmdEndRenderPass(cmd);
        };

        const bool ssssActive = (!isWorld && frameCb.postParams1.x > 0.001f);
        if (ssssActive) {
            runFullPostPass(m_fbPostA, m_pipeSsssH, m_descSets[fi][6]);
            if (recordTs) Stamp(cmd, fi, GpuPass::SsssH);
            runFullPostPass(m_fbPostB, m_pipeSsssV, m_descSets[fi][7]);
            if (recordTs) Stamp(cmd, fi, GpuPass::SsssV);
        } else {
            if (recordTs) {
                Stamp(cmd, fi, GpuPass::SsssH);
                Stamp(cmd, fi, GpuPass::SsssV);
            }
        }
        runFullPostPass(m_fbPostA, isWorld ? m_pipeDofMotionWorld : m_pipeDofMotionConcert,
                        ssssActive ? m_descSets[fi][8] : m_descSets[fi][6]);
        if (recordTs) Stamp(cmd, fi, GpuPass::DofMotion);

        // ---- Pass 2C & 2D: Half-Res Gaussian Bloom + Anamorphic Flare / Ghosts ----
        auto runHalfPass = [&](VkFramebuffer fb, VkPipeline pipe, VkDescriptorSet ds) {
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = m_rpHdr;
            rp.framebuffer = fb;
            rp.renderArea = scHalf;
            m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpHalf);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scHalf);
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &ds, 2, dynZero2);
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            m_vk.vkCmdDraw(cmd, 3, 1, 0, 0);
            m_vk.vkCmdEndRenderPass(cmd);
        };

        runHalfPass(m_fbBloomA, m_pipeExtract, m_descSets[fi][11]);
        if (recordTs) Stamp(cmd, fi, GpuPass::BloomExtract);
        runHalfPass(m_fbBloomB, m_pipeBlurH,   m_descSets[fi][1]);
        runHalfPass(m_fbBloomA, m_pipeBlurV,   m_descSets[fi][2]);
        runHalfPass(m_fbBloomB, m_pipeBlurH,   m_descSets[fi][1]);
        runHalfPass(m_fbBloomA, m_pipeBlurV,   m_descSets[fi][2]);
        if (recordTs) Stamp(cmd, fi, GpuPass::BloomBlur);

        const bool simpleWorld = m_pipeCompositeWorldSimple && UseSimpleWorldComposite(isWorld, frameCb);
        if (!simpleWorld) runHalfPass(m_fbFlareA, m_pipeFlareExtract, m_descSets[fi][11]);
        if (recordTs) Stamp(cmd, fi, GpuPass::FlareExtract);
        if (!simpleWorld) runHalfPass(m_fbFlareB, m_pipeAnamBlurH,    m_descSets[fi][9]);
        if (recordTs) Stamp(cmd, fi, GpuPass::FlareBlur);
        if (!simpleWorld) runHalfPass(m_fbFlareA, m_pipeAnamGhosts,   m_descSets[fi][10]);
        if (recordTs) Stamp(cmd, fi, GpuPass::FlareGhosts);

        // ---- Pass 3: Final Composite + Display Encoding + GPU Glass HUD -> Backbuffer ----
        {
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = m_rpBack;
            rp.framebuffer = m_fbBack[imgIdx];
            rp.renderArea = scFull;
            m_vk.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            m_vk.vkCmdSetViewport(cmd, 0, 1, &vpFull);
            m_vk.vkCmdSetScissor(cmd, 0, 1, &scFull);
            // WorldSimple never reads t3. The flare image stays in its initial shader-read layout.
            m_vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeLayout, 0, 1, &m_descSets[fi][0], 2, dynZero2);
            m_vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                   simpleWorld ? m_pipeCompositeWorldSimple : (isWorld ? m_pipeCompositeWorld : m_pipeCompositeConcert));
            m_vk.vkCmdDraw(cmd, 3, 1, 0, 0);
            m_vk.vkCmdEndRenderPass(cmd);
        }
        if (recordTs) Stamp(cmd, fi, GpuPass::Composite);

        const bool doCapture = (captureBmp && !bmpPath.empty() && m_backCanCopy);
        if (doCapture) {
            EnsureReadback();
            if (m_readback.buf != VK_NULL_HANDLE) {
                const VkImageLayout postLayout = m_swap ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                if (m_swap) {
                    TransitionImage(cmd, m_swapImgs[imgIdx], VK_IMAGE_ASPECT_COLOR_BIT,
                                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                }
                VkBufferImageCopy reg{};
                reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                reg.imageExtent = { m_width, m_height, 1 };
                m_vk.vkCmdCopyImageToBuffer(cmd, m_swapImgs[imgIdx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readback.buf, 1, &reg);
                if (m_swap) {
                    TransitionImage(cmd, m_swapImgs[imgIdx], VK_IMAGE_ASPECT_COLOR_BIT,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, postLayout,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    VK_ACCESS_TRANSFER_READ_BIT, 0);
                }
            }
        }
        if (recordTs) {
            Stamp(cmd, fi, GpuPass::Capture);
            m_tsPending[fi] = true;
            m_tsFrameIdx[fi] = m_passFrame++;
            m_tsSceneKey[fi] = m_passLog->CurrentScene();
        }

        m_vk.vkEndCommandBuffer(cmd);
        m_times.recordMs = CrowdNowMs() - recordStart;

        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        if (m_swap) {
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &m_imgAvail[fi];
            si.pWaitDstStageMask = &waitStage;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &m_renderDone[imgIdx];
        }
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        const double submitStart = CrowdNowMs();
        if (m_vk.vkQueueSubmit(m_queue, 1, &si, m_inFlight[fi]) != VK_SUCCESS) {
            m_lastError = "vkQueueSubmit failed";
            return false;
        }
        m_times.submitMs += CrowdNowMs() - submitStart;

        if (doCapture && m_readback.buf != VK_NULL_HANDLE) {
            m_vk.vkWaitForFences(m_dev, 1, &m_inFlight[fi], VK_TRUE, UINT64_MAX);
            void* mapped = nullptr;
            if (m_vk.vkMapMemory(m_dev, m_readback.mem, 0, (VkDeviceSize)m_width * m_height * 4u, 0, &mapped) == VK_SUCCESS && mapped) {
                if (m_backFmt == VK_FORMAT_B8G8R8A8_UNORM || m_backFmt == VK_FORMAT_B8G8R8A8_SRGB) {
                    SaveBmpBGRA(bmpPath, m_width, m_height, (const uint8_t*)mapped, m_width * 4u);
                } else {
                    SaveBmpRGBA(bmpPath, m_width, m_height, (const uint8_t*)mapped, m_width * 4u);
                }
                m_vk.vkUnmapMemory(m_dev, m_readback.mem);
            }
        }

        if (m_swap) {
            VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &m_renderDone[imgIdx];
            pi.swapchainCount = 1;
            pi.pSwapchains = &m_swap;
            pi.pImageIndices = &imgIdx;
            const double presentStart = CrowdNowMs();
            VkResult pr = m_vk.vkQueuePresentKHR(m_queue, &pi);
            m_times.presentMs = CrowdNowMs() - presentStart;
            if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) {
                m_lastError = "vkQueuePresentKHR failed";
                return false;
            }
        } else if (!m_crowd) {
            m_vk.vkWaitForFences(m_dev, 1, &m_inFlight[fi], VK_TRUE, UINT64_MAX);
        }

        m_frameCounter++;
        return true;
    }

    void WaitIdle() override {
        if (m_dev && m_vk.vkDeviceWaitIdle) m_vk.vkDeviceWaitIdle(m_dev);
    }

    void Shutdown() override {
        WaitIdle();
        if (m_dev) {
            if (m_tsPool != VK_NULL_HANDLE) {
                for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
                m_vk.vkDestroyQueryPool(m_dev, m_tsPool, nullptr);
                m_tsPool = VK_NULL_HANDLE;
            }
            m_crowdDraws.Shutdown();
            DestroySceneResources();

            for (auto& sem : m_renderDone) {
                if (sem) { m_vk.vkDestroySemaphore(m_dev, sem, nullptr); sem = VK_NULL_HANDLE; }
            }
            m_renderDone.clear();
            for (uint32_t i = 0; i < kFrames; ++i) {
                if (m_inFlight[i])       { m_vk.vkDestroyFence(m_dev, m_inFlight[i], nullptr); m_inFlight[i] = VK_NULL_HANDLE; }
                if (m_imgAvail[i])       { m_vk.vkDestroySemaphore(m_dev, m_imgAvail[i], nullptr); m_imgAvail[i] = VK_NULL_HANDLE; }
                if (m_frameCbPtr[i])     { m_vk.vkUnmapMemory(m_dev, m_frameCbBuf[i].mem); m_frameCbPtr[i] = nullptr; }
                if (m_hudCbPtr[i])       { m_vk.vkUnmapMemory(m_dev, m_hudCbBuf[i].mem); m_hudCbPtr[i] = nullptr; }
                if (m_boneCbPtr[i])      { m_vk.vkUnmapMemory(m_dev, m_boneCbBuf[i].mem); m_boneCbPtr[i] = nullptr; }
                if (m_streetStagePtr[i]) { m_vk.vkUnmapMemory(m_dev, m_streetStageBuf[i].mem); m_streetStagePtr[i] = nullptr; }
                DestroyBuffer(m_frameCbBuf[i]);
                DestroyBuffer(m_hudCbBuf[i]);
                DestroyBuffer(m_boneCbBuf[i]);
                DestroyBuffer(m_streetStageBuf[i]);
            }
            if (m_motionPtr) { m_vk.vkUnmapMemory(m_dev, m_motionBuf.mem); m_motionPtr = nullptr; }
            DestroyBuffer(m_motionBuf);
            DestroyBuffer(m_readback);

            auto dp = [&](VkPipeline& p) { if (p) { m_vk.vkDestroyPipeline(m_dev, p, nullptr); p = VK_NULL_HANDLE; } };
            dp(m_pipeNagiMesh);
            dp(m_pipeCompositeWorldSimple); dp(m_pipeCompositeWorld); dp(m_pipeCompositeConcert);
            dp(m_pipeAnamGhosts); dp(m_pipeAnamBlurH); dp(m_pipeFlareExtract);
            dp(m_pipeDofMotionWorld); dp(m_pipeDofMotionConcert); dp(m_pipeSsssV); dp(m_pipeSsssH);
            dp(m_pipeBlurV); dp(m_pipeBlurH); dp(m_pipeExtract);
            dp(m_pipeShadow);
            dp(m_pipeWorldParticles); dp(m_pipeWorldVolumetric); dp(m_pipeWorldGlassFront); dp(m_pipeWorldGlassBack);
            dp(m_pipeWorldRoad); dp(m_pipeWorldFloor); dp(m_pipeWorldMirrorRoad); dp(m_pipeWorldMirrorHdr);
            dp(m_pipeWorldScene); dp(m_pipeWorldSky);
            dp(m_pipeParticles); dp(m_pipeVolumetric); dp(m_pipeGlassFront); dp(m_pipeGlassBack);
            dp(m_pipeNagi); dp(m_pipeSceneMirror); dp(m_pipeFloor); dp(m_pipeScene); dp(m_pipeSky);

            if (m_meshPipeLayout) { m_vk.vkDestroyPipelineLayout(m_dev, m_meshPipeLayout, nullptr); m_meshPipeLayout = VK_NULL_HANDLE; }
            if (m_meshDescPool)   { m_vk.vkDestroyDescriptorPool(m_dev, m_meshDescPool, nullptr); m_meshDescPool = VK_NULL_HANDLE; }
            if (m_meshDescLayout) { m_vk.vkDestroyDescriptorSetLayout(m_dev, m_meshDescLayout, nullptr); m_meshDescLayout = VK_NULL_HANDLE; }
            if (m_pipeLayout)     { m_vk.vkDestroyPipelineLayout(m_dev, m_pipeLayout, nullptr); m_pipeLayout = VK_NULL_HANDLE; }
            if (m_descPool)       { m_vk.vkDestroyDescriptorPool(m_dev, m_descPool, nullptr); m_descPool = VK_NULL_HANDLE; }
            if (m_descLayout)     { m_vk.vkDestroyDescriptorSetLayout(m_dev, m_descLayout, nullptr); m_descLayout = VK_NULL_HANDLE; }

            for (auto& fb : m_fbBack) { if (fb) m_vk.vkDestroyFramebuffer(m_dev, fb, nullptr); }
            m_fbBack.clear();
            for (uint32_t f = 0; f < 6u; ++f) {
                if (m_fbCube[f])           { m_vk.vkDestroyFramebuffer(m_dev, m_fbCube[f], nullptr); m_fbCube[f] = VK_NULL_HANDLE; }
                if (m_envCubeFaceViews[f]) { m_vk.vkDestroyImageView(m_dev, m_envCubeFaceViews[f], nullptr); m_envCubeFaceViews[f] = VK_NULL_HANDLE; }
            }
            if (m_fbShadow) { m_vk.vkDestroyFramebuffer(m_dev, m_fbShadow, nullptr); m_fbShadow = VK_NULL_HANDLE; }
            if (m_fbRoad)   { m_vk.vkDestroyFramebuffer(m_dev, m_fbRoad, nullptr);   m_fbRoad = VK_NULL_HANDLE; }
            if (m_fbFlareB) { m_vk.vkDestroyFramebuffer(m_dev, m_fbFlareB, nullptr); m_fbFlareB = VK_NULL_HANDLE; }
            if (m_fbFlareA) { m_vk.vkDestroyFramebuffer(m_dev, m_fbFlareA, nullptr); m_fbFlareA = VK_NULL_HANDLE; }
            if (m_fbPostB)  { m_vk.vkDestroyFramebuffer(m_dev, m_fbPostB, nullptr);  m_fbPostB = VK_NULL_HANDLE; }
            if (m_fbPostA)  { m_vk.vkDestroyFramebuffer(m_dev, m_fbPostA, nullptr);  m_fbPostA = VK_NULL_HANDLE; }
            if (m_fbBloomB) { m_vk.vkDestroyFramebuffer(m_dev, m_fbBloomB, nullptr); m_fbBloomB = VK_NULL_HANDLE; }
            if (m_fbBloomA) { m_vk.vkDestroyFramebuffer(m_dev, m_fbBloomA, nullptr); m_fbBloomA = VK_NULL_HANDLE; }
            if (m_fbScene)  { m_vk.vkDestroyFramebuffer(m_dev, m_fbScene, nullptr);  m_fbScene = VK_NULL_HANDLE; }

            if (m_rpBack)      { m_vk.vkDestroyRenderPass(m_dev, m_rpBack, nullptr);      m_rpBack = VK_NULL_HANDLE; }
            if (m_rpHdr)       { m_vk.vkDestroyRenderPass(m_dev, m_rpHdr, nullptr);       m_rpHdr = VK_NULL_HANDLE; }
            if (m_rpShadow)    { m_vk.vkDestroyRenderPass(m_dev, m_rpShadow, nullptr);    m_rpShadow = VK_NULL_HANDLE; }
            if (m_rpRoad)      { m_vk.vkDestroyRenderPass(m_dev, m_rpRoad, nullptr);      m_rpRoad = VK_NULL_HANDLE; }
            if (m_rpSceneLoad) { m_vk.vkDestroyRenderPass(m_dev, m_rpSceneLoad, nullptr); m_rpSceneLoad = VK_NULL_HANDLE; }
            if (m_rpScene)     { m_vk.vkDestroyRenderPass(m_dev, m_rpScene, nullptr);     m_rpScene = VK_NULL_HANDLE; }

            if (m_shadowCmpSampler) { m_vk.vkDestroySampler(m_dev, m_shadowCmpSampler, nullptr); m_shadowCmpSampler = VK_NULL_HANDLE; }
            if (m_anisoWrapSampler) { m_vk.vkDestroySampler(m_dev, m_anisoWrapSampler, nullptr); m_anisoWrapSampler = VK_NULL_HANDLE; }
            if (m_sampler)          { m_vk.vkDestroySampler(m_dev, m_sampler, nullptr);          m_sampler = VK_NULL_HANDLE; }
            if (m_cmdPool)          { m_vk.vkDestroyCommandPool(m_dev, m_cmdPool, nullptr);      m_cmdPool = VK_NULL_HANDLE; }

            if (m_shadowFbView) { m_vk.vkDestroyImageView(m_dev, m_shadowFbView, nullptr); m_shadowFbView = VK_NULL_HANDLE; }
            DestroyImage(m_shadowRt);
            DestroyImage(m_roadDepth);
            DestroyImage(m_road);
            DestroyImage(m_dummyCube);
            DestroyImage(m_envCube);
            DestroyImage(m_cubeDepth);
            DestroyImage(m_depth);
            DestroyImage(m_flareB);
            DestroyImage(m_flareA);
            DestroyImage(m_postHdrB);
            DestroyImage(m_postHdrA);
            DestroyImage(m_bloomB);
            DestroyImage(m_bloomA);
            DestroyImage(m_sceneHdr);

            m_meshPipelineReady = false;
            m_sm69PostActive = false;
            m_fp16SubgroupReady = false;
            m_demoteReady = false;
            m_meshExtReady = false;
            m_vkApi13 = false;
            m_hasAniso = false;
            m_hasBc = false;
            m_sceneLoaded = false;

            if (m_swap) {
                for (auto& v : m_swapViews) if (v) m_vk.vkDestroyImageView(m_dev, v, nullptr);
                m_vk.vkDestroySwapchainKHR(m_dev, m_swap, nullptr);
                m_swap = VK_NULL_HANDLE;
            } else {
                DestroyImage(m_offscreenBack);
            }
            m_swapViews.clear();
            m_swapImgs.clear();
            m_vk.vkDestroyDevice(m_dev, nullptr);
            m_dev = VK_NULL_HANDLE;
        }
        if (m_surface && m_inst) { m_vk.vkDestroySurfaceKHR(m_inst, m_surface, nullptr); m_surface = VK_NULL_HANDLE; }
        if (m_inst) { m_vk.vkDestroyInstance(m_inst, nullptr); m_inst = VK_NULL_HANDLE; }
        if (m_vk.dll) { FreeLibrary(m_vk.dll); m_vk.dll = nullptr; }
    }

private:
    bool CreatePassTimers(std::string& outError) {
        if (!m_passLog) return true;
        if (m_tsValidBits == 0 || m_tsPeriodNs <= 0.0f) {
            outError = "the queue family has no usable timestamps (timestampValidBits or timestampPeriod is 0)";
            return false;
        }
        VkQueryPoolCreateInfo qpci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = kFrames * kGpuStampCount;
        if (m_vk.vkCreateQueryPool(m_dev, &qpci, nullptr, &m_tsPool) != VK_SUCCESS) {
            outError = "vkCreateQueryPool(TIMESTAMP) failed";
            return false;
        }
        return true;
    }

    void Stamp(VkCommandBuffer cmd, uint32_t fi, uint32_t stampIdx) {
        if (m_tsPool == VK_NULL_HANDLE || m_tsSuppress) return;
        m_vk.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_tsPool, fi * kGpuStampCount + stampIdx);
    }
    void Stamp(VkCommandBuffer cmd, uint32_t fi, GpuPass p) { Stamp(cmd, fi, GpuStampIndex(p)); }

    void CollectPassTimes(uint32_t fi) {
        if (m_tsPool == VK_NULL_HANDLE || !m_tsPending[fi]) return;
        m_tsPending[fi] = false;
        uint64_t ticks[kGpuStampCount]{};
        if (m_vk.vkGetQueryPoolResults(m_dev, m_tsPool, fi * kGpuStampCount, kGpuStampCount,
                                       sizeof(ticks), ticks, sizeof(uint64_t),
                                       VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
            m_passLog->NoteDropped();
            return;
        }
        const uint64_t mask = (m_tsValidBits >= 64u) ? ~0ull : ((1ull << m_tsValidBits) - 1ull);
        const double toUs = (double)m_tsPeriodNs * 1e-3;
        double us[kGpuPassCount]{};
        for (uint32_t i = 0; i < kGpuPassCount; ++i) {
            const uint64_t a = ticks[i] & mask, b = ticks[i + 1u] & mask;
            if (b < a) {
                m_passLog->NoteDropped();
                return;
            }
            us[i] = (double)(b - a) * toUs;
        }
        const double totalUs = (double)((ticks[kGpuStampCount - 1u] & mask) - (ticks[0] & mask)) * toUs;
        m_passLog->AddFrame(m_tsFrameIdx[fi], m_tsSceneKey[fi], us, totalUs);
    }

    uint32_t FindMemoryType(uint32_t bits, VkMemoryPropertyFlags props) const {
        for (uint32_t i = 0; i < m_memProps.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (m_memProps.memoryTypes[i].propertyFlags & props) == props) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool CreateImageEx(uint32_t w, uint32_t h, uint32_t mipLevels, uint32_t arrayLayers,
                       VkFormat fmt, VkImageCreateFlags flags, VkImageUsageFlags usage,
                       VkImageAspectFlags aspect, VkImageViewType viewType, VkImageRes& out) {
        out = VkImageRes{};
        VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ici.flags = flags;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = { w, h, 1u };
        ici.mipLevels = std::max(1u, mipLevels);
        ici.arrayLayers = std::max(1u, arrayLayers);
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (m_vk.vkCreateImage(m_dev, &ici, nullptr, &out.img) != VK_SUCCESS) return false;

        VkMemoryRequirements mr{};
        m_vk.vkGetImageMemoryRequirements(m_dev, out.img, &mr);
        const uint32_t mt = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt == UINT32_MAX) {
            DestroyImage(out);
            return false;
        }
        VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = mt;
        if (m_vk.vkAllocateMemory(m_dev, &mai, nullptr, &out.mem) != VK_SUCCESS) {
            DestroyImage(out);
            return false;
        }
        if (m_vk.vkBindImageMemory(m_dev, out.img, out.mem, 0) != VK_SUCCESS) {
            DestroyImage(out);
            return false;
        }

        VkImageViewCreateInfo iv{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        iv.image = out.img;
        iv.viewType = viewType;
        iv.format = fmt;
        iv.subresourceRange = { aspect, 0, ici.mipLevels, 0, ici.arrayLayers };
        if (m_vk.vkCreateImageView(m_dev, &iv, nullptr, &out.view) != VK_SUCCESS) {
            DestroyImage(out);
            return false;
        }
        return true;
    }

    bool CreateImage(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                     VkImageAspectFlags aspect, VkImageRes& out) {
        return CreateImageEx(w, h, 1u, 1u, fmt, 0, usage, aspect, VK_IMAGE_VIEW_TYPE_2D, out);
    }

    bool CreateCubeImage(uint32_t sz, VkFormat fmt, VkImageUsageFlags usage,
                         VkImageRes& out, VkImageView* outFaceViews6) {
        if (!CreateImageEx(sz, sz, 1u, 6u, fmt, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, usage,
                           VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_CUBE, out)) {
            return false;
        }
        if (outFaceViews6) {
            for (uint32_t f = 0; f < 6u; ++f) {
                VkImageViewCreateInfo fv{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                fv.image = out.img;
                fv.viewType = VK_IMAGE_VIEW_TYPE_2D;
                fv.format = fmt;
                fv.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, f, 1 };
                if (m_vk.vkCreateImageView(m_dev, &fv, nullptr, &outFaceViews6[f]) != VK_SUCCESS) {
                    return false;
                }
            }
        }
        return true;
    }

    void DestroyImage(VkImageRes& r) {
        if (r.view) { m_vk.vkDestroyImageView(m_dev, r.view, nullptr); r.view = VK_NULL_HANDLE; }
        if (r.img)  { m_vk.vkDestroyImage(m_dev, r.img, nullptr); r.img = VK_NULL_HANDLE; }
        if (r.mem)  { m_vk.vkFreeMemory(m_dev, r.mem, nullptr); r.mem = VK_NULL_HANDLE; }
    }

    bool CreateBuffer(VkDeviceSize sz, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, VkBufRes& out) {
        out = VkBufRes{};
        VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = std::max<VkDeviceSize>(sz, 16u);
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (m_vk.vkCreateBuffer(m_dev, &bci, nullptr, &out.buf) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        m_vk.vkGetBufferMemoryRequirements(m_dev, out.buf, &mr);
        const uint32_t mt = FindMemoryType(mr.memoryTypeBits, props);
        if (mt == UINT32_MAX) {
            DestroyBuffer(out);
            return false;
        }
        VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = mt;
        if (m_vk.vkAllocateMemory(m_dev, &mai, nullptr, &out.mem) != VK_SUCCESS) {
            DestroyBuffer(out);
            return false;
        }
        if (m_vk.vkBindBufferMemory(m_dev, out.buf, out.mem, 0) != VK_SUCCESS) {
            DestroyBuffer(out);
            return false;
        }
        return true;
    }

    void DestroyBuffer(VkBufRes& r) {
        if (r.buf) { m_vk.vkDestroyBuffer(m_dev, r.buf, nullptr); r.buf = VK_NULL_HANDLE; }
        if (r.mem) { m_vk.vkFreeMemory(m_dev, r.mem, nullptr); r.mem = VK_NULL_HANDLE; }
    }

    void TransitionImage(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect,
                         VkImageLayout oldL, VkImageLayout newL,
                         VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                         VkAccessFlags srcAcc, VkAccessFlags dstAcc,
                         uint32_t layerCount = 1u, uint32_t mipLevels = 1u) {
        VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.oldLayout = oldL;
        b.newLayout = newL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = { aspect, 0, mipLevels, 0, layerCount };
        b.srcAccessMask = srcAcc;
        b.dstAccessMask = dstAcc;
        m_vk.vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    void EnsureReadback() {
        if (m_readback.buf != VK_NULL_HANDLE) return;
        CreateBuffer((VkDeviceSize)m_width * m_height * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_readback);
    }

    void DestroySceneResources() {
        if (!m_dev) return;
        for (uint32_t i = 0; i < kFrames; ++i) {
            if (m_dynInstPtr[i]) {
                m_vk.vkUnmapMemory(m_dev, m_dynInstBuf[i].mem);
                m_dynInstPtr[i] = nullptr;
            }
            DestroyBuffer(m_dynInstBuf[i]);
        }
        m_dynInstBytes = 0;

        DestroyBuffer(m_materialInfoBuf);
        DestroyBuffer(m_meshletBuf);
        DestroyBuffer(m_nagiGeomBuf);
        DestroyBuffer(m_geomBuf);

        DestroyImage(m_matFoliage);
        DestroyImage(m_matScreenRefl);
        DestroyImage(m_matDepthAo);
        DestroyImage(m_matSkyCube);
        DestroyImage(m_matRoomWindows);
        DestroyImage(m_matRough);
        DestroyImage(m_matNormal);
        DestroyImage(m_matBase);
        DestroyImage(m_matShadowDefault);
        DestroyImage(m_streetTex);
        DestroyImage(m_nagiAtlas);

        m_materialInfoBytes = 0;
        m_studioLoaded = false;
        m_nagiIndexCount = 0;
        m_meshletCount = 0;
        m_meshletGroups = 0;
        m_usesRoadFilter = false;
        m_usesShadowPass = false;
        m_usesStreetStream = false;
        m_sceneLoaded = false;
        m_geom = SceneGeometry{};
    }

    bool InitSharedImageLayouts(std::string& outError) {
        VkCommandBuffer cmd = m_cmds[0];
        m_vk.vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (m_vk.vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
            outError = "vkBeginCommandBuffer(init layouts) failed";
            return false;
        }

        // Clear dummy cubemap to black so descriptor reads are deterministic
        TransitionImage(cmd, m_dummyCube.img, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT, 6u, 1u);
        VkClearColorValue black{};
        VkImageSubresourceRange cubeRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
        m_vk.vkCmdClearColorImage(cmd, m_dummyCube.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &cubeRange);
        TransitionImage(cmd, m_dummyCube.img, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 6u, 1u);

        auto toColorRead = [&](VkImage img, uint32_t layers = 1u) {
            TransitionImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            0, VK_ACCESS_SHADER_READ_BIT, layers, 1u);
        };
        auto toDepthRead = [&](VkImage img) {
            TransitionImage(cmd, img, VK_IMAGE_ASPECT_DEPTH_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            0, VK_ACCESS_SHADER_READ_BIT, 1u, 1u);
        };

        toColorRead(m_sceneHdr.img);
        toColorRead(m_postHdrA.img);
        toColorRead(m_postHdrB.img);
        toColorRead(m_bloomA.img);
        toColorRead(m_bloomB.img);
        toColorRead(m_flareA.img);
        toColorRead(m_flareB.img);
        toColorRead(m_road.img);
        toColorRead(m_envCube.img, 6u);
        toDepthRead(m_depth.img);
        toDepthRead(m_cubeDepth.img);

        // Clear shadow map depth target to 1.0f (lit) so depth-comparison sampling is always deterministic
        TransitionImage(cmd, m_shadowRt.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT, 1u, 1u);
        VkClearDepthStencilValue clearOne{ 1.0f, 0u };
        VkImageSubresourceRange shadowRange{ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        m_vk.vkCmdClearDepthStencilImage(cmd, m_shadowRt.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &clearOne, 1, &shadowRange);
        TransitionImage(cmd, m_shadowRt.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 1u, 1u);

        if (m_vk.vkEndCommandBuffer(cmd) != VK_SUCCESS) {
            outError = "vkEndCommandBuffer(init layouts) failed";
            return false;
        }
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (m_vk.vkQueueSubmit(m_queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) {
            outError = "vkQueueSubmit(init layouts) failed";
            return false;
        }
        WaitIdle();
        return true;
    }

    struct PendingImageUpload {
        VkImage                        img = VK_NULL_HANDLE;
        uint32_t                       mipLevels = 1u;
        uint32_t                       arrayLayers = 1u;
        std::vector<VkBufferImageCopy> regions;
    };

    bool StageTextureImage(const TextureImage& src, VkImageViewType viewType, VkImageCreateFlags createFlags,
                           VkImageRes& outRes, std::vector<uint8_t>& stageBytes,
                           std::vector<PendingImageUpload>& uploads, std::string& outError) {
        if (!src.Valid()) {
            outError = "Cannot upload invalid MaterialBank TextureImage";
            return false;
        }
        if (IsBlockCompressedFormat(src.dxgiFormat) && !m_hasBc) {
            outError = std::string("Vulkan device lacks textureCompressionBC for format ") + DxgiFormatName(src.dxgiFormat);
            return false;
        }
        const VkFormat vkFmt = MapDxgiToVkFormat(src.dxgiFormat);
        if (vkFmt == VK_FORMAT_UNDEFINED) {
            outError = std::string("Unsupported MaterialBank DXGI format for Vulkan: ") + DxgiFormatName(src.dxgiFormat);
            return false;
        }
        if (!CreateImageEx(src.width, src.height, src.mipLevels, src.arraySize, vkFmt, createFlags,
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, viewType, outRes)) {
            outError = "Failed to allocate Vulkan MaterialBank image";
            return false;
        }

        PendingImageUpload up{};
        up.img = outRes.img;
        up.mipLevels = src.mipLevels;
        up.arrayLayers = src.arraySize;
        up.regions.reserve((size_t)src.mipLevels * src.arraySize);

        for (uint32_t s = 0; s < src.arraySize; ++s) {
            for (uint32_t m = 0; m < src.mipLevels; ++m) {
                const MipSlice& ms = src.subresources[src.SubresourceIndex(m, s)];
                const size_t alignedOff = (size_t)AlignUp((VkDeviceSize)stageBytes.size(), 16u);
                stageBytes.resize(alignedOff + ms.slicePitch);
                std::memcpy(stageBytes.data() + alignedOff, src.data.data() + ms.dataOffset, ms.slicePitch);

                VkBufferImageCopy reg{};
                reg.bufferOffset = (VkDeviceSize)alignedOff;
                reg.bufferRowLength = 0;
                reg.bufferImageHeight = 0;
                reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, s, 1u };
                reg.imageOffset = { 0, 0, 0 };
                reg.imageExtent = { ms.width, ms.height, 1u };
                up.regions.push_back(reg);
            }
        }
        uploads.push_back(std::move(up));
        return true;
    }

    bool StageTextureArrayBank(const TextureArrayBank& bank, const TextureImage& fallbackImg,
                               VkImageRes& outRes, std::vector<uint8_t>& stageBytes,
                               std::vector<PendingImageUpload>& uploads, std::string& outError) {
        if (bank.LayerCount() == 0u) {
            return StageTextureImage(fallbackImg, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, outRes, stageBytes, uploads, outError);
        }
        const MaterialArraySpec& spec = bank.Spec();
        if (IsBlockCompressedFormat(spec.dxgiFormat) && !m_hasBc) {
            outError = std::string("Vulkan device lacks textureCompressionBC for format ") + DxgiFormatName(spec.dxgiFormat);
            return false;
        }
        const VkFormat vkFmt = MapDxgiToVkFormat(spec.dxgiFormat);
        if (vkFmt == VK_FORMAT_UNDEFINED) {
            outError = std::string("Unsupported MaterialBank array DXGI format for Vulkan: ") + DxgiFormatName(spec.dxgiFormat);
            return false;
        }

        const uint32_t layers = bank.LayerCount();
        if (!CreateImageEx(spec.width, spec.height, spec.mipLevels, layers, vkFmt, 0,
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY, outRes)) {
            outError = "Failed to allocate Vulkan Texture2DArray image";
            return false;
        }

        PendingImageUpload up{};
        up.img = outRes.img;
        up.mipLevels = spec.mipLevels;
        up.arrayLayers = layers;
        up.regions.reserve((size_t)spec.mipLevels * layers);

        for (uint32_t l = 0; l < layers; ++l) {
            const TextureImage& img = bank.Layer(l);
            for (uint32_t m = 0; m < spec.mipLevels; ++m) {
                const MipSlice& ms = img.subresources[img.SubresourceIndex(m, 0u)];
                const size_t alignedOff = (size_t)AlignUp((VkDeviceSize)stageBytes.size(), 16u);
                stageBytes.resize(alignedOff + ms.slicePitch);
                std::memcpy(stageBytes.data() + alignedOff, img.data.data() + ms.dataOffset, ms.slicePitch);

                VkBufferImageCopy reg{};
                reg.bufferOffset = (VkDeviceSize)alignedOff;
                reg.bufferRowLength = 0;
                reg.bufferImageHeight = 0;
                reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, l, 1u };
                reg.imageOffset = { 0, 0, 0 };
                reg.imageExtent = { ms.width, ms.height, 1u };
                up.regions.push_back(reg);
            }
        }
        uploads.push_back(std::move(up));
        return true;
    }

    bool UploadSceneAssets(const SceneAssets& assets, std::string& outError) {
        const SceneGeometry& geom = assets.geom;
        const StudioModel* studio = assets.studio;

        const VkDeviceSize vbBytes = (VkDeviceSize)geom.vertices.size() * sizeof(Vertex);
        const VkDeviceSize ibBytes = (VkDeviceSize)geom.indices.size() * sizeof(uint32_t);
        const VkDeviceSize siBytes = (VkDeviceSize)geom.solidInstances.size() * sizeof(InstanceData);
        const VkDeviceSize piBytes = (VkDeviceSize)geom.particleInstances.size() * sizeof(InstanceData);

        m_vbOff = 0u;
        m_ibOff = AlignUp(vbBytes, 16u);
        m_solidInstOff = AlignUp(m_ibOff + ibBytes, 16u);
        m_partInstOff = AlignUp(m_solidInstOff + siBytes, 16u);
        const VkDeviceSize geomTotal = std::max<VkDeviceSize>(m_partInstOff + piBytes, 64u);

        VkBufRes geomStage{};
        VkBufRes nagiStage{};
        VkBufRes atlasStage{};
        VkBufRes meshletStage{};
        VkBufRes matInfoStage{};
        VkBufRes texStage{};

        auto cleanupStaging = [&]() {
            DestroyBuffer(texStage);
            DestroyBuffer(matInfoStage);
            DestroyBuffer(meshletStage);
            DestroyBuffer(atlasStage);
            DestroyBuffer(nagiStage);
            DestroyBuffer(geomStage);
        };

        if (!CreateBuffer(geomTotal, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, geomStage) ||
            !CreateBuffer(geomTotal, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_geomBuf)) {
            cleanupStaging();
            outError = "Failed to allocate Vulkan geometry buffers";
            return false;
        }
        {
            uint8_t* ptr = nullptr;
            if (m_vk.vkMapMemory(m_dev, geomStage.mem, 0, geomTotal, 0, (void**)&ptr) != VK_SUCCESS || !ptr) {
                cleanupStaging();
                outError = "Failed to map Vulkan geometry staging buffer";
                return false;
            }
            std::memset(ptr, 0, (size_t)geomTotal);
            if (vbBytes > 0) std::memcpy(ptr + m_vbOff, geom.vertices.data(), (size_t)vbBytes);
            if (ibBytes > 0) std::memcpy(ptr + m_ibOff, geom.indices.data(), (size_t)ibBytes);
            if (siBytes > 0) std::memcpy(ptr + m_solidInstOff, geom.solidInstances.data(), (size_t)siBytes);
            if (piBytes > 0) std::memcpy(ptr + m_partInstOff, geom.particleInstances.data(), (size_t)piBytes);
            m_vk.vkUnmapMemory(m_dev, geomStage.mem);
        }

        // Optional Studio character buffers, atlas, and meshlet SSBOs
        const bool hasStudio = (studio && studio->loaded && !studio->vertices.empty() &&
                                !studio->indices.empty() && studio->atlasSize > 0u && !studio->atlasRgba.empty());
        const bool hasMeshlets = (m_meshPipelineReady && hasStudio &&
                                  !studio->meshlets.empty() &&
                                  !studio->meshletVerts.empty() &&
                                  !studio->meshletPrims.empty());
        VkDeviceSize nagiTotal = 0;
        VkDeviceSize meshletTotal = 0;
        if (hasStudio) {
            const VkDeviceSize nagiVbBytes = (VkDeviceSize)studio->vertices.size() * sizeof(NagiVertex);
            const VkDeviceSize nagiIbBytes = (VkDeviceSize)studio->indices.size() * sizeof(uint32_t);
            m_nagiVbOff = 0u;
            m_nagiIbOff = AlignUp(nagiVbBytes, 16u);
            m_nagiIndexCount = (uint32_t)studio->indices.size();
            nagiTotal = m_nagiIbOff + nagiIbBytes;

            const VkDeviceSize atlasBytes = (VkDeviceSize)studio->atlasSize * studio->atlasSize * 4u;
            if (!CreateBuffer(nagiTotal, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, nagiStage) ||
                !CreateBuffer(nagiTotal, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_nagiGeomBuf) ||
                !CreateImage(studio->atlasSize, studio->atlasSize, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, m_nagiAtlas) ||
                !CreateBuffer(atlasBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, atlasStage)) {
                cleanupStaging();
                outError = "Failed to allocate Vulkan Nagi Studio buffers/atlas";
                return false;
            }
            uint8_t* nagiPtr = nullptr;
            m_vk.vkMapMemory(m_dev, nagiStage.mem, 0, nagiTotal, 0, (void**)&nagiPtr);
            std::memset(nagiPtr, 0, (size_t)nagiTotal);
            std::memcpy(nagiPtr + m_nagiVbOff, studio->vertices.data(), (size_t)nagiVbBytes);
            std::memcpy(nagiPtr + m_nagiIbOff, studio->indices.data(), (size_t)nagiIbBytes);
            m_vk.vkUnmapMemory(m_dev, nagiStage.mem);

            uint8_t* atlasPtr = nullptr;
            m_vk.vkMapMemory(m_dev, atlasStage.mem, 0, atlasBytes, 0, (void**)&atlasPtr);
            const size_t copyBytes = std::min<size_t>((size_t)atlasBytes, studio->atlasRgba.size());
            std::memcpy(atlasPtr, studio->atlasRgba.data(), copyBytes);
            if (copyBytes < (size_t)atlasBytes) {
                std::memset(atlasPtr + copyBytes, 0, (size_t)atlasBytes - copyBytes);
            }
            m_vk.vkUnmapMemory(m_dev, atlasStage.mem);

            if (hasMeshlets) {
                const VkDeviceSize ssboAlign = std::max<VkDeviceSize>(256u, m_ssboAlign);
                m_mlVertsBytes = (VkDeviceSize)studio->vertices.size() * sizeof(NagiVertex);
                m_mlDescBytes  = (VkDeviceSize)studio->meshlets.size() * sizeof(StudioMeshlet);
                m_mlVIdxBytes  = (VkDeviceSize)studio->meshletVerts.size() * sizeof(uint32_t);
                m_mlPIdxBytes  = (VkDeviceSize)studio->meshletPrims.size() * sizeof(uint32_t);

                m_mlVertsOff = 0u;
                m_mlDescOff  = AlignUp(m_mlVertsOff + m_mlVertsBytes, ssboAlign);
                m_mlVIdxOff  = AlignUp(m_mlDescOff  + m_mlDescBytes,  ssboAlign);
                m_mlPIdxOff  = AlignUp(m_mlVIdxOff  + m_mlVIdxBytes,  ssboAlign);
                meshletTotal = m_mlPIdxOff + m_mlPIdxBytes;
                m_meshletCount = (uint32_t)studio->meshlets.size();
                m_meshletGroups = (m_meshletCount + 31u) / 32u;

                if (!CreateBuffer(meshletTotal, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, meshletStage) ||
                    !CreateBuffer(meshletTotal, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_meshletBuf)) {
                    DestroyBuffer(meshletStage);
                    DestroyBuffer(m_meshletBuf);
                    m_meshletCount = 0u;
                    m_meshletGroups = 0u;
                    meshletTotal = 0u;
                } else {
                    uint8_t* mlPtr = nullptr;
                    m_vk.vkMapMemory(m_dev, meshletStage.mem, 0, meshletTotal, 0, (void**)&mlPtr);
                    std::memset(mlPtr, 0, (size_t)meshletTotal);
                    std::memcpy(mlPtr + m_mlVertsOff, studio->vertices.data(),     (size_t)m_mlVertsBytes);
                    std::memcpy(mlPtr + m_mlDescOff,  studio->meshlets.data(),     (size_t)m_mlDescBytes);
                    std::memcpy(mlPtr + m_mlVIdxOff,  studio->meshletVerts.data(), (size_t)m_mlVIdxBytes);
                    std::memcpy(mlPtr + m_mlPIdxOff,  studio->meshletPrims.data(), (size_t)m_mlPIdxBytes);
                    m_vk.vkUnmapMemory(m_dev, meshletStage.mem);
                }
            }
        }

        // Optional Street streaming atlas (256 x 5130)
        if (assets.usesStreetStream) {
            if (!CreateImage(StreetTile::width, StreetTile::rows * StreetTile::slots, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, m_streetTex)) {
                cleanupStaging();
                outError = "Failed to allocate Vulkan street streaming atlas";
                return false;
            }
        }

        // MaterialBank gMaterialInfo SSBO (t13)
        std::vector<MaterialInfoEntry> matInfo = assets.materials.materialInfo;
        if (matInfo.empty()) matInfo.push_back(MaterialInfoEntry{ 1.0f, 1.0f, 0.0f, 0.0f });
        m_materialInfoBytes = (VkDeviceSize)matInfo.size() * sizeof(MaterialInfoEntry);
        if (!CreateBuffer(m_materialInfoBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, matInfoStage) ||
            !CreateBuffer(m_materialInfoBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_materialInfoBuf)) {
            cleanupStaging();
            outError = "Failed to allocate Vulkan gMaterialInfo buffer";
            return false;
        }
        {
            uint8_t* ptr = nullptr;
            m_vk.vkMapMemory(m_dev, matInfoStage.mem, 0, m_materialInfoBytes, 0, (void**)&ptr);
            std::memcpy(ptr, matInfo.data(), (size_t)m_materialInfoBytes);
            m_vk.vkUnmapMemory(m_dev, matInfoStage.mem);
        }

        // MaterialBank textures (t5..t12) packed into one staging buffer
        // t5 (gShadowMap) uses genuine D32_SFLOAT 2D_ARRAY so depth-comparison sampling (gShadowCmp s2) is spec-valid.
        float defaultShadowDepth = 1.0f;
        if (assets.materials.defaultShadowMap.Valid() && assets.materials.defaultShadowMap.data.size() >= sizeof(float)) {
            std::memcpy(&defaultShadowDepth, assets.materials.defaultShadowMap.data.data(), sizeof(float));
        }
        if (!CreateImageEx(1u, 1u, 1u, 1u, VK_FORMAT_D32_SFLOAT, 0,
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY, m_matShadowDefault)) {
            cleanupStaging();
            outError = "Failed to allocate Vulkan default shadow depth image";
            return false;
        }

        std::vector<uint8_t> texStageData;
        std::vector<PendingImageUpload> texUploads;
        const TextureImage fbBase = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb, 58u, 60u, 64u, 255u);
        const TextureImage fbNorm = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8Unorm, 128u, 128u, 255u, 255u);
        const TextureImage fbRough = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8Unorm, 210u, 210u, 210u, 255u);
        const TextureImage fbRoom = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb, 24u, 28u, 36u, 255u);
        const TextureImage fbAo = assets.materials.defaultDepthAo.Valid()
            ? assets.materials.defaultDepthAo : MakeSolidTexture2DFloat32(1u, 1u, 1.0f);
        const TextureImage fbRefl = assets.materials.defaultScreenRefl.Valid()
            ? assets.materials.defaultScreenRefl : MakeSolidTexture2DFloat16x4(1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

        TextureImage skySrc = assets.materials.skyCube;
        if (!skySrc.Valid() || !skySrc.isCubemap || skySrc.arraySize != 6u) {
            MaterialBank tmpBank;
            tmpBank.InitializeSkyCubemap(1u);
            skySrc = std::move(tmpBank.skyCube);
        }

        if (!StageTextureArrayBank(assets.materials.matBase, fbBase, m_matBase, texStageData, texUploads, outError) ||
            !StageTextureArrayBank(assets.materials.matNormal, fbNorm, m_matNormal, texStageData, texUploads, outError) ||
            !StageTextureArrayBank(assets.materials.matRough, fbRough, m_matRough, texStageData, texUploads, outError) ||
            !StageTextureArrayBank(assets.materials.roomWindows, fbRoom, m_matRoomWindows, texStageData, texUploads, outError) ||
            !StageTextureImage(skySrc, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, m_matSkyCube, texStageData, texUploads, outError) ||
            !StageTextureImage(fbAo, VK_IMAGE_VIEW_TYPE_2D, 0, m_matDepthAo, texStageData, texUploads, outError) ||
            !StageTextureImage(assets.materials.foliageAtlas, VK_IMAGE_VIEW_TYPE_2D, 0, m_matFoliage, texStageData, texUploads, outError) ||
            !StageTextureImage(fbRefl, VK_IMAGE_VIEW_TYPE_2D, 0, m_matScreenRefl, texStageData, texUploads, outError)) {
            cleanupStaging();
            return false;
        }

        const VkDeviceSize texStageBytes = std::max<VkDeviceSize>((VkDeviceSize)texStageData.size(), 16u);
        if (!CreateBuffer(texStageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, texStage)) {
            cleanupStaging();
            outError = "Failed to allocate Vulkan MaterialBank staging buffer";
            return false;
        }
        {
            uint8_t* ptr = nullptr;
            m_vk.vkMapMemory(m_dev, texStage.mem, 0, texStageBytes, 0, (void**)&ptr);
            if (!texStageData.empty()) std::memcpy(ptr, texStageData.data(), texStageData.size());
            m_vk.vkUnmapMemory(m_dev, texStage.mem);
        }

        // Single batched upload command buffer
        VkCommandBuffer cmd = m_cmds[0];
        m_vk.vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (m_vk.vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
            cleanupStaging();
            outError = "vkBeginCommandBuffer(LoadScene) failed";
            return false;
        }

        VkBufferCopy geomCpy{ 0, 0, geomTotal };
        m_vk.vkCmdCopyBuffer(cmd, geomStage.buf, m_geomBuf.buf, 1, &geomCpy);

        VkBufferCopy matInfoCpy{ 0, 0, m_materialInfoBytes };
        m_vk.vkCmdCopyBuffer(cmd, matInfoStage.buf, m_materialInfoBuf.buf, 1, &matInfoCpy);

        if (hasStudio) {
            VkBufferCopy nagiCpy{ 0, 0, nagiTotal };
            m_vk.vkCmdCopyBuffer(cmd, nagiStage.buf, m_nagiGeomBuf.buf, 1, &nagiCpy);

            if (meshletStage.buf != VK_NULL_HANDLE && m_meshletBuf.buf != VK_NULL_HANDLE && meshletTotal > 0u) {
                VkBufferCopy mlCpy{ 0, 0, meshletTotal };
                m_vk.vkCmdCopyBuffer(cmd, meshletStage.buf, m_meshletBuf.buf, 1, &mlCpy);
            }

            TransitionImage(cmd, m_nagiAtlas.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy imgReg{};
            imgReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            imgReg.imageExtent = { studio->atlasSize, studio->atlasSize, 1 };
            m_vk.vkCmdCopyBufferToImage(cmd, atlasStage.buf, m_nagiAtlas.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &imgReg);
            TransitionImage(cmd, m_nagiAtlas.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        }

        if (m_streetTex.img != VK_NULL_HANDLE) {
            TransitionImage(cmd, m_streetTex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkClearColorValue zeroCol{};
            VkImageSubresourceRange streetRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            m_vk.vkCmdClearColorImage(cmd, m_streetTex.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zeroCol, 1, &streetRange);
            TransitionImage(cmd, m_streetTex.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        }

        // Clear default 1x1x1 D32_SFLOAT shadow map to defaultShadowDepth (1.0f) and transition to depth read-only
        TransitionImage(cmd, m_matShadowDefault.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT, 1u, 1u);
        VkClearDepthStencilValue clearDefShadow{ defaultShadowDepth, 0u };
        VkImageSubresourceRange defShadowRange{ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        m_vk.vkCmdClearDepthStencilImage(cmd, m_matShadowDefault.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &clearDefShadow, 1, &defShadowRange);
        TransitionImage(cmd, m_matShadowDefault.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 1u, 1u);

        for (const auto& up : texUploads) {
            TransitionImage(cmd, up.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT, up.arrayLayers, up.mipLevels);
            m_vk.vkCmdCopyBufferToImage(cmd, texStage.buf, up.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        (uint32_t)up.regions.size(), up.regions.data());
            TransitionImage(cmd, up.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, up.arrayLayers, up.mipLevels);
        }

        if (m_vk.vkEndCommandBuffer(cmd) != VK_SUCCESS) {
            cleanupStaging();
            outError = "vkEndCommandBuffer(LoadScene) failed";
            return false;
        }
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (m_vk.vkQueueSubmit(m_queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) {
            cleanupStaging();
            outError = "vkQueueSubmit(LoadScene) failed";
            return false;
        }
        WaitIdle();
        cleanupStaging();

        if (hasStudio) m_studioLoaded = true;
        return true;
    }

    void UpdateSceneDescriptors() {
        const VkImageView sceneT0 = (m_streetTex.view != VK_NULL_HANDLE) ? m_streetTex.view : m_bloomB.view;
        const VkImageView nagiT0  = (m_studioLoaded && m_nagiAtlas.view != VK_NULL_HANDLE) ? m_nagiAtlas.view : m_bloomA.view;

        // 14 hazard-free descriptor sets per frame (bindings 0..19):
        //  0: Composite (t0=postHdrA, t1=bloomA, t3=flareA)
        //  1: BloomBlurH (t0=bloomA -> writes bloomB)
        //  2: BloomBlurV (t0=bloomB -> writes bloomA)
        //  3: Main Scene (t0=streetTex/bloomB, t2=envCube -> writes sceneHdr/road)
        //  4: Nagi VS fallback (t0=nagiAtlas -> writes sceneHdr/envCube)
        //  5: Cubemap Capture (t0=streetTex/bloomB, t2=dummyCube -> writes envCube)
        //  6: SSSS_H / DoF (t0=sceneHdr, t1=depth -> writes postHdrA)
        //  7: SSSS_V (t0=postHdrA, t1=depth -> writes postHdrB)
        //  8: DoF+Motion (t0=postHdrB, t1=depth -> writes postHdrA)
        //  9: AnamBlurH (t0=flareA -> writes flareB)
        // 10: AnamGhosts (t0=flareB -> writes flareA)
        // 11: BloomExtract & FlareExtract (t0=postHdrA -> writes bloomA or flareA)
        // 12: World Road Floor (t0=streetTex/bloomB, t1=road, t2=envCube -> writes sceneHdr)
        // 13: Shadow Pass (t0=streetTex/bloomB, t5=matShadowDefault -> writes m_shadowRt)
        const VkImageView t0Views[kNumDescSets] = {
            m_postHdrA.view,
            m_bloomA.view,
            m_bloomB.view,
            sceneT0,
            nagiT0,
            sceneT0,
            m_sceneHdr.view,
            m_postHdrA.view,
            m_postHdrB.view,
            m_flareA.view,
            m_flareB.view,
            m_postHdrA.view,
            sceneT0,
            sceneT0,
        };
        const VkImageView t1Views[kNumDescSets] = {
            m_bloomA.view,
            m_sceneHdr.view,
            m_sceneHdr.view,
            m_bloomA.view,
            m_bloomA.view,
            m_bloomA.view,
            m_depth.view,
            m_depth.view,
            m_depth.view,
            m_postHdrA.view,
            m_postHdrA.view,
            m_bloomB.view,
            m_road.view,
            m_bloomA.view,
        };
        const VkImageLayout t1Layouts[kNumDescSets] = {
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkImageView t2CubeViews[kNumDescSets] = {
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_envCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_dummyCube.view,
            m_envCube.view,
            m_dummyCube.view,
        };
        const VkImageView t3Views[kNumDescSets] = {
            m_flareA.view,
            m_sceneHdr.view,
            m_sceneHdr.view,
            m_bloomB.view,
            m_bloomB.view,
            m_bloomB.view,
            m_bloomB.view,
            m_bloomB.view,
            m_bloomB.view,
            m_sceneHdr.view,
            m_sceneHdr.view,
            m_flareB.view,
            m_bloomB.view,
            m_bloomB.view,
        };

        const VkDescriptorImageInfo smpLinear{ m_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
        const VkDescriptorImageInfo smpAniso { m_anisoWrapSampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
        const VkDescriptorImageInfo smpShadow{ m_shadowCmpSampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };

        const VkDescriptorImageInfo imgShadowDefault{ VK_NULL_HANDLE, m_matShadowDefault.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgShadowActive {
            VK_NULL_HANDLE,
            m_usesShadowPass ? m_shadowRt.view : m_matShadowDefault.view,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        };
        const VkDescriptorImageInfo imgMatBase   { VK_NULL_HANDLE, m_matBase.view,        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgMatNormal { VK_NULL_HANDLE, m_matNormal.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgMatRough  { VK_NULL_HANDLE, m_matRough.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgRoomWin   { VK_NULL_HANDLE, m_matRoomWindows.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgSkyCube   { VK_NULL_HANDLE, m_matSkyCube.view,     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgDepthAo   { VK_NULL_HANDLE, m_matDepthAo.view,     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgFoliage{ VK_NULL_HANDLE, m_matFoliage.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo imgScreenRefl{ VK_NULL_HANDLE, m_matScreenRefl.view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorBufferInfo bufMatInfo  { m_materialInfoBuf.buf, 0, m_materialInfoBytes };

        for (uint32_t fi = 0; fi < kFrames; ++fi) {
            const VkDescriptorBufferInfo b0{ m_frameCbBuf[fi].buf, 0, sizeof(FrameCB) };
            const VkDescriptorBufferInfo b1{ m_hudCbBuf[fi].buf, 0, sizeof(HudCB) };
            const VkDescriptorBufferInfo b5{ m_boneCbBuf[fi].buf, 0, sizeof(BoneCB) };
            const VkDescriptorBufferInfo b8{ m_motionBuf.buf, fi * m_motionStride, kMotionFrameBytes };

            for (uint32_t s = 0; s < kNumDescSets; ++s) {
                const VkDescriptorImageInfo i0{ VK_NULL_HANDLE, t0Views[s], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo i1{ VK_NULL_HANDLE, t1Views[s], t1Layouts[s] };
                const VkDescriptorImageInfo i2{ VK_NULL_HANDLE, t2CubeViews[s], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo i3{ VK_NULL_HANDLE, t3Views[s], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo& iShadow = (s == 13u) ? imgShadowDefault : imgShadowActive;

                VkWriteDescriptorSet w[21]{};
                w[0]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr,       &b0,        nullptr };
                w[1]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         nullptr,       &b1,        nullptr };
                w[2]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &i0,           nullptr,    nullptr };
                w[3]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  3, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &i1,           nullptr,    nullptr };
                w[4]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  4, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,                &smpLinear,    nullptr,    nullptr };
                w[5]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  5, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr,       &b5,        nullptr };
                w[6]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  6, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &i2,           nullptr,    nullptr };
                w[7]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  7, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &i3,           nullptr,    nullptr };
                w[8]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr,       &b8,        nullptr };
                w[9]  = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s],  9, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,                &smpAniso,     nullptr,    nullptr };
                w[10] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 10, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,                &smpShadow,    nullptr,    nullptr };
                w[11] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 11, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &iShadow,      nullptr,    nullptr };
                w[12] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 12, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgMatBase,   nullptr,    nullptr };
                w[13] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 13, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgMatNormal, nullptr,    nullptr };
                w[14] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 14, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgMatRough,  nullptr,    nullptr };
                w[15] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 15, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgRoomWin,   nullptr,    nullptr };
                w[16] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 16, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgSkyCube,   nullptr,    nullptr };
                w[17] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 17, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgDepthAo,   nullptr,    nullptr };
                w[18] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 18, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &imgScreenRefl,nullptr,    nullptr };
                w[19] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 19, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr,       &bufMatInfo,nullptr };
                w[20] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descSets[fi][s], 20, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &imgFoliage, nullptr, nullptr };
                m_vk.vkUpdateDescriptorSets(m_dev, 21, w, 0, nullptr);
            }
        }

        // Update separate VK_EXT_mesh_shader descriptor sets whenever Studio meshlets are loaded
        if (m_meshPipelineReady && m_studioLoaded && m_meshletBuf.buf != VK_NULL_HANDLE && m_meshletCount > 0u) {
            const VkDescriptorImageInfo  mImg{ VK_NULL_HANDLE, m_nagiAtlas.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            const VkDescriptorImageInfo  mSmp{ m_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
            const VkDescriptorBufferInfo bVerts{ m_meshletBuf.buf, m_mlVertsOff, m_mlVertsBytes };
            const VkDescriptorBufferInfo bDescs{ m_meshletBuf.buf, m_mlDescOff,  m_mlDescBytes };
            const VkDescriptorBufferInfo bVIdx { m_meshletBuf.buf, m_mlVIdxOff,  m_mlVIdxBytes };
            const VkDescriptorBufferInfo bPIdx { m_meshletBuf.buf, m_mlPIdxOff,  m_mlPIdxBytes };

            for (uint32_t fi = 0; fi < kFrames; ++fi) {
                const VkDescriptorBufferInfo b0{ m_frameCbBuf[fi].buf, 0, sizeof(FrameCB) };
                const VkDescriptorBufferInfo b5{ m_boneCbBuf[fi].buf,  0, sizeof(BoneCB) };
                VkWriteDescriptorSet mw[8]{};
                mw[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &b0,     nullptr };
                mw[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          &mImg,   nullptr, nullptr };
                mw[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 4, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,                &mSmp,   nullptr, nullptr };
                mw[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 5, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &b5,     nullptr };
                mw[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 6, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &bVerts, nullptr };
                mw[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &bDescs, nullptr };
                mw[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &bVIdx,  nullptr };
                mw[7] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSets[fi], 9, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &bPIdx,  nullptr };
                m_vk.vkUpdateDescriptorSets(m_dev, 8, mw, 0, nullptr);
            }
        }
    }

    VkShaderModule MakeShader(const uint32_t* words, size_t bytes) {
        VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        ci.codeSize = bytes;
        ci.pCode = words;
        VkShaderModule sm = VK_NULL_HANDLE;
        return m_vk.vkCreateShaderModule(m_dev, &ci, nullptr, &sm) == VK_SUCCESS ? sm : VK_NULL_HANDLE;
    }

    bool BuildRenderPassesAndPipelines(std::string& outError) {
        // Render pass 1: SceneHDR + D32F, SceneLoad, and Half-Res Road (B10G11R11F + D32F)
        {
            VkAttachmentDescription atts[2]{};
            atts[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
            atts[0].samples = VK_SAMPLE_COUNT_1_BIT;
            atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            atts[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            atts[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            atts[1].format = VK_FORMAT_D32_SFLOAT;
            atts[1].samples = VK_SAMPLE_COUNT_1_BIT;
            atts[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            atts[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            atts[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

            VkAttachmentReference cref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            VkAttachmentReference dref{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = 1;
            sp.pColorAttachments = &cref;
            sp.pDepthStencilAttachment = &dref;

            VkSubpassDependency deps[2]{};
            deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
            deps[0].dstSubpass = 0;
            deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

            deps[1].srcSubpass = 0;
            deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

            VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            rpci.attachmentCount = 2; rpci.pAttachments = atts;
            rpci.subpassCount = 1; rpci.pSubpasses = &sp;
            rpci.dependencyCount = 2; rpci.pDependencies = deps;

            // Half-res road reflection render pass (B10G11R11F + D32F)
            atts[0].format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
            atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            atts[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpRoad) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(road) failed";
                return false;
            }

            // Main HDR scene render pass (RGBA16F + D32F)
            atts[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
            atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpScene) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(scene) failed";
                return false;
            }

            // Scene load render pass (resumes HDR + D32F after road reflection or crowd)
            for (VkAttachmentDescription& at : atts) {
                at.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                at.initialLayout = at.finalLayout;
            }
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpSceneLoad) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(scene load) failed";
                return false;
            }
        }

        // Render pass S: Depth-only directional shadow map (D32_SFLOAT)
        {
            VkAttachmentDescription datt{};
            datt.format = VK_FORMAT_D32_SFLOAT;
            datt.samples = VK_SAMPLE_COUNT_1_BIT;
            datt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            datt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            datt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            datt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            datt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            datt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

            VkAttachmentReference dref{ 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = 0;
            sp.pColorAttachments = nullptr;
            sp.pDepthStencilAttachment = &dref;

            VkSubpassDependency deps[2]{};
            deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
            deps[0].dstSubpass = 0;
            deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

            deps[1].srcSubpass = 0;
            deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            deps[1].srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            rpci.attachmentCount = 1; rpci.pAttachments = &datt;
            rpci.subpassCount = 1; rpci.pSubpasses = &sp;
            rpci.dependencyCount = 2; rpci.pDependencies = deps;
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpShadow) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(shadow) failed";
                return false;
            }
        }

        // Render pass 2: HDR Post / Bloom / Flare pass (single RGBA16F -> SHADER_READ_ONLY_OPTIMAL)
        {
            VkAttachmentDescription att{};
            att.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            VkAttachmentReference cref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = 1;
            sp.pColorAttachments = &cref;

            VkSubpassDependency deps[2]{};
            deps[0].srcSubpass = VK_SUBPASS_EXTERNAL; deps[0].dstSubpass = 0;
            deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

            deps[1].srcSubpass = 0; deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            rpci.attachmentCount = 1; rpci.pAttachments = &att;
            rpci.subpassCount = 1; rpci.pSubpasses = &sp;
            rpci.dependencyCount = 2; rpci.pDependencies = deps;
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpHdr) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(hdr) failed";
                return false;
            }
        }

        // Render pass 3: Final Backbuffer (PRESENT_SRC_KHR or TRANSFER_SRC_OPTIMAL)
        {
            VkAttachmentDescription att{};
            att.format = m_backFmt;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att.finalLayout = m_swap ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

            VkAttachmentReference cref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = 1;
            sp.pColorAttachments = &cref;

            VkSubpassDependency dep{};
            dep.srcSubpass = VK_SUBPASS_EXTERNAL; dep.dstSubpass = 0;
            dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

            VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            rpci.attachmentCount = 1; rpci.pAttachments = &att;
            rpci.subpassCount = 1; rpci.pSubpasses = &sp;
            rpci.dependencyCount = 1; rpci.pDependencies = &dep;
            if (m_vk.vkCreateRenderPass(m_dev, &rpci, nullptr, &m_rpBack) != VK_SUCCESS) {
                outError = "vkCreateRenderPass(back) failed";
                return false;
            }
        }

        // Framebuffers
        {
            VkImageView sv[2] = { m_sceneHdr.view, m_depth.view };
            VkFramebufferCreateInfo fb{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
            fb.renderPass = m_rpScene; fb.attachmentCount = 2; fb.pAttachments = sv;
            fb.width = m_width; fb.height = m_height; fb.layers = 1;
            if (m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbScene) != VK_SUCCESS) {
                outError = "vkCreateFramebuffer(scene) failed";
                return false;
            }

            VkImageView rv[2] = { m_road.view, m_roadDepth.view };
            fb.renderPass = m_rpRoad; fb.attachmentCount = 2; fb.pAttachments = rv;
            fb.width = m_halfW; fb.height = m_halfH; fb.layers = 1;
            if (m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbRoad) != VK_SUCCESS) {
                outError = "vkCreateFramebuffer(road) failed";
                return false;
            }

            fb.renderPass = m_rpShadow; fb.attachmentCount = 1; fb.pAttachments = &m_shadowFbView;
            fb.width = kShadowMapSize; fb.height = kShadowMapSize; fb.layers = 1;
            if (m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbShadow) != VK_SUCCESS) {
                outError = "vkCreateFramebuffer(shadow) failed";
                return false;
            }

            for (uint32_t f = 0; f < 6u; ++f) {
                VkImageView cv[2] = { m_envCubeFaceViews[f], m_cubeDepth.view };
                fb.renderPass = m_rpScene; fb.attachmentCount = 2; fb.pAttachments = cv;
                fb.width = m_cubeSize; fb.height = m_cubeSize; fb.layers = 1;
                if (m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbCube[f]) != VK_SUCCESS) {
                    outError = "vkCreateFramebuffer(cube) failed";
                    return false;
                }
            }

            fb.renderPass = m_rpHdr; fb.attachmentCount = 1; fb.width = m_width; fb.height = m_height;
            fb.pAttachments = &m_postHdrA.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbPostA);
            fb.pAttachments = &m_postHdrB.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbPostB);

            fb.renderPass = m_rpHdr; fb.attachmentCount = 1; fb.width = m_halfW; fb.height = m_halfH;
            fb.pAttachments = &m_bloomA.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbBloomA);
            fb.pAttachments = &m_bloomB.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbBloomB);
            fb.pAttachments = &m_flareA.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbFlareA);
            fb.pAttachments = &m_flareB.view;
            m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbFlareB);

            fb.renderPass = m_rpBack; fb.attachmentCount = 1; fb.width = m_width; fb.height = m_height;
            m_fbBack.resize(m_swapViews.size());
            for (size_t i = 0; i < m_swapViews.size(); ++i) {
                fb.pAttachments = &m_swapViews[i];
                m_vk.vkCreateFramebuffer(m_dev, &fb, nullptr, &m_fbBack[i]);
            }
        }

        // Frozen Extended Descriptor Set Layout (set 0, bindings 0..19 matching shaders_cb.hlsli 100%)
        constexpr VkShaderStageFlags kVsPs = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutBinding bindings[21] = {
            {  0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kVsPs,                        nullptr }, // b0 FrameCB
            {  1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // b1 HudCB
            {  2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, kVsPs,                        nullptr }, // t0 gTex0
            {  3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t1 gTex1
            {  4, VK_DESCRIPTOR_TYPE_SAMPLER,                1, kVsPs,                        nullptr }, // s0 gLinearClamp
            {  5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kVsPs,                        nullptr }, // b2 BoneCB
            {  6, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t2 gEnvCube
            {  7, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t3 gTex2
            {  8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, kVsPs,                        nullptr }, // t4 gMotion
            {  9, VK_DESCRIPTOR_TYPE_SAMPLER,                1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // s1 gAnisoWrap
            { 10, VK_DESCRIPTOR_TYPE_SAMPLER,                1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // s2 gShadowCmp
            { 11, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t5 gShadowMap
            { 12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t6 gMatBase
            { 13, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t7 gMatNormal
            { 14, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t8 gMatRough
            { 15, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t9 gRoomWindows
            { 16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t10 gSky
            { 17, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t11 gDepthAo
            { 18, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t12 gScreenRefl
            { 19, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t13 gMaterialInfo
            { 20, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // t14 gFoliageAtlas
        };

        VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        dslci.bindingCount = 21;
        dslci.pBindings = bindings;
        if (m_vk.vkCreateDescriptorSetLayout(m_dev, &dslci, nullptr, &m_descLayout) != VK_SUCCESS) {
            outError = "vkCreateDescriptorSetLayout failed";
            return false;
        }

        VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &m_descLayout;
        if (m_vk.vkCreatePipelineLayout(m_dev, &plci, nullptr, &m_pipeLayout) != VK_SUCCESS) {
            outError = "vkCreatePipelineLayout failed";
            return false;
        }

        const uint32_t totalSets = kFrames * kNumDescSets;
        VkDescriptorPoolSize sizes[5] = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         totalSets * 1u },
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, totalSets * 2u },
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          totalSets * 13u },
            { VK_DESCRIPTOR_TYPE_SAMPLER,                totalSets * 3u },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         totalSets * 2u },
        };
        VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        dpci.maxSets = totalSets;
        dpci.poolSizeCount = 5;
        dpci.pPoolSizes = sizes;
        if (m_vk.vkCreateDescriptorPool(m_dev, &dpci, nullptr, &m_descPool) != VK_SUCCESS) {
            outError = "vkCreateDescriptorPool failed";
            return false;
        }

        for (uint32_t fi = 0; fi < kFrames; ++fi) {
            VkDescriptorSetLayout layouts[kNumDescSets];
            for (uint32_t s = 0; s < kNumDescSets; ++s) layouts[s] = m_descLayout;
            VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            dsai.descriptorPool = m_descPool;
            dsai.descriptorSetCount = kNumDescSets;
            dsai.pSetLayouts = layouts;
            if (m_vk.vkAllocateDescriptorSets(m_dev, &dsai, m_descSets[fi]) != VK_SUCCESS) {
                outError = "vkAllocateDescriptorSets failed";
                return false;
            }
        }

        // Shader modules (Concert + World + Shadow + Post/Display)
        VkShaderModule smVsFull      = MakeShader(kSpv_VS_Fullscreen,      kSpv_VS_Fullscreen_Bytes);
        VkShaderModule smPsSky       = MakeShader(kSpv_PS_Sky,             kSpv_PS_Sky_Bytes);
        VkShaderModule smVsScene     = MakeShader(kSpv_VS_Scene,           kSpv_VS_Scene_Bytes);
        VkShaderModule smPsScene     = MakeShader(kSpv_PS_Scene,           kSpv_PS_Scene_Bytes);
        VkShaderModule smVsNagi      = MakeShader(kSpv_VS_Nagi,            kSpv_VS_Nagi_Bytes);
        VkShaderModule smPsNagi      = MakeShader(kSpv_PS_Nagi,            kSpv_PS_Nagi_Bytes);
        VkShaderModule smVsPart      = MakeShader(kSpv_VS_Particles,       kSpv_VS_Particles_Bytes);
        VkShaderModule smPsPart      = MakeShader(kSpv_PS_Particles,       kSpv_PS_Particles_Bytes);

        VkShaderModule smPsWorldSky  = MakeShader(kSpv_PS_WorldSky,        kSpv_PS_WorldSky_Bytes);
        VkShaderModule smVsWorld     = MakeShader(kSpv_VS_WorldScene,      kSpv_VS_WorldScene_Bytes);
        VkShaderModule smPsWorldRoad = MakeShader(kSpv_PS_WorldRoad,       kSpv_PS_WorldRoad_Bytes);
        VkShaderModule smPsWorld     = MakeShader(kSpv_PS_WorldScene,      kSpv_PS_WorldScene_Bytes);
        VkShaderModule smVsWorldPart = MakeShader(kSpv_VS_WorldParticles,  kSpv_VS_WorldParticles_Bytes);
        VkShaderModule smPsWorldPart = MakeShader(kSpv_PS_WorldParticles,  kSpv_PS_WorldParticles_Bytes);
        VkShaderModule smVsShadow    = MakeShader(kSpv_VS_Shadow,          kSpv_VS_Shadow_Bytes);
        VkShaderModule smPsShadow    = MakeShader(kSpv_PS_Shadow,          kSpv_PS_Shadow_Bytes);

        VkShaderModule smPsExt       = MakeShader(kSpv_PS_BloomExtract,    kSpv_PS_BloomExtract_Bytes);
        VkShaderModule smPsBH        = MakeShader(kSpv_PS_BloomBlurH,      kSpv_PS_BloomBlurH_Bytes);
        VkShaderModule smPsBV        = MakeShader(kSpv_PS_BloomBlurV,      kSpv_PS_BloomBlurV_Bytes);
        VkShaderModule smPsFlExt     = MakeShader(kSpv_PS_FlareExtract,    kSpv_PS_FlareExtract_Bytes);
        VkShaderModule smPsFlBH      = MakeShader(kSpv_PS_AnamorphicBlurH, kSpv_PS_AnamorphicBlurH_Bytes);
        VkShaderModule smPsSsssH     = MakeShader(kSpv_PS_SSSS_H,                    kSpv_PS_SSSS_H_Bytes);
        VkShaderModule smPsSsssV     = MakeShader(kSpv_PS_SSSS_V,                    kSpv_PS_SSSS_V_Bytes);
        VkShaderModule smPsDofC      = MakeShader(kSpv_PS_OpticsDofMotion_Concert,   kSpv_PS_OpticsDofMotion_Concert_Bytes);
        VkShaderModule smPsDofW      = MakeShader(kSpv_PS_OpticsDofMotion_World,     kSpv_PS_OpticsDofMotion_World_Bytes);
        VkShaderModule smPsGho       = MakeShader(kSpv_PS_AnamorphicGhosts,          kSpv_PS_AnamorphicGhosts_Bytes);
        VkShaderModule smPsCompC     = MakeShader(kSpv_PS_Composite_Concert,         kSpv_PS_Composite_Concert_Bytes);
        VkShaderModule smPsCompW     = MakeShader(kSpv_PS_Composite_World,           kSpv_PS_Composite_World_Bytes);
        VkShaderModule smPsCompWS    = MakeShader(kSpv_PS_Composite_WorldSimple,     kSpv_PS_Composite_WorldSimple_Bytes);

        VkVertexInputBindingDescription vib[2] = {
            { 0, sizeof(Vertex),       VK_VERTEX_INPUT_RATE_VERTEX },
            { 1, sizeof(InstanceData), VK_VERTEX_INPUT_RATE_INSTANCE },
        };
        VkVertexInputAttributeDescription via[7] = {
            { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,     0 },
            { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,    12 },
            { 2, 0, VK_FORMAT_R32G32_SFLOAT,       24 },
            { 3, 1, VK_FORMAT_R32G32B32A32_SFLOAT,  0 },
            { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 },
            { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32 },
            { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48 },
        };

        VkVertexInputBindingDescription nagiVib = { 0, sizeof(NagiVertex), VK_VERTEX_INPUT_RATE_VERTEX };
        VkVertexInputAttributeDescription nagiVia[7] = {
            { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,  0 },
            { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12 },
            { 2, 0, VK_FORMAT_R32G32_SFLOAT,    24 },
            { 3, 0, VK_FORMAT_R8G8B8A8_UNORM,   32 },
            { 4, 0, VK_FORMAT_R8G8B8A8_UINT,    36 },
            { 5, 0, VK_FORMAT_R8G8B8A8_UNORM,   40 },
            { 6, 0, VK_FORMAT_R8G8B8A8_UINT,    44 },
        };

        enum class ViMode { None, Scene, Nagi };
        enum class BlendMode { Opaque, Additive, AdditiveRgb, Alpha, AlphaRgb, FloorAlpha, DepthOnly };

        auto makePipe = [&](VkShaderModule vs, const char* vsEntry, VkShaderModule ps, const char* psEntry,
                            ViMode viMode, VkCullModeFlags cull, bool depthTest, bool depthWrite,
                            BlendMode blendMode, VkRenderPass rp, VkPipeline& outPipe) -> bool {
            if (!vs || !ps) return false;
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, vsEntry, nullptr };
            stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps, psEntry, nullptr };

            VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            if (viMode == ViMode::Scene) {
                vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = vib;
                vi.vertexAttributeDescriptionCount = 7; vi.pVertexAttributeDescriptions = via;
            } else if (viMode == ViMode::Nagi) {
                vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &nagiVib;
                vi.vertexAttributeDescriptionCount = 7; vi.pVertexAttributeDescriptions = nagiVia;
            }
            VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            vp.viewportCount = 1; vp.scissorCount = 1;

            VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;

            VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = cull;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1.0f;

            VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo dss{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
            dss.depthTestEnable = depthTest ? VK_TRUE : VK_FALSE;
            dss.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
            dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

            const VkColorComponentFlags kRgbMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
            VkPipelineColorBlendAttachmentState cba{};
            cba.colorWriteMask = kRgbMask | VK_COLOR_COMPONENT_A_BIT;
            if (blendMode == BlendMode::Additive || blendMode == BlendMode::AdditiveRgb) {
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
                if (blendMode == BlendMode::AdditiveRgb) cba.colorWriteMask = kRgbMask;
            } else if (blendMode == BlendMode::Alpha || blendMode == BlendMode::AlphaRgb || blendMode == BlendMode::FloorAlpha) {
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = (blendMode == BlendMode::FloorAlpha) ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
                if (blendMode == BlendMode::AlphaRgb) cba.colorWriteMask = kRgbMask;
            }
            VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            if (blendMode == BlendMode::DepthOnly) {
                cb.attachmentCount = 0;
                cb.pAttachments = nullptr;
            } else {
                cb.attachmentCount = 1;
                cb.pAttachments = &cba;
            }

            VkGraphicsPipelineCreateInfo pci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            pci.stageCount = 2; pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &dss;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &ds;
            pci.layout = m_pipeLayout;
            pci.renderPass = rp;
            pci.subpass = 0;
            return m_vk.vkCreateGraphicsPipelines(m_dev, VK_NULL_HANDLE, 1, &pci, nullptr, &outPipe) == VK_SUCCESS;
        };

        // Pre-compile ALL Concert + World + Base Post pipelines upfront
        bool ok =
            // Concert pipelines (1:1 frozen parity; m_pipeSceneMirror is strictly on m_rpScene)
            makePipe(smVsFull,  "VS_Fullscreen",     smPsSky,       "PS_Sky",            ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpScene, m_pipeSky) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  true,  BlendMode::Opaque,      m_rpScene, m_pipeScene) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_FRONT_BIT, true,  true,  BlendMode::Opaque,      m_rpScene, m_pipeSceneMirror) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  true,  BlendMode::FloorAlpha,  m_rpScene, m_pipeFloor) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_FRONT_BIT, true,  false, BlendMode::AlphaRgb,    m_rpScene, m_pipeGlassBack) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  false, BlendMode::AlphaRgb,    m_rpScene, m_pipeGlassFront) &&
            makePipe(smVsScene, "VS_Scene",          smPsScene,     "PS_Scene",          ViMode::Scene, VK_CULL_MODE_NONE,      true,  false, BlendMode::AdditiveRgb, m_rpScene, m_pipeVolumetric) &&
            makePipe(smVsNagi,  "VS_Nagi",           smPsNagi,      "PS_Nagi",           ViMode::Nagi,  VK_CULL_MODE_NONE,      true,  true,  BlendMode::Opaque,      m_rpScene, m_pipeNagi) &&
            makePipe(smVsPart,  "VS_Particles",      smPsPart,      "PS_Particles",      ViMode::Scene, VK_CULL_MODE_NONE,      true,  false, BlendMode::AdditiveRgb, m_rpScene, m_pipeParticles) &&

            // World (S1..S6) pipelines (separate mirror pipelines on m_rpScene and m_rpRoad)
            makePipe(smVsFull,      "VS_Fullscreen",     smPsWorldSky,  "PS_WorldSky",       ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpScene, m_pipeWorldSky) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  true,  BlendMode::Opaque,      m_rpScene, m_pipeWorldScene) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_FRONT_BIT, true,  true,  BlendMode::Opaque,      m_rpScene, m_pipeWorldMirrorHdr) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_FRONT_BIT, true,  true,  BlendMode::Opaque,      m_rpRoad,  m_pipeWorldMirrorRoad) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  true,  BlendMode::FloorAlpha,  m_rpScene, m_pipeWorldFloor) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorldRoad, "PS_WorldRoad",      ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  true,  BlendMode::FloorAlpha,  m_rpScene, m_pipeWorldRoad) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_FRONT_BIT, true,  false, BlendMode::AlphaRgb,    m_rpScene, m_pipeWorldGlassBack) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_BACK_BIT,  true,  false, BlendMode::AlphaRgb,    m_rpScene, m_pipeWorldGlassFront) &&
            makePipe(smVsWorld,     "VS_WorldScene",     smPsWorld,     "PS_WorldScene",     ViMode::Scene, VK_CULL_MODE_NONE,      true,  false, BlendMode::AdditiveRgb, m_rpScene, m_pipeWorldVolumetric) &&
            makePipe(smVsWorldPart, "VS_WorldParticles", smPsWorldPart, "PS_WorldParticles", ViMode::Scene, VK_CULL_MODE_NONE,      true,  false, BlendMode::AdditiveRgb, m_rpScene, m_pipeWorldParticles) &&

            // Base Post-Processing pipelines
            makePipe(smVsFull,  "VS_Fullscreen",     smPsExt,       "PS_BloomExtract",   ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpHdr,   m_pipeExtract) &&
            makePipe(smVsFull,  "VS_Fullscreen",     smPsBH,        "PS_BloomBlurH",     ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpHdr,   m_pipeBlurH) &&
            makePipe(smVsFull,  "VS_Fullscreen",     smPsBV,        "PS_BloomBlurV",     ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpHdr,   m_pipeBlurV) &&
            makePipe(smVsFull,  "VS_Fullscreen",     smPsFlExt,     "PS_FlareExtract",   ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpHdr,   m_pipeFlareExtract) &&
            makePipe(smVsFull,  "VS_Fullscreen",     smPsFlBH,      "PS_AnamorphicBlurH",ViMode::None,  VK_CULL_MODE_NONE,      false, false, BlendMode::Opaque,      m_rpHdr,   m_pipeAnamBlurH);

        // Directional Shadow pipeline: prefer SPIR-V 1.6 SM6.9 when supported, else SPIR-V 1.1 fallback
        const bool useSm69Shading = m_fp16SubgroupReady &&
            (m_cfg.enableMeshShaders || m_cfg.smTarget == ShaderModelTarget::Sm69 || m_cfg.smTarget == ShaderModelTarget::Sm68);
        if (ok) {
            bool shadowBuilt = false;
            if (useSm69Shading && m_demoteReady) {
                VkShaderModule smVsSh69 = MakeShader(kSpv_VS_Shadow_SM69, kSpv_VS_Shadow_SM69_Bytes);
                VkShaderModule smPsSh69 = MakeShader(kSpv_PS_Shadow_SM69, kSpv_PS_Shadow_SM69_Bytes);
                if (smVsSh69 && smPsSh69 &&
                    makePipe(smVsSh69, "VS_Shadow_SM69", smPsSh69, "PS_Shadow_SM69",
                             ViMode::Scene, VK_CULL_MODE_NONE, true, true, BlendMode::DepthOnly, m_rpShadow, m_pipeShadow)) {
                    shadowBuilt = true;
                }
                if (smVsSh69) m_vk.vkDestroyShaderModule(m_dev, smVsSh69, nullptr);
                if (smPsSh69) m_vk.vkDestroyShaderModule(m_dev, smPsSh69, nullptr);
            }
            if (!shadowBuilt) {
                ok = makePipe(smVsShadow, "VS_Shadow", smPsShadow, "PS_Shadow",
                              ViMode::Scene, VK_CULL_MODE_NONE, true, true, BlendMode::DepthOnly, m_rpShadow, m_pipeShadow);
            }
        }

        // Optical SSSS / DoF+Motion (Concert vs World) / Anamorphic Ghosts / Composite (Concert vs World):
        // prefer SPIR-V 1.6 FP16+WaveOp when supported
        m_sm69PostActive = false;
        if (ok && useSm69Shading) {
            VkShaderModule smVsFull69 = MakeShader(kSpv_VS_Fullscreen_SM69,              kSpv_VS_Fullscreen_SM69_Bytes);
            VkShaderModule smSsssH69  = MakeShader(kSpv_PS_SSSS_H_SM69,                  kSpv_PS_SSSS_H_SM69_Bytes);
            VkShaderModule smSsssV69  = MakeShader(kSpv_PS_SSSS_V_SM69,                  kSpv_PS_SSSS_V_SM69_Bytes);
            VkShaderModule smDofC69   = MakeShader(kSpv_PS_OpticsDofMotion_Concert_SM69, kSpv_PS_OpticsDofMotion_Concert_SM69_Bytes);
            VkShaderModule smDofW69   = MakeShader(kSpv_PS_OpticsDofMotion_World_SM69,   kSpv_PS_OpticsDofMotion_World_SM69_Bytes);
            VkShaderModule smGho69    = MakeShader(kSpv_PS_AnamorphicGhosts_SM69,        kSpv_PS_AnamorphicGhosts_SM69_Bytes);
            VkShaderModule smCompC69  = MakeShader(kSpv_PS_Composite_Concert_SM69,       kSpv_PS_Composite_Concert_SM69_Bytes);
            VkShaderModule smCompW69  = MakeShader(kSpv_PS_Composite_World_SM69,         kSpv_PS_Composite_World_SM69_Bytes);
            VkShaderModule smCompWS69 = MakeShader(kSpv_PS_Composite_WorldSimple_SM69,   kSpv_PS_Composite_WorldSimple_SM69_Bytes);
            if (smVsFull69 && smSsssH69 && smSsssV69 && smDofC69 && smDofW69 && smGho69 && smCompC69 && smCompW69 &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smSsssH69, "PS_SSSS_H_SM69",                  ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeSsssH) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smSsssV69, "PS_SSSS_V_SM69",                  ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeSsssV) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smDofC69,  "PS_OpticsDofMotion_Concert_SM69", ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeDofMotionConcert) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smDofW69,  "PS_OpticsDofMotion_World_SM69",   ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeDofMotionWorld) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smGho69,   "PS_AnamorphicGhosts_SM69",        ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeAnamGhosts) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smCompC69, "PS_Composite_Concert_SM69",       ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeConcert) &&
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smCompW69, "PS_Composite_World_SM69",         ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeWorld)) {
                m_sm69PostActive = true;
                makePipe(smVsFull69, "VS_Fullscreen_SM69", smCompWS69, "PS_Composite_WorldSimple_SM69",
                         ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeWorldSimple);
            } else {
                auto dp = [&](VkPipeline& p) { if (p) { m_vk.vkDestroyPipeline(m_dev, p, nullptr); p = VK_NULL_HANDLE; } };
                dp(m_pipeSsssH); dp(m_pipeSsssV);
                dp(m_pipeDofMotionConcert); dp(m_pipeDofMotionWorld);
                dp(m_pipeAnamGhosts);
                dp(m_pipeCompositeConcert); dp(m_pipeCompositeWorld);
            }
            VkShaderModule mods69[] = { smVsFull69, smSsssH69, smSsssV69, smDofC69, smDofW69, smGho69, smCompC69, smCompW69, smCompWS69 };
            for (auto sm : mods69) if (sm) m_vk.vkDestroyShaderModule(m_dev, sm, nullptr);
        }
        if (ok && !m_sm69PostActive) {
            ok = makePipe(smVsFull, "VS_Fullscreen", smPsSsssH, "PS_SSSS_H",                  ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeSsssH) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsSsssV, "PS_SSSS_V",                  ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeSsssV) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsDofC,  "PS_OpticsDofMotion_Concert", ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeDofMotionConcert) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsDofW,  "PS_OpticsDofMotion_World",   ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeDofMotionWorld) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsGho,   "PS_AnamorphicGhosts",        ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpHdr,  m_pipeAnamGhosts) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsCompC, "PS_Composite_Concert",       ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeConcert) &&
                 makePipe(smVsFull, "VS_Fullscreen", smPsCompW, "PS_Composite_World",         ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeWorld);
            if (ok)
                makePipe(smVsFull, "VS_Fullscreen", smPsCompWS, "PS_Composite_WorldSimple",
                         ViMode::None, VK_CULL_MODE_NONE, false, false, BlendMode::Opaque, m_rpBack, m_pipeCompositeWorldSimple);
        }
        if (ok && !m_pipeCompositeWorldSimple)
            std::fprintf(stderr, "  [Vulkan] Using the full World composite because the simple pipeline failed to load.\n");

        VkShaderModule mods[] = {
            smVsFull, smPsSky, smVsScene, smPsScene, smVsNagi, smPsNagi, smVsPart, smPsPart,
            smPsWorldSky, smVsWorld, smPsWorldRoad, smPsWorld, smVsWorldPart, smPsWorldPart, smVsShadow, smPsShadow,
            smPsExt, smPsBH, smPsBV, smPsFlExt, smPsFlBH, smPsSsssH, smPsSsssV, smPsDofC, smPsDofW, smPsGho, smPsCompC, smPsCompW, smPsCompWS
        };
        for (auto sm : mods) if (sm) m_vk.vkDestroyShaderModule(m_dev, sm, nullptr);
        if (!ok) {
            outError = "vkCreateGraphicsPipelines failed";
            return false;
        }

        // Pre-compile separate VK_EXT_mesh_shader pipeline (SPIR-V 1.6 Task + Mesh + Fragment) upfront
        m_meshPipelineReady = false;
        if (m_meshExtReady) {
            const VkShaderStageFlags kMeshCbStages =
                VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT;
            VkDescriptorSetLayoutBinding mb[8]{};
            mb[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kMeshCbStages, nullptr };
            mb[1] = { 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
            mb[2] = { 4, VK_DESCRIPTOR_TYPE_SAMPLER,                1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
            mb[3] = { 5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kMeshCbStages, nullptr };
            mb[4] = { 6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_MESH_BIT_EXT, nullptr };
            mb[5] = { 7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT, nullptr };
            mb[6] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_MESH_BIT_EXT, nullptr };
            mb[7] = { 9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_MESH_BIT_EXT, nullptr };

            VkDescriptorSetLayoutCreateInfo mdslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            mdslci.bindingCount = 8;
            mdslci.pBindings = mb;

            bool meshDescOk = (m_vk.vkCreateDescriptorSetLayout(m_dev, &mdslci, nullptr, &m_meshDescLayout) == VK_SUCCESS);
            if (meshDescOk) {
                VkPipelineLayoutCreateInfo mplci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
                mplci.setLayoutCount = 1;
                mplci.pSetLayouts = &m_meshDescLayout;
                meshDescOk = (m_vk.vkCreatePipelineLayout(m_dev, &mplci, nullptr, &m_meshPipeLayout) == VK_SUCCESS);
            }
            if (meshDescOk) {
                VkDescriptorPoolSize msizes[4] = {
                    { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kFrames * 2u },
                    { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          kFrames * 1u },
                    { VK_DESCRIPTOR_TYPE_SAMPLER,                kFrames * 1u },
                    { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         kFrames * 4u },
                };
                VkDescriptorPoolCreateInfo mdpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
                mdpci.maxSets = kFrames;
                mdpci.poolSizeCount = 4;
                mdpci.pPoolSizes = msizes;
                meshDescOk = (m_vk.vkCreateDescriptorPool(m_dev, &mdpci, nullptr, &m_meshDescPool) == VK_SUCCESS);
            }
            if (meshDescOk) {
                VkDescriptorSetLayout mlayouts[kFrames] = { m_meshDescLayout, m_meshDescLayout };
                VkDescriptorSetAllocateInfo mdsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
                mdsai.descriptorPool = m_meshDescPool;
                mdsai.descriptorSetCount = kFrames;
                mdsai.pSetLayouts = mlayouts;
                meshDescOk = (m_vk.vkAllocateDescriptorSets(m_dev, &mdsai, m_meshDescSets) == VK_SUCCESS);
            }

            if (meshDescOk) {
                VkShaderModule smAsNagi   = MakeShader(kSpv_AS_Nagi,      kSpv_AS_Nagi_Bytes);
                VkShaderModule smMsNagi   = MakeShader(kSpv_MS_Nagi,      kSpv_MS_Nagi_Bytes);
                VkShaderModule smPsNagi69 = MakeShader(kSpv_PS_Nagi_SM69, kSpv_PS_Nagi_SM69_Bytes);

                if (smAsNagi && smMsNagi && smPsNagi69) {
                    VkPipelineShaderStageCreateInfo mstages[3]{};
                    mstages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_TASK_BIT_EXT, smAsNagi,   "AS_Nagi",      nullptr };
                    mstages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_MESH_BIT_EXT, smMsNagi,   "MS_Nagi",      nullptr };
                    mstages[2] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, smPsNagi69, "PS_Nagi_SM69", nullptr };

                    VkPipelineViewportStateCreateInfo mvp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
                    mvp.viewportCount = 1;
                    mvp.scissorCount = 1;

                    VkDynamicState mdyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
                    VkPipelineDynamicStateCreateInfo mds{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
                    mds.dynamicStateCount = 2;
                    mds.pDynamicStates = mdyn;

                    VkPipelineRasterizationStateCreateInfo mrs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
                    mrs.polygonMode = VK_POLYGON_MODE_FILL;
                    mrs.cullMode = VK_CULL_MODE_NONE;
                    mrs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
                    mrs.lineWidth = 1.0f;

                    VkPipelineMultisampleStateCreateInfo mms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
                    mms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

                    VkPipelineDepthStencilStateCreateInfo mdss{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
                    mdss.depthTestEnable = VK_TRUE;
                    mdss.depthWriteEnable = VK_TRUE;
                    mdss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

                    VkPipelineColorBlendAttachmentState mcba{};
                    mcba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
                    VkPipelineColorBlendStateCreateInfo mcb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
                    mcb.attachmentCount = 1;
                    mcb.pAttachments = &mcba;

                    VkGraphicsPipelineCreateInfo mpci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
                    mpci.stageCount = 3;
                    mpci.pStages = mstages;
                    mpci.pVertexInputState = nullptr;
                    mpci.pInputAssemblyState = nullptr;
                    mpci.pViewportState = &mvp;
                    mpci.pRasterizationState = &mrs;
                    mpci.pMultisampleState = &mms;
                    mpci.pDepthStencilState = &mdss;
                    mpci.pColorBlendState = &mcb;
                    mpci.pDynamicState = &mds;
                    mpci.layout = m_meshPipeLayout;
                    mpci.renderPass = m_rpScene;
                    mpci.subpass = 0;

                    if (m_vk.vkCreateGraphicsPipelines(m_dev, VK_NULL_HANDLE, 1, &mpci, nullptr, &m_pipeNagiMesh) == VK_SUCCESS) {
                        m_meshPipelineReady = true;
                    }
                }

                if (smAsNagi)   m_vk.vkDestroyShaderModule(m_dev, smAsNagi, nullptr);
                if (smMsNagi)   m_vk.vkDestroyShaderModule(m_dev, smMsNagi, nullptr);
                if (smPsNagi69) m_vk.vkDestroyShaderModule(m_dev, smPsNagi69, nullptr);
            }
        }
        return true;
    }

    VkApi             m_vk{};
    BenchConfig       m_cfg{};
    GpuInfo           m_gpuInfo{};
    std::string       m_lastError;
    double            m_initLoadMs = 0.0;
    double            m_lastSwitchUploadMs = 0.0;

    CrowdSim*         m_crowd = nullptr;
    const CrowdFrame* m_crowdFrame = nullptr;
    CrowdVulkan       m_crowdDraws;
    FrameTimes        m_times{};

    SceneId           m_sceneId = SceneId::Concert;
    SceneGeometry     m_geom{};
    bool              m_sceneLoaded = false;
    bool              m_cubeReady = false;
    bool              m_usesRoadFilter = false;
    bool              m_usesShadowPass = false;
    bool              m_usesStreetStream = false;

    uint32_t          m_width = 0, m_height = 0, m_halfW = 0, m_halfH = 0, m_cubeSize = 384u;
    uint32_t          m_qFamily = 0;
    uint32_t          m_frameCounter = 0;
    bool              m_backCanCopy = false;

    VkInstance                       m_inst = VK_NULL_HANDLE;
    VkSurfaceKHR                     m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice                 m_phys = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memProps{};
    VkDevice                         m_dev = VK_NULL_HANDLE;
    VkQueue                          m_queue = VK_NULL_HANDLE;

    VkSwapchainKHR           m_swap = VK_NULL_HANDLE;
    VkFormat                 m_backFmt = VK_FORMAT_B8G8R8A8_UNORM;
    std::vector<VkImage>     m_swapImgs;
    std::vector<VkImageView> m_swapViews;
    VkImageRes               m_offscreenBack{};

    // Persistent shared render targets
    VkImageRes  m_sceneHdr{}, m_postHdrA{}, m_postHdrB{}, m_bloomA{}, m_bloomB{}, m_flareA{}, m_flareB{};
    VkImageRes  m_depth{}, m_cubeDepth{}, m_envCube{}, m_dummyCube{};
    VkImageRes  m_road{}, m_roadDepth{}, m_shadowRt{};
    VkImageView m_envCubeFaceViews[6]{};
    VkImageView m_shadowFbView = VK_NULL_HANDLE;

    // Scene-specific textures (destroyed & recreated in LoadScene)
    VkImageRes  m_nagiAtlas{}, m_streetTex{};
    VkImageRes  m_matShadowDefault{}, m_matBase{}, m_matNormal{}, m_matRough{};
    VkImageRes  m_matRoomWindows{}, m_matSkyCube{}, m_matDepthAo{}, m_matScreenRefl{}, m_matFoliage{};

    // Samplers (s0, s1, s2)
    VkSampler   m_sampler = VK_NULL_HANDLE;
    VkSampler   m_anisoWrapSampler = VK_NULL_HANDLE;
    VkSampler   m_shadowCmpSampler = VK_NULL_HANDLE;

    // Render passes & framebuffers
    VkRenderPass               m_rpScene = VK_NULL_HANDLE;
    VkRenderPass               m_rpSceneLoad = VK_NULL_HANDLE;
    VkRenderPass               m_rpRoad = VK_NULL_HANDLE;
    VkRenderPass               m_rpShadow = VK_NULL_HANDLE;
    VkRenderPass               m_rpHdr = VK_NULL_HANDLE;
    VkRenderPass               m_rpBack = VK_NULL_HANDLE;
    VkFramebuffer              m_fbScene = VK_NULL_HANDLE;
    VkFramebuffer              m_fbRoad = VK_NULL_HANDLE;
    VkFramebuffer              m_fbShadow = VK_NULL_HANDLE;
    VkFramebuffer              m_fbCube[6]{};
    VkFramebuffer              m_fbPostA = VK_NULL_HANDLE;
    VkFramebuffer              m_fbPostB = VK_NULL_HANDLE;
    VkFramebuffer              m_fbBloomA = VK_NULL_HANDLE;
    VkFramebuffer              m_fbBloomB = VK_NULL_HANDLE;
    VkFramebuffer              m_fbFlareA = VK_NULL_HANDLE;
    VkFramebuffer              m_fbFlareB = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> m_fbBack;

    // Extended descriptor layout (bindings 0..19)
    VkDescriptorSetLayout m_descLayout = VK_NULL_HANDLE;
    VkDescriptorPool      m_descPool = VK_NULL_HANDLE;
    VkDescriptorSet       m_descSets[kFrames][kNumDescSets]{};
    VkPipelineLayout      m_pipeLayout = VK_NULL_HANDLE;

    // Separate VK_EXT_mesh_shader layout
    VkDescriptorSetLayout m_meshDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool      m_meshDescPool = VK_NULL_HANDLE;
    VkDescriptorSet       m_meshDescSets[kFrames]{};
    VkPipelineLayout      m_meshPipeLayout = VK_NULL_HANDLE;

    // Concert pipelines
    VkPipeline m_pipeSky = VK_NULL_HANDLE;
    VkPipeline m_pipeScene = VK_NULL_HANDLE;
    VkPipeline m_pipeSceneMirror = VK_NULL_HANDLE;
    VkPipeline m_pipeFloor = VK_NULL_HANDLE;
    VkPipeline m_pipeGlassBack = VK_NULL_HANDLE;
    VkPipeline m_pipeGlassFront = VK_NULL_HANDLE;
    VkPipeline m_pipeVolumetric = VK_NULL_HANDLE;
    VkPipeline m_pipeNagi = VK_NULL_HANDLE;
    VkPipeline m_pipeNagiMesh = VK_NULL_HANDLE;
    VkPipeline m_pipeParticles = VK_NULL_HANDLE;

    // World (S1..S6) + Shadow pipelines
    VkPipeline m_pipeWorldSky = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldScene = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldMirrorHdr = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldMirrorRoad = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldFloor = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldRoad = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldGlassBack = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldGlassFront = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldVolumetric = VK_NULL_HANDLE;
    VkPipeline m_pipeWorldParticles = VK_NULL_HANDLE;
    VkPipeline m_pipeShadow = VK_NULL_HANDLE;

    // Shared Post & Display pipelines
    VkPipeline m_pipeExtract = VK_NULL_HANDLE;
    VkPipeline m_pipeBlurH = VK_NULL_HANDLE;
    VkPipeline m_pipeBlurV = VK_NULL_HANDLE;
    VkPipeline m_pipeSsssH = VK_NULL_HANDLE;
    VkPipeline m_pipeSsssV = VK_NULL_HANDLE;
    VkPipeline m_pipeDofMotionConcert = VK_NULL_HANDLE;
    VkPipeline m_pipeDofMotionWorld = VK_NULL_HANDLE;
    VkPipeline m_pipeFlareExtract = VK_NULL_HANDLE;
    VkPipeline m_pipeAnamBlurH = VK_NULL_HANDLE;
    VkPipeline m_pipeAnamGhosts = VK_NULL_HANDLE;
    VkPipeline m_pipeCompositeConcert = VK_NULL_HANDLE;
    VkPipeline m_pipeCompositeWorld = VK_NULL_HANDLE;
    VkPipeline m_pipeCompositeWorldSimple = VK_NULL_HANDLE;

    // GPU timestamp pass queries
    GpuPassLog*     m_passLog = nullptr;
    VkQueryPool     m_tsPool = VK_NULL_HANDLE;
    float           m_tsPeriodNs = 0.0f;
    uint32_t        m_tsValidBits = 0;
    bool            m_tsSuppress = false;
    bool            m_tsPending[kFrames]{};
    uint32_t        m_tsFrameIdx[kFrames]{};
    const char*     m_tsSceneKey[kFrames]{};
    uint32_t        m_passFrame = 0;

    // Command buffers & synchronization
    VkCommandPool            m_cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer          m_cmds[kFrames]{};
    VkSemaphore              m_imgAvail[kFrames]{};
    std::vector<VkSemaphore> m_renderDone;
    VkFence                  m_inFlight[kFrames]{};

    // Scene & persistent buffers
    VkBufRes     m_geomBuf{}, m_nagiGeomBuf{}, m_meshletBuf{}, m_materialInfoBuf{}, m_readback{};
    VkBufRes     m_motionBuf{};
    uint8_t*     m_motionPtr = nullptr;
    VkBufRes     m_dynInstBuf[kFrames]{};
    uint8_t*     m_dynInstPtr[kFrames]{};
    VkDeviceSize m_dynInstBytes = 0;
    VkDeviceSize m_materialInfoBytes = 0;

    VkDeviceSize m_vbOff = 0, m_ibOff = 0, m_solidInstOff = 0, m_partInstOff = 0;
    VkDeviceSize m_nagiVbOff = 0, m_nagiIbOff = 0;
    VkDeviceSize m_frameStride = 0, m_boneStride = 0, m_ssboAlign = 256u, m_motionStride = kMotionFrameBytes;
    VkDeviceSize m_mlVertsOff = 0, m_mlDescOff = 0, m_mlVIdxOff = 0, m_mlPIdxOff = 0;
    VkDeviceSize m_mlVertsBytes = 0, m_mlDescBytes = 0, m_mlVIdxBytes = 0, m_mlPIdxBytes = 0;
    uint32_t     m_nagiIndexCount = 0;
    uint32_t     m_meshletCount = 0;
    uint32_t     m_meshletGroups = 0;

    bool         m_studioLoaded = false;
    bool         m_vkApi13 = false;
    bool         m_hasAniso = false;
    float        m_maxAniso = 1.0f;
    bool         m_hasBc = false;
    bool         m_fp16SubgroupReady = false;
    bool         m_demoteReady = false;
    bool         m_sm69PostActive = false;
    bool         m_meshExtReady = false;
    bool         m_meshPipelineReady = false;

    VkBufRes     m_frameCbBuf[kFrames]{};
    VkBufRes     m_hudCbBuf[kFrames]{};
    VkBufRes     m_boneCbBuf[kFrames]{};
    VkBufRes     m_streetStageBuf[kFrames]{};
    uint8_t*     m_frameCbPtr[kFrames]{};
    uint8_t*     m_hudCbPtr[kFrames]{};
    uint8_t*     m_boneCbPtr[kFrames]{};
    uint8_t*     m_streetStagePtr[kFrames]{};
};

IBenchBackend* CreateVulkanBackend() { return new VulkanBackend(); }

} // namespace nagi
