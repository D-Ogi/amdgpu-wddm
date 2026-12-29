/*
 * Copyright (c) 2026 D-Ogi
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * p0_probe: headless Vulkan probe testing v_interp_mov_f32 p0 provoking-vertex
 * behavior on a mixed smooth+flat vec4 PARAM (SPI_PS_INPUT_CNTL.FLAT_SHADE = 0).
 *
 * 100% headless: offscreen 256x128 VK_FORMAT_R32G32_UINT image + staging buffer
 * readback only. Never creates a Win32 window or opens a socket.
 */
#define VK_NO_PROTOTYPES
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <bcrypt.h>
#include <vulkan/vk_icd.h>
#include <vulkan/vulkan.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "p0_probe_spv.h"

#define BC250_VENDOR_ID 0x1002u
#define BC250_DEVICE_ID 0x13FEu

#define RT_WIDTH   256u
#define RT_HEIGHT  128u
#define TILE_SIZE  8u
#define NUM_RATES  16u
#define NUM_PERMS  3u
#define CLEAR_SENTINEL 0xDEADBEEFu
#define STAGING_POISON 0xCCCCCCCCu

#define INSTANCE_FUNCS(X) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceProperties2) \
    X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkEnumerateDeviceExtensionProperties) \
    X(vkCreateDevice) \
    X(vkGetDeviceProcAddr)

#define DEVICE_FUNCS(X) \
    X(vkDestroyDevice) \
    X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) \
    X(vkCreateBuffer) \
    X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) \
    X(vkAllocateMemory) \
    X(vkFreeMemory) \
    X(vkBindBufferMemory) \
    X(vkMapMemory) \
    X(vkUnmapMemory) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) \
    X(vkCreateImageView) \
    X(vkDestroyImageView) \
    X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) \
    X(vkDestroyPipeline) \
    X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) \
    X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) \
    X(vkCmdPipelineBarrier) \
    X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) \
    X(vkCmdDraw) \
    X(vkCmdCopyImageToBuffer) \
    X(vkQueueSubmit) \
    X(vkCreateFence) \
    X(vkDestroyFence) \
    X(vkResetFences) \
    X(vkWaitForFences)

#define DECLARE(f) static PFN_##f f;
INSTANCE_FUNCS(DECLARE)
DEVICE_FUNCS(DECLARE)
static PFN_vkGetInstanceProcAddr getInstanceProc;
static PFN_vkCreateInstance createInstance;

static VkDevice dev;
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties memProps;
static HANDLE deadlineEvent;
static uint32_t deadlineSec = 30;
static uint32_t fenceTimeoutMs = 5000;
static LARGE_INTEGER qpcFreq;
static double startMs;

static double NowMs(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)qpcFreq.QuadPart;
}

static void Fail(const char *what, VkResult r)
{
    if (r == VK_ERROR_DEVICE_LOST) {
        printf("DEVICE_LOST at %s\n", what);
        fprintf(stderr, "p0_probe: %s: VK_ERROR_DEVICE_LOST\n", what);
        exit(5);
    }
    fprintf(stderr, "p0_probe: %s failed: VkResult %d\n", what, (int)r);
    exit(3);
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) Fail(#call, r_); } while (0)

static void Missing(const char *name)
{
    fprintf(stderr, "p0_probe: %s not available\n", name);
    exit(3);
}
#define LOAD_INSTANCE(f) if (!(f = (PFN_##f)getInstanceProc(instance, #f))) Missing(#f);
#define LOAD_DEVICE(f) if (!(f = (PFN_##f)vkGetDeviceProcAddr(dev, #f))) Missing(#f);

static DWORD WINAPI Watchdog(LPVOID unused)
{
    (void)unused;
    if (WaitForSingleObject(deadlineEvent, deadlineSec * 1000u) == WAIT_TIMEOUT) {
        printf("DEADLINE %u s exceeded, ending the process\n", deadlineSec);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 4);
    }
    return 0;
}

static int Sha256File(const wchar_t *path, char out[65])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char digest[32];
    static unsigned char buffer[65536];
    HANDLE file;
    int ok = 0;
    out[0] = 0;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) == 0) {
        DWORD read = 0;
        ok = 1;
        while (ReadFile(file, buffer, sizeof(buffer), &read, NULL) && read) {
            if (BCryptHashData(hash, buffer, read, 0) != 0) { ok = 0; break; }
        }
        if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) ok = 0;
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    if (ok) {
        for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", digest[i]);
    }
    return ok;
}

static void PrintIcdModules(void)
{
    HMODULE modules[512];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return;
    if (needed > sizeof(modules)) needed = sizeof(modules);
    for (DWORD i = 0; i < needed / sizeof(HMODULE); i++) {
        wchar_t path[MAX_PATH * 2];
        char sha[65];
        if (!GetProcAddress(modules[i], "vk_icdGetInstanceProcAddr")) continue;
        if (!GetModuleFileNameW(modules[i], path, (DWORD)(sizeof(path) / sizeof(path[0])))) continue;
        printf("icd_module    %ls sha256=%s\n", path, Sha256File(path, sha) ? sha : "unavailable");
    }
}

/* ---- Vulkan helpers ---- */

static int HasExtension(const VkExtensionProperties *ext, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) {
        if (!strcmp(ext[i].extensionName, name)) return 1;
    }
    return 0;
}

static uint32_t MemType(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    fprintf(stderr, "p0_probe: no memory type with flags 0x%x in 0x%x\n", want, bits);
    exit(3);
}

typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    void *map;
    VkDeviceSize size;
} HostBuf;

