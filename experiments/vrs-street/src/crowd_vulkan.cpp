/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "crowd_vulkan.h"
#include "job_pool.h"
#include "shaders_spv.h"

#include <algorithm>
#include <cstring>

namespace nagi {

#define CROWD_VK_FUNCTIONS(X)                                                                                                   \
    X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) X(vkBindBufferMemory)    \
    X(vkBindImageMemory) X(vkCmdBeginRenderPass) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindPipeline)         \
    X(vkCmdBindVertexBuffers) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdDrawIndexed) X(vkCmdEndRenderPass)             \
    X(vkCmdPipelineBarrier) X(vkCmdSetScissor) X(vkCmdSetViewport) X(vkCreateBuffer) X(vkCreateCommandPool)                      \
    X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateFramebuffer) X(vkCreateGraphicsPipelines) X(vkCreateImage) \
    X(vkCreateImageView) X(vkCreatePipelineLayout) X(vkCreateRenderPass) X(vkCreateSampler) X(vkCreateShaderModule)              \
    X(vkDestroyBuffer) X(vkDestroyCommandPool) X(vkDestroyDescriptorPool) X(vkDestroyDescriptorSetLayout) X(vkDestroyFramebuffer) \
    X(vkDestroyImage) X(vkDestroyImageView) X(vkDestroyPipeline) X(vkDestroyPipelineLayout) X(vkDestroyRenderPass)               \
    X(vkDestroySampler) X(vkDestroyShaderModule) X(vkEndCommandBuffer) X(vkFreeMemory) X(vkGetBufferMemoryRequirements)          \
    X(vkGetImageMemoryRequirements) X(vkMapMemory) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandPool) X(vkUnmapMemory)    \
    X(vkUpdateDescriptorSets)

namespace {
constexpr VkPipelineStageFlags kDepthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags kDepthAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags kColorAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
} // namespace

struct CrowdVulkan::Api {
#define X(name) PFN_##name name = nullptr;
    CROWD_VK_FUNCTIONS(X)
#undef X
    bool Load(VkDevice dev, PFN_vkGetDeviceProcAddr get) {
#define X(name) name = (PFN_##name)get(dev, #name); if (!name) return false;
        CROWD_VK_FUNCTIONS(X)
#undef X
        return true;
    }
};

CrowdVulkan::CrowdVulkan() = default;
CrowdVulkan::~CrowdVulkan() { Shutdown(); }

uint32_t CrowdVulkan::MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < m_host.memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (m_host.memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}

