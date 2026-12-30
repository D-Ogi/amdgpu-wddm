/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include "crowd.h"

#include <vulkan/vulkan.h>


namespace nagi {

// What the backend gives to CrowdVulkan. The scene target has the format R16G16B16A16_SFLOAT and the depth buffer D32_SFLOAT.
struct CrowdVulkanHost {
    VkDevice                         device = VK_NULL_HANDLE;
    VkQueue                          queue = VK_NULL_HANDLE;
    uint32_t                         queueFamily = 0;
    PFN_vkGetDeviceProcAddr          getProc = nullptr;
    VkPhysicalDeviceMemoryProperties memory{};
    VkImage                          color = VK_NULL_HANDLE;
    VkImageView                      colorView = VK_NULL_HANDLE;
    VkImage                          depth = VK_NULL_HANDLE;
    VkImageView                      depthView = VK_NULL_HANDLE;
    VkImageLayout                    depthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL; // before and after the crowd
    uint32_t                         width = 0, height = 0;
};

// Records and submits the draws of a CrowdFrame with Vulkan. Each command list is one primary command buffer, and each command
// buffer has its own render pass that loads the attachments.
// One draw = one 256 B constant block (dynamic offset) + one descriptor set with two images that is written for this draw.
class CrowdVulkan {
public:
    static constexpr uint32_t kFrames = 2;

    CrowdVulkan();
    ~CrowdVulkan();
    bool Initialize(const CrowdVulkanHost& host, CrowdSim& sim, std::string& outError);
    // The scene target is in SHADER_READ_ONLY_OPTIMAL and the depth buffer in depthLayout, before and after the call. The GPU must
    // be done with the last use of `frameIndex`. Returns an open command buffer for the rest of the frame, or null if it failed.
    VkCommandBuffer Render(uint32_t frameIndex, const CrowdFrame& frame, double& submitMs, std::string& outError);
    void Shutdown();

private:
    struct Api;
    struct Worker {
        VkCommandPool                pool = VK_NULL_HANDLE;
        std::vector<VkCommandBuffer> buffers;
        uint32_t                     used = 0;
    };

    bool            CreatePipelines(std::string& outError);
    bool            Upload(std::string& outError);
    bool            CreateBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible, VkBuffer& buffer, VkDeviceMemory& memory);
    uint32_t        MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    VkRenderPass    CreatePass(bool color, bool clearDepth);
    VkCommandBuffer Begin(Worker& w);
    void            Record(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t list, const CrowdFrame& frame);
    void            Barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                            VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess);

    CrowdVulkanHost      m_host;
    std::unique_ptr<Api> m_vk;
    CrowdSim*            m_sim = nullptr;
    uint32_t             m_maxDraws = 0, m_workers = 1;

    VkRenderPass          m_passMain = VK_NULL_HANDLE, m_passShadowClear = VK_NULL_HANDLE, m_passShadowLoad = VK_NULL_HANDLE;
    VkFramebuffer         m_fbScene = VK_NULL_HANDLE, m_fbShadow = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_frameLayout = VK_NULL_HANDLE, m_materialLayout = VK_NULL_HANDLE;
    VkPipelineLayout      m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline            m_pipelines[kCrowdPipes]{};
    VkSampler             m_sampler = VK_NULL_HANDLE;
    VkDescriptorPool      m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet       m_frameSets[kFrames]{};
    std::vector<VkDescriptorSet> m_materialSets; // [frame * maxDraws + draw]

    VkImage        m_shadow = VK_NULL_HANDLE;
    VkDeviceMemory m_shadowMemory = VK_NULL_HANDLE;
    VkImageView    m_shadowView = VK_NULL_HANDLE;
    VkImage        m_images[kCrowdMaterials * 2]{};
    VkImageView    m_views[kCrowdMaterials * 2]{};
    VkDeviceMemory m_imageMemory = VK_NULL_HANDLE;
    VkBuffer       m_geometry = VK_NULL_HANDLE;
    VkDeviceMemory m_geometryMemory = VK_NULL_HANDLE;
    VkDeviceSize   m_vbOffset[kCrowdMeshes]{}, m_ibOffset[kCrowdMeshes]{};
    uint32_t       m_indexCount[kCrowdMeshes]{};
    VkBuffer       m_constants = VK_NULL_HANDLE;
    VkDeviceMemory m_constantsMemory = VK_NULL_HANDLE;
    uint8_t*       m_constantsPtr = nullptr;

    std::vector<Worker>          m_pools; // [frame * workers + worker]
    std::vector<VkCommandBuffer> m_lists;
};

} // namespace nagi