static HostBuf MakeHostBuf(VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuf r = { 0 };
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK(vkCreateBuffer(dev, &bi, NULL, &r.buf));
    vkGetBufferMemoryRequirements(dev, r.buf, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = MemType(req.memoryTypeBits,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkAllocateMemory(dev, &ai, NULL, &r.mem));
    VK(vkBindBufferMemory(dev, r.buf, r.mem, 0));
    VK(vkMapMemory(dev, r.mem, 0, VK_WHOLE_SIZE, 0, &r.map));
    r.size = size;
    memset(r.map, 0, (size_t)size);
    return r;
}

static void DestroyHostBuf(HostBuf *b)
{
    if (b->map) { vkUnmapMemory(dev, b->mem); b->map = NULL; }
    if (b->buf) { vkDestroyBuffer(dev, b->buf, NULL); b->buf = VK_NULL_HANDLE; }
    if (b->mem) { vkFreeMemory(dev, b->mem, NULL); b->mem = VK_NULL_HANDLE; }
}

static void ImageBarrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to,
                         VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                         VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b);
}

static VkShaderModule MakeShaderModule(const uint32_t *code, size_t bytes)
{
    VkShaderModule m;
    VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    si.codeSize = bytes;
    si.pCode = code;
    VK(vkCreateShaderModule(dev, &si, NULL, &m));
    return m;
}

/* ---- Geometry & tile verification ---- */

typedef struct {
    float pos[2];
    float smooth[3];
    uint32_t raw;
} Vertex;

_Static_assert(sizeof(Vertex) == 24, "Vertex layout mismatch");

static void PixelToNdc(float px, float py, float out[2])
{
    out[0] = (px / (float)RT_WIDTH) * 2.0f - 1.0f;
    out[1] = (py / (float)RT_HEIGHT) * 2.0f - 1.0f;
}

static void MakeTileTri(Vertex out[3], uint32_t col, uint32_t row, uint32_t perm,
                        uint32_t v0Raw, uint32_t v1Raw, uint32_t v2Raw)
{
    static const float kSmooth[3][3] = {
        { 0.25f, 0.50f, 0.75f },
        { 1.00f, 0.00f, 0.50f },
        { 0.00f, 1.00f, 0.25f },
    };
    const float x0 = (float)(col * TILE_SIZE);
    const float y0 = (float)(row * TILE_SIZE);
    /* Asymmetric CCW triangle (y-down screen space) strictly inside [x0, x0+8) x [y0, y0+8). */
    const float corners[3][2] = {
        { x0 + 1.0f, y0 + 1.0f },
        { x0 + 1.5f, y0 + 7.0f },
        { x0 + 7.0f, y0 + 1.5f },
    };
    const uint32_t raws[3] = { v0Raw, v1Raw, v2Raw };

    for (uint32_t i = 0; i < 3; i++) {
        uint32_t c = (i + perm) % 3u;
        PixelToNdc(corners[c][0], corners[c][1], out[i].pos);
        out[i].smooth[0] = kSmooth[i][0];
        out[i].smooth[1] = kSmooth[i][1];
        out[i].smooth[2] = kSmooth[i][2];
        out[i].raw = raws[i];
    }
}

typedef enum {
    TAG_PROV = 0,
    TAG_ALT1,
    TAG_ALT2,
    TAG_CLEAR,
    TAG_INTERP,
    TAG_OTHER
} ValueTag;

static const char *TagName(ValueTag t)
{
    switch (t) {
    case TAG_PROV:   return "PROV";
    case TAG_ALT1:   return "ALT1";
    case TAG_ALT2:   return "ALT2";
    case TAG_CLEAR:  return "CLEAR";
    case TAG_INTERP: return "INTERP";
    default:         return "OTHER";
    }
}

static ValueTag ClassifyValue(uint32_t v, uint32_t expected, uint32_t alt1, uint32_t alt2, int hasAlts)
{
    if (v == expected) return TAG_PROV;
    if (hasAlts && v == alt1) return TAG_ALT1;
    if (hasAlts && v == alt2) return TAG_ALT2;
    if (v == CLEAR_SENTINEL || v == (CLEAR_SENTINEL & 0x7fffffffu)) return TAG_CLEAR;
    return TAG_OTHER;
}

typedef struct {
    uint32_t r;
    uint32_t g;
    uint32_t gCtrl;
    int liveBit;
    uint32_t uniformR;
    uint32_t uniformG;
    int sentinelClean;
    ValueTag rTag;
    ValueTag gTag;
    int passR;
    int passG;
} CheckResult;

/* Shared verification function used by Groups A, B, and C (negative control). */
static CheckResult CheckTile(const uint32_t *px, uint32_t col, uint32_t row,
                             uint32_t expected, uint32_t alt1, uint32_t alt2, int hasAlts)
{
    /* Six pixels > 1.0 px strictly inside triangle (1,1)-(1.5,7)-(7,1.5). */
    static const uint32_t kInterior[6][2] = {
        { 3, 3 }, { 2, 2 }, { 3, 2 }, { 2, 3 }, { 4, 2 }, { 2, 4 },
    };
    CheckResult res = { 0 };
    const uint32_t x0 = col * TILE_SIZE;
    const uint32_t y0 = row * TILE_SIZE;
    const uint32_t cx = x0 + kInterior[0][0];
    const uint32_t cy = y0 + kInterior[0][1];
    const uint32_t *center = px + 2u * ((size_t)cy * RT_WIDTH + cx);

    res.r = center[0];
    res.g = center[1];
    res.gCtrl = res.g & 0x7fffffffu;
    res.liveBit = (int)((res.g >> 31) & 1u);

    res.uniformR = 0;
    res.uniformG = 0;
    for (uint32_t i = 0; i < 6; i++) {
        const uint32_t *p = px + 2u * ((size_t)(y0 + kInterior[i][1]) * RT_WIDTH + (x0 + kInterior[i][0]));
        if (p[0] == res.r && p[0] != CLEAR_SENTINEL && p[0] != STAGING_POISON) {
            res.uniformR++;
        }
        if (p[1] == res.g && p[1] != CLEAR_SENTINEL && p[1] != STAGING_POISON) {
            res.uniformG++;
        }
    }

    const uint32_t *sentinel = px + 2u * ((size_t)(y0 + 7u) * RT_WIDTH + (x0 + 7u));
    res.sentinelClean = (sentinel[0] == CLEAR_SENTINEL && sentinel[1] == CLEAR_SENTINEL);

    res.rTag = (res.r == CLEAR_SENTINEL) ? TAG_CLEAR
             : (res.r == STAGING_POISON) ? TAG_OTHER
             : (res.uniformR < 6u) ? TAG_INTERP
             : ClassifyValue(res.r, expected, alt1, alt2, hasAlts);
    res.gTag = (res.g == CLEAR_SENTINEL) ? TAG_CLEAR
             : (res.g == STAGING_POISON) ? TAG_OTHER
             : (res.uniformG < 6u) ? TAG_INTERP
             : ClassifyValue(res.gCtrl, expected, alt1, alt2, hasAlts);
    res.passR = (res.r == expected && res.uniformR == 6u && res.sentinelClean);
    res.passG = (res.gCtrl == expected && res.liveBit == 1 && res.uniformG == 6u && res.sentinelClean);
    return res;
}

