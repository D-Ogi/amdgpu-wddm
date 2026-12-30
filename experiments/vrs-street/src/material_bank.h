/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nagi {
namespace foliage_r3 { struct SharedFoliageAtlas; }

// Supported DXGI_FORMAT values (exact DXGI numeric constants to avoid header bloat).
namespace DxgiFmt {
    static constexpr uint32_t Unknown           = 0u;
    static constexpr uint32_t R16G16B16A16Float = 10u; // DXGI_FORMAT_R16G16B16A16_FLOAT
    static constexpr uint32_t R8G8B8A8Unorm     = 28u; // DXGI_FORMAT_R8G8B8A8_UNORM
    static constexpr uint32_t R8G8B8A8UnormSrgb = 29u; // DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
    static constexpr uint32_t R32Float          = 41u; // DXGI_FORMAT_R32_FLOAT
    static constexpr uint32_t BC4Unorm          = 80u; // DXGI_FORMAT_BC4_UNORM
    static constexpr uint32_t BC5Unorm          = 83u; // DXGI_FORMAT_BC5_UNORM
    static constexpr uint32_t BC7Unorm          = 98u; // DXGI_FORMAT_BC7_UNORM
    static constexpr uint32_t BC7UnormSrgb      = 99u; // DXGI_FORMAT_BC7_UNORM_SRGB
} // namespace DxgiFmt

enum class TextureSemantic : uint32_t {
    BaseColorSrgb = 0, // sRGB color: mip filter in linear RGB, stored as *_SRGB
    Normal        = 1, // Tangent-space DirectX (-Y) normal: mip filter renormalized
    Roughness     = 2, // Linear scalar roughness
    Mask          = 3, // Linear alpha/dirt mask
    LinearColor   = 4, // General linear RGBA
    SkyCube       = 5, // HDR cubemap
};

// Matches StructuredBuffer<float4> gMaterialInfo : register(t13).
struct MaterialInfoEntry {
    float uvScaleX = 1.0f;    // 1 / tileWidthMeters
    float uvScaleY = 1.0f;    // 1 / tileHeightMeters
    float metallic = 0.0f;    // constant material metalness
    float alphaCutoff = 0.0f; // alpha-test threshold (0 = opaque)
};
static_assert(sizeof(MaterialInfoEntry) == 16u, "MaterialInfoEntry must be 16 bytes");

struct MaterialArraySpec {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    uint32_t dxgiFormat = DxgiFmt::Unknown;
    bool     srgb = false;
};

struct MipSlice {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rowPitch = 0;
    uint32_t slicePitch = 0;
    size_t   dataOffset = 0;
};

// CPU staging image holding all subresources in D3D subresource order: sub = mip + slice * mipLevels.
struct TextureImage {
    uint32_t              width = 0;
    uint32_t              height = 0;
    uint32_t              mipLevels = 0;
    uint32_t              arraySize = 1;
    uint32_t              dxgiFormat = DxgiFmt::Unknown;
    bool                  isCubemap = false;
    std::vector<MipSlice> subresources;
    std::vector<uint8_t>  data;
    uint64_t              contentHash = 0;

    bool Valid() const {
        return width > 0 && height > 0 && mipLevels > 0 && arraySize > 0 &&
               dxgiFormat != DxgiFmt::Unknown && !data.empty() &&
               subresources.size() == (size_t)mipLevels * arraySize;
    }

    size_t SubresourceIndex(uint32_t mip, uint32_t slice = 0u) const {
        return (size_t)slice * mipLevels + mip;
    }

    uint64_t TotalBytes() const { return (uint64_t)data.size(); }
};

// Strictly homogeneous Texture2DArray staging bank.
// Every layer MUST match spec (width, height, dxgiFormat, mipLevels).
class TextureArrayBank {
public:
    void Clear();

    // Optionally pre-configure the expected spec before adding layer 0.
    bool Configure(const MaterialArraySpec& spec, std::string& outError);

    // Strictly validates (width, height, dxgiFormat, mipLevels) against spec.
    // Locks spec on layer 0 if not pre-configured. Rejects any mismatch with a clear error.
    bool AddLayer(const TextureImage& image, std::string& outError);

    const MaterialArraySpec& Spec() const { return m_spec; }
    uint32_t LayerCount() const { return (uint32_t)m_layers.size(); }
    const std::vector<TextureImage>& Layers() const { return m_layers; }
    const TextureImage& Layer(uint32_t index) const { return m_layers[index]; }

    uint64_t TotalBytes() const;
    uint64_t ContentHash() const;

private:
    MaterialArraySpec         m_spec{};
    std::vector<TextureImage> m_layers;
};

// CPU staging bank for the frozen register contract (t5..t13):
//   t5  : gShadowMap     (Texture2DArray<float>, 1x1x1 = 1.0f default)
//   t6  : gMatBase       (Texture2DArray<float4>, sRGB albedo + alpha mask)
//   t7  : gMatNormal     (Texture2DArray<float4>, tangent-space normal)
//   t8  : gMatRough      (Texture2DArray<float4>, roughness)
//   t9  : gRoomWindows   (Texture2DArray<float4>, up to 16x512^2 sRGB)
//   t10 : gSky           (TextureCube<float4>, 256^2 x 6 RGBA16F + full mips)
//   t11 : gDepthAo       (Texture2D<float>, 1x1 R32_FLOAT = 1.0f default)
//   t12 : gScreenRefl    (Texture2D<float4>, 1x1 = 0.0f default)
//   t13 : gMaterialInfo  (StructuredBuffer<float4>, MaterialInfoEntry[N])
class MaterialBank {
public:
    static constexpr uint64_t kMaxSceneVramBytes = 256ull * 1024ull * 1024ull;

    TextureArrayBank               matBase;
    TextureArrayBank               matNormal;
    TextureArrayBank               matRough;
    TextureArrayBank               roomWindows;
    TextureImage                   skyCube;
    TextureImage                   foliageAtlas;
    bool SetFoliageAtlas(const foliage_r3::SharedFoliageAtlas& atlas);
    TextureImage                   defaultDepthAo;
    TextureImage                   defaultScreenRefl;
    TextureImage                   defaultShadowMap;
    std::vector<MaterialInfoEntry> materialInfo;
    std::vector<std::string>       layerNames;

    void Clear();

    // Populate safe 1x1 defaults for inactive slots (gDepthAo=1, gScreenRefl=0, gShadowMap=1,
    // 1x1 gRoomWindows, 1x1x6 gSky) so all bindings are always valid on D3D11/D3D12/Vulkan.
    void InitializeDefaults();

    // Build a procedural 256^2 x 6 RGBA16F sky cubemap with full mip chain (9 mips).
    void InitializeSkyCubemap(uint32_t faceSize = 256u);

    // Atomically add one PBR material layer (base + normal + rough + MaterialInfoEntry).
    // Validates each map against its TextureArrayBank spec; on mismatch, leaves bank unchanged.
    bool AddLayer(const std::string& name,
                  const TextureImage& baseImg,
                  const TextureImage& normalImg,
                  const TextureImage& roughImg,
                  const MaterialInfoEntry& info,
                  std::string& outError);

    // Load <baseDir>/<name>/<name>_{base,normal,rough}.dds (preferred) or .png.
    // If files are absent and allowFallback is true, synthesizes a deterministic fallback layer
    // matching the current bank spec (or 1x1 if layer 0).
    bool LoadMaterialLayer(const std::string& name,
                           const std::string& baseDir,
                           const MaterialInfoEntry& info,
                           bool allowFallback,
                           std::string& outError);

    // Load room window atlas layers (expects homogeneous sRGB textures, e.g. 512x512).
    bool AddRoomWindowLayer(const TextureImage& img, std::string& outError);

    uint32_t LayerCount() const { return (uint32_t)materialInfo.size(); }
    uint64_t TotalTextureBytes() const;

    // Fails closed if (geometryBytes + TotalTextureBytes()) exceeds maxBytes (default 256 MB).
    bool CheckBudget(uint64_t geometryBytes,
                     std::string& outError,
                     uint64_t maxBytes = kMaxSceneVramBytes) const;

    // Deterministic 64-bit FNV-1a manifest hash across all loaded textures and material info.
    uint64_t ManifestHash() const;
};

// Format and image loading utilities
bool IsSupportedMaterialFormat(uint32_t dxgiFormat);
bool IsBlockCompressedFormat(uint32_t dxgiFormat);
bool IsSrgbFormat(uint32_t dxgiFormat);
uint32_t FormatBytesPerUnit(uint32_t dxgiFormat);
uint32_t CalcFullMipCount(uint32_t width, uint32_t height);
const char* DxgiFormatName(uint32_t dxgiFormat);

bool LoadDdsMemory(const uint8_t* bytes, size_t size, TextureImage& out, std::string& outError);
bool LoadDdsFile(const std::string& path, TextureImage& out, std::string& outError);
bool LoadPngMemory(const uint8_t* bytes, size_t size, TextureSemantic semantic, TextureImage& out, std::string& outError);
bool LoadPngFile(const std::string& path, TextureSemantic semantic, TextureImage& out, std::string& outError);

TextureImage MakeSolidTexture2D(uint32_t width, uint32_t height, uint32_t mipLevels,
                                uint32_t dxgiFormat, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
TextureImage MakeSolidTexture2DFloat32(uint32_t width, uint32_t height, float value);
TextureImage MakeSolidTexture2DFloat16x4(uint32_t width, uint32_t height,
                                         float r, float g, float b, float a);

} // namespace nagi