bool CrowdVulkan::CreateBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible, VkBuffer& buffer, VkDeviceMemory& memory) {
    VkBufferCreateInfo ci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    ci.size = bytes;
    ci.usage = usage;
    if (m_vk->vkCreateBuffer(m_host.device, &ci, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    m_vk->vkGetBufferMemoryRequirements(m_host.device, buffer, &mr);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = MemoryType(mr.memoryTypeBits, hostVisible ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX || m_vk->vkAllocateMemory(m_host.device, &ai, nullptr, &memory) != VK_SUCCESS) return false;
    return m_vk->vkBindBufferMemory(m_host.device, buffer, memory, 0) == VK_SUCCESS;
}

void CrowdVulkan::Barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                          VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess) {
    VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = { aspect, 0, 1, 0, 1 };
    m_vk->vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// The layouts and the synchronization are only in Barrier, so each attachment keeps its attachment layout here.
VkRenderPass CrowdVulkan::CreatePass(bool color, bool clearDepth) {
    VkAttachmentDescription at[2]{};
    at[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    at[0].samples = VK_SAMPLE_COUNT_1_BIT;
    at[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at[0].initialLayout = at[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at[1] = at[0];
    at[1].format = VK_FORMAT_D32_SFLOAT;
    at[1].loadOp = clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    at[1].initialLayout = at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference cref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    const VkAttachmentReference dref{ color ? 1u : 0u, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = color ? 1u : 0u;
    sp.pColorAttachments = color ? &cref : nullptr;
    sp.pDepthStencilAttachment = &dref;
    VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    ci.attachmentCount = color ? 2u : 1u;
    ci.pAttachments = color ? at : &at[1];
    ci.subpassCount = 1;
    ci.pSubpasses = &sp;
    VkRenderPass rp = VK_NULL_HANDLE;
    return (m_vk->vkCreateRenderPass(m_host.device, &ci, nullptr, &rp) == VK_SUCCESS) ? rp : VK_NULL_HANDLE;
}
bool CrowdVulkan::Initialize(const CrowdVulkanHost& host, CrowdSim& sim, std::string& outError) {
    m_host = host;
    m_sim = &sim;
    m_maxDraws = sim.MaxDraws();
    m_workers = std::max(1u, sim.Config().recordThreads);
    m_vk = std::make_unique<Api>();
    if (!m_vk->Load(host.device, host.getProc)) { outError = "crowd: a Vulkan device function is missing"; return false; }
    m_passMain = CreatePass(true, false);
    m_passShadowClear = CreatePass(false, true);
    m_passShadowLoad = CreatePass(false, false);
    m_pools.resize((size_t)kFrames * m_workers);
    for (Worker& w : m_pools) {
        VkCommandPoolCreateInfo ci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        ci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        ci.queueFamilyIndex = host.queueFamily;
        if (m_vk->vkCreateCommandPool(host.device, &ci, nullptr, &w.pool) != VK_SUCCESS) { outError = "crowd: vkCreateCommandPool failed"; return false; }
    }
    m_lists.resize(std::max(1u, sim.Config().lists));
    if (!m_passMain || !m_passShadowClear || !m_passShadowLoad) { outError = "crowd: vkCreateRenderPass failed"; return false; }
    return CreatePipelines(outError) && Upload(outError);
}

bool CrowdVulkan::CreatePipelines(std::string& outError) {
    VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    bool ok = m_vk->vkCreateSampler(m_host.device, &sci, nullptr, &m_sampler) == VK_SUCCESS;

    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding frame[4] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, both, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 3, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
    };
    const VkDescriptorSetLayoutBinding material[2] = {
        { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
    };
    VkDescriptorSetLayoutCreateInfo lci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    lci.bindingCount = 4;
    lci.pBindings = frame;
    ok = ok && m_vk->vkCreateDescriptorSetLayout(m_host.device, &lci, nullptr, &m_frameLayout) == VK_SUCCESS;
    lci.bindingCount = 2;
    lci.pBindings = material;
    ok = ok && m_vk->vkCreateDescriptorSetLayout(m_host.device, &lci, nullptr, &m_materialLayout) == VK_SUCCESS;
    const VkDescriptorSetLayout sets[2] = { m_frameLayout, m_materialLayout };
    VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.setLayoutCount = 2;
    plci.pSetLayouts = sets;
    ok = ok && m_vk->vkCreatePipelineLayout(m_host.device, &plci, nullptr, &m_pipelineLayout) == VK_SUCCESS;
    if (!ok) { outError = "crowd: creation of the Vulkan layouts failed"; return false; }

    struct Shader { const uint32_t* code; size_t bytes; const char* entry; };
    const Shader vs[2] = { { kSpv_VS_Crowd, kSpv_VS_Crowd_Bytes, "VS_Crowd" }, { kSpv_VS_CrowdShadow, kSpv_VS_CrowdShadow_Bytes, "VS_CrowdShadow" } };
    const Shader ps[4] = { { kSpv_PS_CrowdCloth, kSpv_PS_CrowdCloth_Bytes, "PS_CrowdCloth" }, { kSpv_PS_CrowdSkin, kSpv_PS_CrowdSkin_Bytes, "PS_CrowdSkin" },
                           { kSpv_PS_CrowdStage, kSpv_PS_CrowdStage_Bytes, "PS_CrowdStage" }, { kSpv_PS_CrowdGlow, kSpv_PS_CrowdGlow_Bytes, "PS_CrowdGlow" } };
    auto module = [&](const Shader& s) {
        VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        ci.codeSize = s.bytes;
        ci.pCode = s.code;
        VkShaderModule m = VK_NULL_HANDLE;
        m_vk->vkCreateShaderModule(m_host.device, &ci, nullptr, &m);
        return m;
    };
    for (uint32_t p = 0; p < kCrowdPipes && ok; ++p) {
        const bool shadow = (p == kPipeShadow);
        const Shader& v = vs[shadow ? 1 : 0];
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, module(v), v.entry, nullptr };
        if (!shadow) stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module(ps[p]), ps[p].entry, nullptr };
        const VkVertexInputBindingDescription vb{ 0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX };
        const VkVertexInputAttributeDescription va[3] = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12 }, { 2, 0, VK_FORMAT_R32G32_SFLOAT, 24 } };
        VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &vb;
        vi.vertexAttributeDescriptionCount = shadow ? 1u : 3u;
        vi.pVertexAttributeDescriptions = va;
        VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_BACK_BIT;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        rs.depthBiasEnable = shadow ? VK_TRUE : VK_FALSE;
        rs.depthBiasSlopeFactor = shadow ? 1.5f : 0.0f;
        VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        cb.attachmentCount = shadow ? 0u : 1u;
        cb.pAttachments = &ba;
        const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo gp{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        gp.stageCount = shadow ? 1u : 2u;
        gp.pStages = stages;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dy;
        gp.layout = m_pipelineLayout;
        gp.renderPass = shadow ? m_passShadowLoad : m_passMain;
        ok = m_vk->vkCreateGraphicsPipelines(m_host.device, VK_NULL_HANDLE, 1, &gp, nullptr, &m_pipelines[p]) == VK_SUCCESS;
        for (const auto& s : stages) if (s.module) m_vk->vkDestroyShaderModule(m_host.device, s.module, nullptr);
    }
    if (!ok) outError = "crowd: vkCreateGraphicsPipelines failed";
    return ok;
}

bool CrowdVulkan::Upload(std::string& outError) {
    const CrowdAssets& assets = m_sim->Assets();
    const VkDevice dev = m_host.device;
    auto fail = [&](const char* what) { outError = std::string("crowd: ") + what + " failed"; return false; };

    auto createImage = [&](uint32_t size, VkFormat format, VkImageUsageFlags usage, VkImage& out) {
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = { size, size, 1 };
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        return m_vk->vkCreateImage(dev, &ci, nullptr, &out) == VK_SUCCESS;
    };
    auto createView = [&](VkImage image, VkFormat format, VkImageAspectFlags aspect, VkImageView& out) {
        VkImageViewCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        ci.image = image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = format;
        ci.subresourceRange = { aspect, 0, 1, 0, 1 };
        return m_vk->vkCreateImageView(dev, &ci, nullptr, &out) == VK_SUCCESS;
    };
    auto allocate = [&](VkDeviceSize bytes, uint32_t bits, VkDeviceMemory& out) {
        VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        ai.allocationSize = bytes;
        ai.memoryTypeIndex = MemoryType(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        return ai.memoryTypeIndex != UINT32_MAX && m_vk->vkAllocateMemory(dev, &ai, nullptr, &out) == VK_SUCCESS;
    };

    // Shadow map and framebuffers
    VkMemoryRequirements mr{};
    if (!createImage(kCrowdShadowSize, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, m_shadow)) return fail("shadow map");
    m_vk->vkGetImageMemoryRequirements(dev, m_shadow, &mr);
    if (!allocate(mr.size, mr.memoryTypeBits, m_shadowMemory) || m_vk->vkBindImageMemory(dev, m_shadow, m_shadowMemory, 0) != VK_SUCCESS ||
        !createView(m_shadow, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, m_shadowView)) return fail("shadow map memory");
    const VkImageView sceneViews[2] = { m_host.colorView, m_host.depthView };
    VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fci.renderPass = m_passMain;
    fci.attachmentCount = 2;
    fci.pAttachments = sceneViews;
    fci.width = m_host.width;
    fci.height = m_host.height;
    fci.layers = 1;
    if (m_vk->vkCreateFramebuffer(dev, &fci, nullptr, &m_fbScene) != VK_SUCCESS) return fail("vkCreateFramebuffer(scene)");
    fci.renderPass = m_passShadowLoad;
    fci.attachmentCount = 1;
    fci.pAttachments = &m_shadowView;
    fci.width = fci.height = kCrowdShadowSize;
    if (m_vk->vkCreateFramebuffer(dev, &fci, nullptr, &m_fbShadow) != VK_SUCCESS) return fail("vkCreateFramebuffer(shadow)");

    // Textures in one allocation
    std::vector<VkDeviceSize> offsets(kCrowdMaterials * 2);
    VkDeviceSize imageBytes = 0;
    uint32_t imageBits = ~0u;
    for (uint32_t t = 0; t < kCrowdMaterials * 2; ++t) {
        if (!createImage(kCrowdTexSize, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, m_images[t])) return fail("texture");
        m_vk->vkGetImageMemoryRequirements(dev, m_images[t], &mr);
        imageBytes = (imageBytes + mr.alignment - 1) / mr.alignment * mr.alignment;
        offsets[t] = imageBytes;
        imageBytes += mr.size;
        imageBits &= mr.memoryTypeBits;
    }
    if (!allocate(imageBytes, imageBits, m_imageMemory)) return fail("texture memory");
    for (uint32_t t = 0; t < kCrowdMaterials * 2; ++t)
        if (m_vk->vkBindImageMemory(dev, m_images[t], m_imageMemory, offsets[t]) != VK_SUCCESS ||
            !createView(m_images[t], VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, m_views[t])) return fail("texture view");

    // Constants of all frames
    const VkDeviceSize frameBytes = sizeof(CrowdViewCB) + (VkDeviceSize)m_maxDraws * sizeof(CrowdDrawCB);
    if (!CreateBuffer(kFrames * frameBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, m_constants, m_constantsMemory) ||
        m_vk->vkMapMemory(dev, m_constantsMemory, 0, VK_WHOLE_SIZE, 0, (void**)&m_constantsPtr) != VK_SUCCESS) return fail("constant buffer");

    // Descriptor sets
    const uint32_t materialSets = kFrames * m_maxDraws;
    const VkDescriptorPoolSize sizes[4] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFrames }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kFrames },
        { VK_DESCRIPTOR_TYPE_SAMPLER, kFrames }, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kFrames + materialSets * 2 },
    };
    VkDescriptorPoolCreateInfo pci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pci.maxSets = kFrames + materialSets;
    pci.poolSizeCount = 4;
    pci.pPoolSizes = sizes;
    if (m_vk->vkCreateDescriptorPool(dev, &pci, nullptr, &m_descriptorPool) != VK_SUCCESS) return fail("vkCreateDescriptorPool");
    const std::vector<VkDescriptorSetLayout> layouts(materialSets, m_materialLayout);
    m_materialSets.resize(materialSets);
    VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    dai.descriptorPool = m_descriptorPool;
    dai.descriptorSetCount = materialSets;
    dai.pSetLayouts = layouts.data();
    if (m_vk->vkAllocateDescriptorSets(dev, &dai, m_materialSets.data()) != VK_SUCCESS) return fail("vkAllocateDescriptorSets");
    const VkDescriptorSetLayout frameLayouts[kFrames] = { m_frameLayout, m_frameLayout };
    dai.descriptorSetCount = kFrames;
    dai.pSetLayouts = frameLayouts;
    if (m_vk->vkAllocateDescriptorSets(dev, &dai, m_frameSets) != VK_SUCCESS) return fail("vkAllocateDescriptorSets(frame)");
    for (uint32_t f = 0; f < kFrames; ++f) {
        const VkDescriptorBufferInfo view{ m_constants, f * frameBytes, sizeof(CrowdViewCB) };
        const VkDescriptorBufferInfo draw{ m_constants, f * frameBytes + sizeof(CrowdViewCB), sizeof(CrowdDrawCB) };
        const VkDescriptorImageInfo shadow{ VK_NULL_HANDLE, m_shadowView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorImageInfo sampler{ m_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
        const VkWriteDescriptorSet w[4] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frameSets[f], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &view, nullptr },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frameSets[f], 1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &draw, nullptr },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frameSets[f], 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &shadow, nullptr, nullptr },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frameSets[f], 3, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &sampler, nullptr, nullptr },
        };
        m_vk->vkUpdateDescriptorSets(dev, 4, w, 0, nullptr);
    }

    // Geometry and texture data through one staging buffer
    VkDeviceSize geometryBytes = 0;
    for (uint32_t i = 0; i < kCrowdMeshes; ++i) {
        const auto& m = assets.meshes[i];
        m_vbOffset[i] = geometryBytes;
        geometryBytes += (m.vertices.size() * sizeof(Vertex) + 255) & ~255ull;
        m_ibOffset[i] = geometryBytes;
        geometryBytes += (m.indices.size() * 2 + 255) & ~255ull;
        m_indexCount[i] = (uint32_t)m.indices.size();
    }
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    uint8_t* dst = nullptr;
    const bool created = CreateBuffer(geometryBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, false, m_geometry, m_geometryMemory) &&
                         CreateBuffer(geometryBytes + assets.texels.size() * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, staging, stagingMemory) &&
                         m_vk->vkMapMemory(dev, stagingMemory, 0, VK_WHOLE_SIZE, 0, (void**)&dst) == VK_SUCCESS;
    bool ok = created;
    if (ok) {
        for (uint32_t i = 0; i < kCrowdMeshes; ++i) {
            const auto& m = assets.meshes[i];
            std::memcpy(dst + m_vbOffset[i], m.vertices.data(), m.vertices.size() * sizeof(Vertex));
            std::memcpy(dst + m_ibOffset[i], m.indices.data(), m.indices.size() * 2);
        }
        std::memcpy(dst + geometryBytes, assets.texels.data(), assets.texels.size() * 4);
        VkCommandBuffer cmd = Begin(m_pools[0]);
        ok = cmd != VK_NULL_HANDLE;
        if (ok) {
            const VkBufferCopy all{ 0, 0, geometryBytes };
            m_vk->vkCmdCopyBuffer(cmd, staging, m_geometry, 1, &all);
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT };
            m_vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            for (uint32_t t = 0; t < kCrowdMaterials * 2; ++t) {
                Barrier(cmd, m_images[t], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                VkBufferImageCopy r{};
                r.bufferOffset = geometryBytes + (VkDeviceSize)t * kCrowdTexSize * kCrowdTexSize * 4;
                r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                r.imageExtent = { kCrowdTexSize, kCrowdTexSize, 1 };
                m_vk->vkCmdCopyBufferToImage(cmd, staging, m_images[t], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                Barrier(cmd, m_images[t], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            }
            m_vk->vkEndCommandBuffer(cmd);
            VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            ok = m_vk->vkQueueSubmit(m_host.queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS && m_vk->vkQueueWaitIdle(m_host.queue) == VK_SUCCESS;
        }
    }
    if (staging) m_vk->vkDestroyBuffer(dev, staging, nullptr);
    if (stagingMemory) m_vk->vkFreeMemory(dev, stagingMemory, nullptr);
    return ok ? true : fail("upload");
}

VkCommandBuffer CrowdVulkan::Begin(Worker& w) {
    if (w.used == w.buffers.size()) {
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = w.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (m_vk->vkAllocateCommandBuffers(m_host.device, &ai, &cmd) != VK_SUCCESS) return VK_NULL_HANDLE;
        w.buffers.push_back(cmd);
    }
    VkCommandBuffer cmd = w.buffers[w.used++];
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    m_vk->vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void CrowdVulkan::Record(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t list, const CrowdFrame& frame) {
    uint32_t first = 0, count = 0;
    CrowdListRange(frame, (uint32_t)m_lists.size(), list, first, count);
    uint8_t* constants = m_constantsPtr + frameIndex * (sizeof(CrowdViewCB) + (size_t)m_maxDraws * sizeof(CrowdDrawCB)) + sizeof(CrowdViewCB);

    enum class Pass { None, Shadow, Main } pass = Pass::None;
    uint32_t mesh = UINT32_MAX, pipe = UINT32_MAX;
    for (uint32_t i = first; i < first + count; ++i) {
        const CrowdDraw& d = frame.draws[i];
        const Pass want = (i < frame.shadowCount) ? Pass::Shadow : Pass::Main;
        if (pass != want) {
            if (pass != Pass::None) m_vk->vkCmdEndRenderPass(cmd);
            if (i == 0) {
                Barrier(cmd, m_shadow, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, kDepthStages, kDepthAccess);
            }
            if (i == frame.shadowCount) {
                Barrier(cmd, m_shadow, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        kDepthStages, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
                Barrier(cmd, m_host.color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, kColorAccess);
                Barrier(cmd, m_host.depth, VK_IMAGE_ASPECT_DEPTH_BIT, m_host.depthLayout, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        kDepthStages | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, kDepthStages, kDepthAccess);
            }
            // The attachments stay the same between two command buffers, but Vulkan needs an explicit dependency
            const VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, kColorAccess | kDepthAccess };
            const VkPipelineStageFlags attachment = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | kDepthStages;
            m_vk->vkCmdPipelineBarrier(cmd, attachment, attachment, 0, 1, &mb, 0, nullptr, 0, nullptr);

            const uint32_t w = (want == Pass::Shadow) ? kCrowdShadowSize : m_host.width, h = (want == Pass::Shadow) ? kCrowdShadowSize : m_host.height;
            VkClearValue clear{};
            clear.depthStencil = { 1.0f, 0 };
            VkRenderPassBeginInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            rp.renderPass = (want == Pass::Main) ? m_passMain : (i == 0) ? m_passShadowClear : m_passShadowLoad;
            rp.framebuffer = (want == Pass::Main) ? m_fbScene : m_fbShadow;
            rp.renderArea.extent = { w, h };
            rp.clearValueCount = (want == Pass::Shadow) ? 1u : 0u;
            rp.pClearValues = &clear;
            m_vk->vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport vp{ 0.0f, (float)h, (float)w, -(float)h, 0.0f, 1.0f }; // same winding and Y direction as D3D
            m_vk->vkCmdSetViewport(cmd, 0, 1, &vp);
            m_vk->vkCmdSetScissor(cmd, 0, 1, &rp.renderArea);
            pass = want;
        }
        if (pipe != d.pipe) { pipe = d.pipe; m_vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelines[pipe]); }
        if (mesh != d.mesh) {
            mesh = d.mesh;
            m_vk->vkCmdBindVertexBuffers(cmd, 0, 1, &m_geometry, &m_vbOffset[mesh]);
            m_vk->vkCmdBindIndexBuffer(cmd, m_geometry, m_ibOffset[mesh], VK_INDEX_TYPE_UINT16);
        }
        const uint32_t cb = i * (uint32_t)sizeof(CrowdDrawCB);
        std::memcpy(constants + cb, &frame.objects[d.object], sizeof(CrowdDrawCB));
        VkDescriptorSet sets[2] = { m_frameSets[frameIndex], VK_NULL_HANDLE };
        if (pass == Pass::Main) {
            sets[1] = m_materialSets[(size_t)frameIndex * m_maxDraws + i];
            const VkDescriptorImageInfo images[2] = {
                { VK_NULL_HANDLE, m_views[d.material * 2u], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { VK_NULL_HANDLE, m_views[d.material * 2u + 1u], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            };
            const VkWriteDescriptorSet w[2] = {
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[1], 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &images[0], nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[1], 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &images[1], nullptr, nullptr },
            };
            m_vk->vkUpdateDescriptorSets(m_host.device, 2, w, 0, nullptr);
        }
        m_vk->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, (pass == Pass::Main) ? 2u : 1u, sets, 1, &cb);
        m_vk->vkCmdDrawIndexed(cmd, m_indexCount[mesh], 1, 0, 0, 0);
    }
    if (pass != Pass::None) m_vk->vkCmdEndRenderPass(cmd);
}

VkCommandBuffer CrowdVulkan::Render(uint32_t frameIndex, const CrowdFrame& frame, double& submitMs, std::string& outError) {
    if (frame.drawCount > m_maxDraws || frame.shadowCount >= frame.drawCount) { outError = "crowd: draw count out of range"; return VK_NULL_HANDLE; }
    Worker* pools = &m_pools[(size_t)frameIndex * m_workers];
    for (uint32_t w = 0; w < m_workers; ++w) {
        m_vk->vkResetCommandPool(m_host.device, pools[w].pool, 0);
        pools[w].used = 0;
    }
    std::memcpy(m_constantsPtr + frameIndex * (sizeof(CrowdViewCB) + (size_t)m_maxDraws * sizeof(CrowdDrawCB)), &frame.view, sizeof(CrowdViewCB));

    const uint32_t lists = (uint32_t)m_lists.size(), submits = std::clamp(m_sim->Config().submits, 1u, lists);
    for (uint32_t s = 0; s < submits; ++s) {
        const uint32_t begin = lists * s / submits, end = lists * (s + 1) / submits;
        m_sim->Pool().Run(end - begin, m_workers, [&](uint32_t job, uint32_t worker) {
            const VkCommandBuffer c = Begin(pools[worker]);
            m_lists[begin + job] = c;
            if (!c) return;
            Record(c, frameIndex, begin + job, frame);
            m_vk->vkEndCommandBuffer(c);
        });
        bool ok = true;
        for (uint32_t l = begin; l < end; ++l) ok = ok && m_lists[l] != VK_NULL_HANDLE;
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = end - begin;
        si.pCommandBuffers = &m_lists[begin];
        const double t0 = CrowdNowMs();
        ok = ok && m_vk->vkQueueSubmit(m_host.queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS;
        submitMs += CrowdNowMs() - t0;
        if (!ok) { outError = "crowd: recording or vkQueueSubmit failed"; return VK_NULL_HANDLE; }
    }

    const VkCommandBuffer cmd = Begin(pools[0]);
    if (!cmd) { outError = "crowd: vkAllocateCommandBuffers failed"; return VK_NULL_HANDLE; }
    Barrier(cmd, m_host.color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    Barrier(cmd, m_host.depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, m_host.depthLayout,
            kDepthStages, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    return cmd;
}
void CrowdVulkan::Shutdown() {
    if (!m_vk || !m_host.device) return;
    const VkDevice dev = m_host.device;
    for (Worker& w : m_pools) if (w.pool) m_vk->vkDestroyCommandPool(dev, w.pool, nullptr);
    m_pools.clear();
    for (auto& p : m_pipelines) { if (p) m_vk->vkDestroyPipeline(dev, p, nullptr); p = VK_NULL_HANDLE; }
    if (m_pipelineLayout) m_vk->vkDestroyPipelineLayout(dev, m_pipelineLayout, nullptr);
    if (m_descriptorPool) m_vk->vkDestroyDescriptorPool(dev, m_descriptorPool, nullptr);
    if (m_frameLayout) m_vk->vkDestroyDescriptorSetLayout(dev, m_frameLayout, nullptr);
    if (m_materialLayout) m_vk->vkDestroyDescriptorSetLayout(dev, m_materialLayout, nullptr);
    for (VkFramebuffer f : { m_fbScene, m_fbShadow }) if (f) m_vk->vkDestroyFramebuffer(dev, f, nullptr);
    for (VkRenderPass r : { m_passMain, m_passShadowClear, m_passShadowLoad }) if (r) m_vk->vkDestroyRenderPass(dev, r, nullptr);
    if (m_sampler) m_vk->vkDestroySampler(dev, m_sampler, nullptr);
    if (m_shadowView) m_vk->vkDestroyImageView(dev, m_shadowView, nullptr);
    if (m_shadow) m_vk->vkDestroyImage(dev, m_shadow, nullptr);
    for (uint32_t t = 0; t < kCrowdMaterials * 2; ++t) {
        if (m_views[t]) m_vk->vkDestroyImageView(dev, m_views[t], nullptr);
        if (m_images[t]) m_vk->vkDestroyImage(dev, m_images[t], nullptr);
    }
    if (m_constantsPtr) m_vk->vkUnmapMemory(dev, m_constantsMemory);
    for (VkBuffer b : { m_geometry, m_constants }) if (b) m_vk->vkDestroyBuffer(dev, b, nullptr);
    for (VkDeviceMemory m : { m_shadowMemory, m_imageMemory, m_geometryMemory, m_constantsMemory }) if (m) m_vk->vkFreeMemory(dev, m, nullptr);
    m_constantsPtr = nullptr;
    m_host = {};
    m_vk.reset();
}

} // namespace nagi