typedef struct {
    VkPhysicalDevice pd;
    VkPhysicalDeviceProperties props;
    int hasDriverProps;
    VkPhysicalDeviceDriverProperties driverProps;
    int hasPvExt;
    VkPhysicalDeviceProvokingVertexFeaturesEXT pvFeat;
    VkPhysicalDeviceProvokingVertexPropertiesEXT pvProp;
} DeviceInfo;

static void QueryDeviceInfo(VkPhysicalDevice pd, DeviceInfo *out)
{
    uint32_t extCount = 0;
    memset(out, 0, sizeof(*out));
    out->pd = pd;
    vkGetPhysicalDeviceProperties(pd, &out->props);

    VK(vkEnumerateDeviceExtensionProperties(pd, NULL, &extCount, NULL));
    if (extCount > 0) {
        VkExtensionProperties *exts = (VkExtensionProperties *)malloc((size_t)extCount * sizeof(*exts));
        if (!exts) {
            fprintf(stderr, "p0_probe: extension list allocation failed\n");
            exit(3);
        }
        VK(vkEnumerateDeviceExtensionProperties(pd, NULL, &extCount, exts));
        out->hasPvExt = HasExtension(exts, extCount, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
        free(exts);
    }

    if (out->props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        void **tailP = &p2.pNext;
        if (out->props.apiVersion >= VK_API_VERSION_1_2) {
            out->hasDriverProps = 1;
            out->driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            *tailP = &out->driverProps;
            tailP = &out->driverProps.pNext;
        }
        if (out->hasPvExt) {
            out->pvProp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT;
            *tailP = &out->pvProp;
            tailP = &out->pvProp.pNext;
        }
        vkGetPhysicalDeviceProperties2(pd, &p2);

        if (out->hasPvExt) {
            VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            out->pvFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT;
            f2.pNext = &out->pvFeat;
            vkGetPhysicalDeviceFeatures2(pd, &f2);
        }
    }
}

static void PrintDeviceInfo(uint32_t idx, const DeviceInfo *d)
{
    int bc250 = (d->props.vendorID == BC250_VENDOR_ID && d->props.deviceID == BC250_DEVICE_ID);
    printf("device[%u] name=\"%s\" vendor=0x%04X device=0x%04X api=%u.%u.%u driverVersion=0x%08X%s\n",
           idx, d->props.deviceName, d->props.vendorID, d->props.deviceID,
           VK_API_VERSION_MAJOR(d->props.apiVersion),
           VK_API_VERSION_MINOR(d->props.apiVersion),
           VK_API_VERSION_PATCH(d->props.apiVersion),
           d->props.driverVersion, bc250 ? " [BC-250]" : "");
    printf("device[%u] driverName=\"%s\" driverInfo=\"%s\"\n",
           idx,
           d->hasDriverProps ? d->driverProps.driverName : "(n/a)",
           d->hasDriverProps ? d->driverProps.driverInfo : "(n/a)");
    printf("device[%u] VK_EXT_provoking_vertex=%d provokingVertexLast=%u provokingVertexModePerPipeline=%u\n",
           idx, d->hasPvExt,
           d->hasPvExt ? (unsigned)d->pvFeat.provokingVertexLast : 0u,
           d->hasPvExt ? (unsigned)d->pvProp.provokingVertexModePerPipeline : 0u);
}

static VkPipeline CreateProbePipeline(VkRenderPass rp, VkPipelineLayout layout,
                                      VkShaderModule vs, VkShaderModule fs,
                                      int usePvState, VkProvokingVertexModeEXT pvMode)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
    };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";

    VkVertexInputBindingDescription vbind = { 0 };
    vbind.binding = 0;
    vbind.stride = (uint32_t)sizeof(Vertex);
    vbind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription vattrs[3] = { 0 };
    vattrs[0].location = 0;
    vattrs[0].binding = 0;
    vattrs[0].format = VK_FORMAT_R32G32_SFLOAT;
    vattrs[0].offset = (uint32_t)offsetof(Vertex, pos);

    vattrs[1].location = 1;
    vattrs[1].binding = 0;
    vattrs[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    vattrs[1].offset = (uint32_t)offsetof(Vertex, smooth);

    vattrs[2].location = 2;
    vattrs[2].binding = 0;
    vattrs[2].format = VK_FORMAT_R32_UINT;
    vattrs[2].offset = (uint32_t)offsetof(Vertex, raw);

    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vbind;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = vattrs;

    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport vp = { 0.0f, 0.0f, (float)RT_WIDTH, (float)RT_HEIGHT, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { RT_WIDTH, RT_HEIGHT } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;

    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pvState = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT
    };
    pvState.provokingVertexMode = pvMode;

    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.pNext = usePvState ? &pvState : NULL;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    /* CRITICAL: prevent RADV nir_opt_varyings from splitting location=0 mixed vec4 PARAM0. */
    gpi.flags = VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;
    gpi.stageCount = 2;
    gpi.pStages = stages;
    gpi.pVertexInputState = &vi;
    gpi.pInputAssemblyState = &ia;
    gpi.pViewportState = &vps;
    gpi.pRasterizationState = &rs;
    gpi.pMultisampleState = &ms;
    gpi.pColorBlendState = &cb;
    gpi.layout = layout;
    gpi.renderPass = rp;
    gpi.subpass = 0;

    VkPipeline pipe = VK_NULL_HANDLE;
    VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));
    return pipe;
}

