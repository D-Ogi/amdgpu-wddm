/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "runtime-image-memory.h"
namespace bc250::umd {
struct TextureImportDispatch {
    void *engine;
    HRESULT (*describe)(void *,const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *);
    HRESULT (*wrap)(void *,const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **);
    HRESULT (*wait)(void *,ID3D11Texture2D *);
    ULONG (*release)(ID3D11Texture2D *);
};
TextureImportDispatch texture_import_dispatch(IBc250DxvkDevice &);
struct RuntimeTexture {
    RuntimeImage image{};
    ID3D11Texture2D *texture=nullptr;
    bool retained=false; // Final Release found an unexpected surviving owner.
    VkImageCreateInfo preparedInfo{}; // pNext belongs to engine device until its final Release (engine ABI)
    RuntimeImageLayout preparedLayout{};
};
HRESULT prepare_runtime_nv12(RuntimeDevice &,VkDevice,const RuntimeImageDispatch &,
    const TextureImportDispatch &,const D3D11_TEXTURE2D_DESC1 &,RuntimeTexture &);
HRESULT bind_runtime_nv12(RuntimeDevice &,VkDevice,const RuntimeImageDispatch &,
    const TextureImportDispatch &,const VkPhysicalDeviceMemoryProperties &,
    const D3D11_TEXTURE2D_DESC1 &,const bc250_host_import &,RuntimeTexture &);
HRESULT create_runtime_texture(RuntimeDevice &,VkDevice,const RuntimeImageDispatch &,
    const TextureImportDispatch &,const VkPhysicalDeviceMemoryProperties &,
    const D3D11_TEXTURE2D_DESC1 &,const bc250_host_import &,VkDeviceSize pitch,RuntimeTexture &);
HRESULT close_runtime_texture(HostBridge &,VkDevice,const RuntimeImageDispatch &,
    const TextureImportDispatch &,RuntimeTexture &);
}