static void RunPass(VkCommandPool pool, VkCommandBuffer cmd, VkFence fence,
                    VkRenderPass rp, VkFramebuffer fb, VkImage colorImg,
                    VkPipeline pipe, VkBuffer vbuf, uint32_t vertexCount,
                    HostBuf *staging, uint32_t *outCopy)
{
    const size_t totalU32 = (size_t)RT_WIDTH * RT_HEIGHT * 2u;
    uint32_t *stageU32 = (uint32_t *)staging->map;
    for (size_t i = 0; i < totalU32; i++) stageU32[i] = STAGING_POISON;

    VK(vkResetCommandPool(dev, pool, 0));
    VK(vkResetFences(dev, 1, &fence));

    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(cmd, &cbi));

    VkClearValue clearVal = { 0 };
    clearVal.color.uint32[0] = CLEAR_SENTINEL;
    clearVal.color.uint32[1] = CLEAR_SENTINEL;
    clearVal.color.uint32[2] = CLEAR_SENTINEL;
    clearVal.color.uint32[3] = CLEAR_SENTINEL;

    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rbi.renderPass = rp;
    rbi.framebuffer = fb;
    rbi.renderArea.extent.width = RT_WIDTH;
    rbi.renderArea.extent.height = RT_HEIGHT;
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clearVal;

    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &offset);
    vkCmdDraw(cmd, vertexCount, 1, 0, 0);
    vkCmdEndRenderPass(cmd);

    ImageBarrier(cmd, colorImg,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);

    VkBufferImageCopy rc = { 0 };
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.layerCount = 1;
    rc.imageExtent.width = RT_WIDTH;
    rc.imageExtent.height = RT_HEIGHT;
    rc.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cmd, colorImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging->buf, 1, &rc);

    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &mb, 0, NULL, 0, NULL);

    VK(vkEndCommandBuffer(cmd));

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK(vkQueueSubmit(queue, 1, &si, fence));

    VkResult wr = vkWaitForFences(dev, 1, &fence, VK_TRUE, (uint64_t)fenceTimeoutMs * 1000000ull);
    if (wr == VK_TIMEOUT) {
        printf("FENCE_TIMEOUT after %u ms\n", fenceTimeoutMs);
        exit(5);
    }
    if (wr != VK_SUCCESS) Fail("vkWaitForFences", wr);

    memcpy(outCopy, staging->map, totalU32 * sizeof(uint32_t));
}

static int ParseU32(const char *s, uint32_t *out)
{
    char *end = NULL;
    if (!s || *s == '\0' || s[0] == '-' || s[0] == '+') return 0;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v > UINT32_MAX) return 0;
    *out = (uint32_t)v;
    return 1;
}

static void Usage(FILE *out, int code)
{
    fprintf(out,
            "usage: p0_probe [--icd ABSOLUTE_PATH] [--device INDEX] [--list]\n"
            "                [--require-provoking] [--deadline SEC] [--fence-timeout-ms N]\n"
            "  --icd PATH           load Vulkan ICD directly via vk_icdGetInstanceProcAddr\n"
            "  --device INDEX       select physical device index (default: BC-250, or 0 if sole device)\n"
            "  --list               enumerate physical devices and capabilities, then exit\n"
            "  --require-provoking  exit 1 unless verdict is P0_IS_PROVOKING\n"
            "  --deadline SEC       watchdog process deadline in seconds (default 30, range 5..170)\n"
            "  --fence-timeout-ms N per-pass fence wait timeout in ms (default 5000)\n"
            "exit: 0 probe completed cleanly (or --list), 1 harness error / failed --require-provoking,\n"
            "      2 usage, 3 Vulkan/system error, 4 deadline, 5 device lost or fence timeout\n");
    exit(code);
}

int main(int argc, char **argv)
{
    const char *icdPath = NULL;
    int listOnly = 0;
    int requireProvoking = 0;
    int hasDeviceArg = 0;
    uint32_t deviceArg = 0;

    setvbuf(stdout, NULL, _IONBF, 0);

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int more = (i + 1 < argc);
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) Usage(stdout, 0);
        else if (!strcmp(a, "--list")) listOnly = 1;
        else if (!strcmp(a, "--require-provoking")) requireProvoking = 1;
        else if (!strcmp(a, "--icd") && more) icdPath = argv[++i];
        else if (!strcmp(a, "--device") && more) {
            if (!ParseU32(argv[++i], &deviceArg)) Usage(stderr, 2);
            hasDeviceArg = 1;
        } else if (!strcmp(a, "--deadline") && more) {
            if (!ParseU32(argv[++i], &deadlineSec)) Usage(stderr, 2);
        } else if (!strcmp(a, "--fence-timeout-ms") && more) {
            if (!ParseU32(argv[++i], &fenceTimeoutMs)) Usage(stderr, 2);
        } else {
            Usage(stderr, 2);
        }
    }
    if (deadlineSec < 5 || deadlineSec > 170 || fenceTimeoutMs < 100 || fenceTimeoutMs > 60000) {
        Usage(stderr, 2);
    }

    /* Validate distinctness invariant for Group B before touching Vulkan. */
    for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
        uint32_t e = 0x3f800000u | rate;
        uint32_t a1 = 0x3f800000u | ((rate + 5u) & 0xfu);
        uint32_t a2 = 0x3f800000u | ((rate + 11u) & 0xfu);
        if (e == a1 || e == a2 || a1 == a2) {
            fprintf(stderr, "p0_probe: internal rate collision at rate=%u\n", rate);
            return 1;
        }
    }

    QueryPerformanceFrequency(&qpcFreq);
    startMs = NowMs();
    if (!(deadlineEvent = CreateEventW(NULL, TRUE, FALSE, NULL)) ||
        !CreateThread(NULL, 0, Watchdog, NULL, 0, NULL)) {
        fprintf(stderr, "p0_probe: watchdog setup failed (%lu)\n", GetLastError());
        return 3;
    }

    printf("p0_probe: headless mixed smooth+flat PARAM0 v_interp_mov_f32 p0 probe\n");
    {
        char v[256];
        const char *envs[] = { "RADV_DEBUG", "MESA_SHADER_CACHE_DISABLE", "VK_DRIVER_FILES", "VK_ICD_FILENAMES" };
        for (size_t k = 0; k < sizeof(envs) / sizeof(envs[0]); k++) {
            DWORD n = GetEnvironmentVariableA(envs[k], v, (DWORD)sizeof(v));
            const char *val = (n == 0) ? "(unset)" : (n < sizeof(v) ? v : "(too long)");
            printf("env %-26s %s\n", envs[k], val);
        }
    }

    HMODULE library = NULL;
    if (icdPath) {
        wchar_t wide[MAX_PATH * 2];
        PFN_vkNegotiateLoaderICDInterfaceVersion negotiate;
        uint32_t icdVersion = CURRENT_LOADER_ICD_INTERFACE_VERSION;
        if (MultiByteToWideChar(CP_ACP, 0, icdPath, -1, wide, (int)(sizeof(wide) / sizeof(wide[0]))) == 0 ||
            !(wide[0] && wide[1] == L':' && (wide[2] == L'\\' || wide[2] == L'/'))) {
            fprintf(stderr, "p0_probe: --icd requires an absolute path, got %s\n", icdPath);
            return 2;
        }
        library = LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) {
            fprintf(stderr, "p0_probe: cannot load ICD %s (error %lu)\n", icdPath, GetLastError());
            return 3;
        }
        getInstanceProc = (PFN_vkGetInstanceProcAddr)GetProcAddress(library, "vk_icdGetInstanceProcAddr");
        if (!getInstanceProc) Missing("vk_icdGetInstanceProcAddr");
        negotiate = (PFN_vkNegotiateLoaderICDInterfaceVersion)GetProcAddress(
            library, "vk_icdNegotiateLoaderICDInterfaceVersion");
        if (negotiate && negotiate(&icdVersion) == VK_SUCCESS) {
            printf("icd_interface %u\n", icdVersion);
        }
    } else {
        library = LoadLibraryA("vulkan-1.dll");
        if (!library) {
            fprintf(stderr, "p0_probe: vulkan-1.dll not found\n");
            return 3;
        }
        getInstanceProc = (PFN_vkGetInstanceProcAddr)GetProcAddress(library, "vkGetInstanceProcAddr");
        if (!getInstanceProc) Missing("vkGetInstanceProcAddr");
    }

    if (!(createInstance = (PFN_vkCreateInstance)getInstanceProc(NULL, "vkCreateInstance"))) {
        Missing("vkCreateInstance");
    }

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "p0_probe";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;

    VkInstance instance = VK_NULL_HANDLE;
    VK(createInstance(&ici, NULL, &instance));
    INSTANCE_FUNCS(LOAD_INSTANCE)
    PrintIcdModules();

    uint32_t physCount = 0;
    VK(vkEnumeratePhysicalDevices(instance, &physCount, NULL));
    if (physCount == 0) {
        fprintf(stderr, "p0_probe: no Vulkan physical devices found\n");
        return 3;
    }
    VkPhysicalDevice *phys = (VkPhysicalDevice *)malloc((size_t)physCount * sizeof(*phys));
    DeviceInfo *infos = (DeviceInfo *)malloc((size_t)physCount * sizeof(*infos));
    if (!phys || !infos) {
        fprintf(stderr, "p0_probe: physical device list allocation failed\n");
        free(phys);
        free(infos);
        return 3;
    }
    VK(vkEnumeratePhysicalDevices(instance, &physCount, phys));

    uint32_t bc250Idx = UINT32_MAX;
    for (uint32_t i = 0; i < physCount; i++) {
        QueryDeviceInfo(phys[i], &infos[i]);
        PrintDeviceInfo(i, &infos[i]);
        if (bc250Idx == UINT32_MAX &&
            infos[i].props.vendorID == BC250_VENDOR_ID &&
            infos[i].props.deviceID == BC250_DEVICE_ID) {
            bc250Idx = i;
        }
    }

    if (listOnly) {
        free(infos);
        free(phys);
        vkDestroyInstance(instance, NULL);
        SetEvent(deadlineEvent);
        return 0;
    }

    uint32_t selectedIdx = UINT32_MAX;
    if (hasDeviceArg) {
        if (deviceArg >= physCount) {
            fprintf(stderr, "p0_probe: --device %u out of range (found %u devices)\n", deviceArg, physCount);
            free(infos);
            free(phys);
            return 2;
        }
        selectedIdx = deviceArg;
    } else if (bc250Idx != UINT32_MAX) {
        selectedIdx = bc250Idx;
    } else if (physCount == 1) {
        selectedIdx = 0;
    } else {
        fprintf(stderr, "p0_probe: no BC-250 found among %u devices; pass --device INDEX (see --list)\n", physCount);
        free(infos);
        free(phys);
        return 2;
    }

    DeviceInfo selInfo = infos[selectedIdx];
    const DeviceInfo *sel = &selInfo;
    free(infos);
    free(phys);

    printf("selected      device[%u] \"%s\" (0x%04X:0x%04X)\n",
           selectedIdx, sel->props.deviceName, sel->props.vendorID, sel->props.deviceID);

    vkGetPhysicalDeviceMemoryProperties(sel->pd, &memProps);

    uint32_t familyCount = 0, family = UINT32_MAX;
    vkGetPhysicalDeviceQueueFamilyProperties(sel->pd, &familyCount, NULL);
    if (familyCount > 0) {
        VkQueueFamilyProperties *families = (VkQueueFamilyProperties *)malloc((size_t)familyCount * sizeof(*families));
        if (!families) {
            fprintf(stderr, "p0_probe: queue family allocation failed\n");
            return 3;
        }
        vkGetPhysicalDeviceQueueFamilyProperties(sel->pd, &familyCount, families);
        for (uint32_t i = 0; i < familyCount; i++) {
            if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                family = i;
                break;
            }
        }
        free(families);
    }
    if (family == UINT32_MAX) {
        fprintf(stderr, "p0_probe: selected device has no graphics queue\n");
        return 3;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;

    const int enablePvExt = (sel->hasPvExt && sel->props.apiVersion >= VK_API_VERSION_1_1);
    const char *devExts[1] = { VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME };
    VkPhysicalDeviceProvokingVertexFeaturesEXT pvEnable = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT
    };
    pvEnable.provokingVertexLast = sel->pvFeat.provokingVertexLast;

    VkPhysicalDeviceFeatures2 feat2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    if (enablePvExt) feat2.pNext = &pvEnable;

    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.pNext = (sel->props.apiVersion >= VK_API_VERSION_1_1) ? (const void *)&feat2 : NULL;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = enablePvExt ? 1u : 0u;
    di.ppEnabledExtensionNames = enablePvExt ? devExts : NULL;

    VK(vkCreateDevice(sel->pd, &di, NULL, &dev));
    DEVICE_FUNCS(LOAD_DEVICE)
    vkGetDeviceQueue(dev, family, 0, &queue);

    /* ---- Render target (256x128 R32G32_UINT) ---- */
    VkImage colorImg = VK_NULL_HANDLE;
    VkDeviceMemory colorMem = VK_NULL_HANDLE;
    {
        VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R32G32_UINT;
        ii.extent.width = RT_WIDTH;
        ii.extent.height = RT_HEIGHT;
        ii.extent.depth = 1;
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VK(vkCreateImage(dev, &ii, NULL, &colorImg));

        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, colorImg, &req);
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = MemType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK(vkAllocateMemory(dev, &ai, NULL, &colorMem));
        VK(vkBindImageMemory(dev, colorImg, colorMem, 0));
    }

    VkImageView colorView = VK_NULL_HANDLE;
    {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = colorImg;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R32G32_UINT;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        VK(vkCreateImageView(dev, &vi, NULL, &colorView));
    }

    VkRenderPass rp = VK_NULL_HANDLE;
    {
        VkAttachmentDescription att = { 0 };
        att.format = VK_FORMAT_R32G32_UINT;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription sub = { 0 };
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;

        VkSubpassDependency dep = { 0 };
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
        rpi.attachmentCount = 1;
        rpi.pAttachments = &att;
        rpi.subpassCount = 1;
        rpi.pSubpasses = &sub;
        rpi.dependencyCount = 1;
        rpi.pDependencies = &dep;
        VK(vkCreateRenderPass(dev, &rpi, NULL, &rp));
    }

    VkFramebuffer fb = VK_NULL_HANDLE;
    {
        VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fbi.renderPass = rp;
        fbi.attachmentCount = 1;
        fbi.pAttachments = &colorView;
        fbi.width = RT_WIDTH;
        fbi.height = RT_HEIGHT;
        fbi.layers = 1;
        VK(vkCreateFramebuffer(dev, &fbi, NULL, &fb));
    }

    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    {
        VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        VK(vkCreatePipelineLayout(dev, &pli, NULL, &pipeLayout));
    }

    VkShaderModule vsMod = MakeShaderModule(kVsSpv, sizeof(kVsSpv));
    VkShaderModule fsMod = MakeShaderModule(kFsSpv, sizeof(kFsSpv));

    int canTestLast = (enablePvExt && sel->pvFeat.provokingVertexLast == VK_TRUE);
    VkPipeline pipeFirst = CreateProbePipeline(rp, pipeLayout, vsMod, fsMod,
                                               enablePvExt, VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT);
    VkPipeline pipeLast = VK_NULL_HANDLE;
    if (canTestLast) {
        pipeLast = CreateProbePipeline(rp, pipeLayout, vsMod, fsMod,
                                       1, VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT);
    }

    /* ---- Vertex & staging buffers ---- */
    const uint32_t equalVerts = NUM_RATES * 3u;
    const uint32_t matrixVerts = NUM_RATES * NUM_PERMS * 3u;
    HostBuf vbEqual = MakeHostBuf((VkDeviceSize)equalVerts * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    HostBuf vbFirst = MakeHostBuf((VkDeviceSize)matrixVerts * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    HostBuf vbLast = MakeHostBuf((VkDeviceSize)matrixVerts * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

    {
        Vertex *v = (Vertex *)vbEqual.map;
        for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
            uint32_t raw = 0x3f800000u | rate;
            MakeTileTri(v + rate * 3u, rate, 0u, 0u, raw, raw, raw);
        }
    }
    {
        Vertex *vf = (Vertex *)vbFirst.map;
        Vertex *vl = (Vertex *)vbLast.map;
        uint32_t idx = 0;
        for (uint32_t perm = 0; perm < NUM_PERMS; perm++) {
            for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
                uint32_t expRaw = 0x3f800000u | rate;
                uint32_t alt1 = 0x3f800000u | ((rate + 5u) & 0xfu);
                uint32_t alt2 = 0x3f800000u | ((rate + 11u) & 0xfu);
                /* FIRST: provoking vertex is v[0]; LAST: provoking vertex is v[2]. */
                MakeTileTri(vf + idx * 3u, rate, perm, perm, expRaw, alt1, alt2);
                MakeTileTri(vl + idx * 3u, rate, perm, perm, alt1, alt2, expRaw);
                idx++;
            }
        }
    }

    const size_t readbackBytes = (size_t)RT_WIDTH * RT_HEIGHT * 2u * sizeof(uint32_t);
    HostBuf staging = MakeHostBuf((VkDeviceSize)readbackBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    uint32_t *bufEqual = (uint32_t *)malloc(readbackBytes);
    uint32_t *bufFirst = (uint32_t *)malloc(readbackBytes);
    uint32_t *bufLast = (uint32_t *)malloc(readbackBytes);
    if (!bufEqual || !bufFirst || !bufLast) {
        fprintf(stderr, "p0_probe: host readback allocation failed\n");
        return 3;
    }

    VkCommandPool cmdPool = VK_NULL_HANDLE;
    {
        VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        cpi.queueFamilyIndex = family;
        VK(vkCreateCommandPool(dev, &cpi, NULL, &cmdPool));
    }
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    {
        VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cai.commandPool = cmdPool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    }
    VkFence fence = VK_NULL_HANDLE;
    {
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VK(vkCreateFence(dev, &fci, NULL, &fence));
    }

    /* ---- Execute GPU passes ---- */
    RunPass(cmdPool, cmd, fence, rp, fb, colorImg, pipeFirst, vbEqual.buf, equalVerts, &staging, bufEqual);
    RunPass(cmdPool, cmd, fence, rp, fb, colorImg, pipeFirst, vbFirst.buf, matrixVerts, &staging, bufFirst);
    if (canTestLast) {
        RunPass(cmdPool, cmd, fence, rp, fb, colorImg, pipeLast, vbLast.buf, matrixVerts, &staging, bufLast);
    }

    /* ---- Group A: Equal-vertex bit-exactness control (16 cases) ---- */
    uint32_t equalPass = 0;
    printf("\n--- GROUP A: EQUAL_VERTEX_CONTROL (16 cases) ---\n");
    for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
        uint32_t expRaw = 0x3f800000u | rate;
        CheckResult r = CheckTile(bufEqual, rate, 0u, expRaw, expRaw, expRaw, 0);
        int ok = (r.passR && r.passG);
        if (ok) equalPass++;
        printf("EQUAL rate=%2u expected=0x%08x got_smooth_R=0x%08x(%s) got_flat_G=0x%08x(live=%d,ctrl=0x%08x,%s) "
               "uR=%u/6 uG=%u/6 clear=%d status=%s\n",
               rate, expRaw, r.r, TagName(r.rTag), r.g, r.liveBit, r.gCtrl, TagName(r.gTag),
               r.uniformR, r.uniformG, r.sentinelClean, ok ? "PASS" : "FAIL");
    }

    /* ---- Group B: Distinct-vertex provoking-vertex matrix (48 FIRST + 48 LAST) ---- */
    uint32_t flatPassTotal = 0;
    uint32_t flatCasesTotal = 0;
    uint32_t firstSmoothPass = 0, firstProv = 0, firstAlt1 = 0, firstAlt2 = 0, firstOther = 0;
    uint32_t lastSmoothPass = 0, lastProv = 0, lastAlt1 = 0, lastAlt2 = 0, lastOther = 0;
    int anyHarnessAnomaly = 0;

    printf("\n--- GROUP B: DISTINCT_VERTEX_FIRST (48 cases) ---\n");
    for (uint32_t perm = 0; perm < NUM_PERMS; perm++) {
        for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
            uint32_t expRaw = 0x3f800000u | rate;
            uint32_t alt1 = 0x3f800000u | ((rate + 5u) & 0xfu);
            uint32_t alt2 = 0x3f800000u | ((rate + 11u) & 0xfu);
            CheckResult r = CheckTile(bufFirst, rate, perm, expRaw, alt1, alt2, 1);
            flatCasesTotal++;
            if (r.passG) flatPassTotal++;
            if (r.passR) firstSmoothPass++;
            if (r.uniformG != 6u || !r.sentinelClean || r.liveBit != 1) anyHarnessAnomaly = 1;
            switch (r.rTag) {
            case TAG_PROV: firstProv++; break;
            case TAG_ALT1: firstAlt1++; break;
            case TAG_ALT2: firstAlt2++; break;
            default:       firstOther++; break;
            }
            const char *st = (r.passR && r.passG) ? "PASS"
                           : (!r.passG ? "FAIL_FLAT_CTRL" : "FAIL_SMOOTH_P0");
            printf("CASE mode=FIRST perm=%u rate=%2u expected=0x%08x alt1=0x%08x alt2=0x%08x "
                   "got_smooth_R=0x%08x(%s) got_flat_G=0x%08x(live=%d,ctrl=0x%08x,%s) "
                   "uR=%u/6 uG=%u/6 clear=%d status=%s\n",
                   perm, rate, expRaw, alt1, alt2, r.r, TagName(r.rTag), r.g, r.liveBit, r.gCtrl,
                   TagName(r.gTag), r.uniformR, r.uniformG, r.sentinelClean, st);
        }
    }

    printf("\n--- GROUP B: DISTINCT_VERTEX_LAST (48 cases) ---\n");
    if (!canTestLast) {
        printf("LAST_UNSUPPORTED (VK_EXT_provoking_vertex=%d, provokingVertexLast=%u)\n",
               sel->hasPvExt, sel->hasPvExt ? (unsigned)sel->pvFeat.provokingVertexLast : 0u);
    } else {
        for (uint32_t perm = 0; perm < NUM_PERMS; perm++) {
            for (uint32_t rate = 0; rate < NUM_RATES; rate++) {
                uint32_t expRaw = 0x3f800000u | rate;
                uint32_t alt1 = 0x3f800000u | ((rate + 5u) & 0xfu);
                uint32_t alt2 = 0x3f800000u | ((rate + 11u) & 0xfu);
                CheckResult r = CheckTile(bufLast, rate, perm, expRaw, alt1, alt2, 1);
                flatCasesTotal++;
                if (r.passG) flatPassTotal++;
                if (r.passR) lastSmoothPass++;
                if (r.uniformG != 6u || !r.sentinelClean || r.liveBit != 1) anyHarnessAnomaly = 1;
                switch (r.rTag) {
                case TAG_PROV: lastProv++; break;
                case TAG_ALT1: lastAlt1++; break;
                case TAG_ALT2: lastAlt2++; break;
                default:       lastOther++; break;
                }
                const char *st = (r.passR && r.passG) ? "PASS"
                               : (!r.passG ? "FAIL_FLAT_CTRL" : "FAIL_SMOOTH_P0");
                printf("CASE mode=LAST  perm=%u rate=%2u expected=0x%08x alt1=0x%08x alt2=0x%08x "
                       "got_smooth_R=0x%08x(%s) got_flat_G=0x%08x(live=%d,ctrl=0x%08x,%s) "
                       "uR=%u/6 uG=%u/6 clear=%d status=%s\n",
                       perm, rate, expRaw, alt1, alt2, r.r, TagName(r.rTag), r.g, r.liveBit, r.gCtrl,
                       TagName(r.gTag), r.uniformR, r.uniformG, r.sentinelClean, st);
            }
        }
    }

    /* ---- Group C: Mandatory Negative Control (same CheckTile on EQUAL rate=5 with disjoint wrong expected) ---- */
    printf("\n--- GROUP C: NEGATIVE_CONTROL (1 case) ---\n");
    const uint32_t negRate = 5u;
    const uint32_t negWrongExpected = 0x3f800000u | ((negRate + 1u) & 0xfu);
    const uint32_t negTrueVal = 0x3f800000u | negRate;
    CheckResult negRes = CheckTile(bufEqual, negRate, 0u, negWrongExpected, negWrongExpected, negWrongExpected, 0);
    int negCaught = (!negRes.passR && !negRes.passG);
    printf("NEGCTRL source=EQUAL,rate=%u wrong_expected=0x%08x true_val=0x%08x "
           "got_smooth_R=0x%08x(%s) got_flat_G=0x%08x(live=%d,ctrl=0x%08x,%s) "
           "passR=%d passG=%d status=%s\n",
           negRate, negWrongExpected, negTrueVal,
           negRes.r, TagName(negRes.rTag), negRes.g, negRes.liveBit, negRes.gCtrl, TagName(negRes.gTag),
           negRes.passR, negRes.passG,
           negCaught ? "FAIL (NEGATIVE_CONTROL_CAUGHT)" : "PASS (NEGATIVE_CONTROL_MISSED)");

    /* ---- Summary & Verdict ---- */
    printf("\n--- SUMMARY ---\n");
    printf("EQUAL_VERTEX_CONTROL: %u/%u\n", equalPass, NUM_RATES);
    printf("FLAT_SHADE_1_CONTROL: %u/%u\n", flatPassTotal, flatCasesTotal);
    printf("SMOOTH_P0_FIRST: %u/48 (prov=%u, alt1=%u, alt2=%u, other=%u)\n",
           firstSmoothPass, firstProv, firstAlt1, firstAlt2, firstOther);
    if (canTestLast) {
        printf("SMOOTH_P0_LAST: %u/48 (prov=%u, alt1=%u, alt2=%u, other=%u)\n",
               lastSmoothPass, lastProv, lastAlt1, lastAlt2, lastOther);
    } else {
        printf("SMOOTH_P0_LAST: LAST_UNSUPPORTED\n");
    }
    printf("NEGATIVE_CONTROL: %s\n",
           negCaught ? "CAUGHT (expected fail -> failed as required)" : "MISSED (HARNESS_ERROR)");

    const char *verdict = "HARNESS_ERROR";
    int exitCode = 1;
    if (!negCaught || equalPass != NUM_RATES || flatPassTotal != flatCasesTotal || anyHarnessAnomaly) {
        verdict = "HARNESS_ERROR";
        exitCode = 1;
    } else if (canTestLast) {
        if (firstSmoothPass == 48u && lastSmoothPass == 48u) {
            verdict = "P0_IS_PROVOKING";
            exitCode = 0;
        } else {
            verdict = "P0_NOT_PROVOKING_ON_SMOOTH";
            exitCode = requireProvoking ? 1 : 0;
        }
    } else {
        if (firstSmoothPass == 48u) {
            verdict = "P0_IS_PROVOKING_FIRST_ONLY";
            exitCode = requireProvoking ? 1 : 0;
        } else {
            verdict = "P0_NOT_PROVOKING_ON_SMOOTH";
            exitCode = requireProvoking ? 1 : 0;
        }
    }
    printf("VERDICT: %s\n", verdict);
    printf("elapsed_ms=%.2f\n", NowMs() - startMs);

    /* ---- Cleanup ---- */
    VK(vkDeviceWaitIdle(dev));
    free(bufEqual);
    free(bufFirst);
    free(bufLast);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, cmdPool, NULL);
    DestroyHostBuf(&staging);
    DestroyHostBuf(&vbLast);
    DestroyHostBuf(&vbFirst);
    DestroyHostBuf(&vbEqual);
    if (pipeLast) vkDestroyPipeline(dev, pipeLast, NULL);
    vkDestroyPipeline(dev, pipeFirst, NULL);
    vkDestroyShaderModule(dev, fsMod, NULL);
    vkDestroyShaderModule(dev, vsMod, NULL);
    vkDestroyPipelineLayout(dev, pipeLayout, NULL);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyRenderPass(dev, rp, NULL);
    vkDestroyImageView(dev, colorView, NULL);
    vkDestroyImage(dev, colorImg, NULL);
    vkFreeMemory(dev, colorMem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    SetEvent(deadlineEvent);
    return exitCode;
}
