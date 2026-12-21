/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/gpu_resource.hpp"
#include "utils/lite_rtti.hpp"
#include "rive/renderer/ore/ore_types.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace rive::ore
{

class Context;

class Texture : public rive::gpu::GPUResource, public ENABLE_LITE_RTTI(Texture)
{
public:
  uint32_t width() const { return m_width; }
  uint32_t height() const { return m_height; }
  uint32_t depthOrArrayLayers() const { return m_depthOrArrayLayers; }
  TextureFormat format() const { return m_format; }
  TextureType type() const { return m_type; }
  uint32_t numMipmaps() const { return m_numMipmaps; }
  // Layers a view can span: the six cube faces, the array count, else one.
  uint32_t arrayLayers() const
  {
    switch (m_type)
    {
      case TextureType::cube:
        return 6;
      case TextureType::array2D:
        return m_depthOrArrayLayers;
      default:
        return 1;
    }
  }
  uint32_t sampleCount() const { return m_sampleCount; }
  bool isRenderTarget() const { return m_renderTarget; }
  bool isStorageBinding() const { return m_storageBinding; }

  // Fills the zero fields of `data`, rejects a region outside the mip level
  // or a buffer too small for it, and hands the result to the backend.
  // Returns false with the reason in `outError` and uploads nothing.
  bool upload(TextureDataDesc data, std::string* outError = nullptr);
  // A filled region's sides in the mip's own texels, short of a compressed
  // block that reaches past its edge.
  uint32_t uploadWidth(const TextureDataDesc& data) const
  {
    return std::min(
        data.width,
        std::max(1u, m_width >> data.mipLevel) - data.x);
  }
  uint32_t uploadHeight(const TextureDataDesc& data) const
  {
    return std::min(
        data.height,
        std::max(1u, m_height >> data.mipLevel) - data.y);
  }
  // A clear or a whole upload fills it, so it needs no zeros.
  void markFilled(uint32_t mip, uint32_t layer);

  virtual ~Texture() = default;

protected:
  // Receives a desc whose fields are all filled and checked.
  virtual void uploadImpl(const TextureDataDesc& data) = 0;
  // Zeroes one mip of a layer or face, or of a volume whole.
  virtual void zeroImpl(uint32_t mip, uint32_t layer) {}
  uint32_t mipDepth(uint32_t mip) const
  {
    return m_type == TextureType::texture3D
               ? std::max(1u, m_depthOrArrayLayers >> mip)
               : 1;
  }
  // Native GL, Direct3D 11 and Metal promise nothing of what a new texture
  // holds.
  // One flag per mip of each layer or face nothing has filled yet, empty once
  // none is left.
  std::vector<bool> m_unfilled;
  void nothingFilled();
  // Zeros what an upload or a copy leaves of a mip nothing has filled.
  void zeroAround(const TextureDataDesc& data);
  void zeroUnfilled();
  // For an uploadImpl that could not upload: `upload` returns false with it.
  void failUpload(const char* why) { m_uploadFailure = why; }

  friend class Context;
  friend class TextureView;
  friend class RenderPass;

  Texture(const TextureDesc& desc)
      : rive::gpu::GPUResource(nullptr)
      , m_width(desc.width)
      , m_height(desc.height)
      , m_depthOrArrayLayers(desc.depthOrArrayLayers)
      , m_format(desc.format)
      , m_type(desc.type)
      , m_renderTarget(desc.renderTarget)
      , m_storageBinding(desc.storageBinding)
      , m_numMipmaps(desc.numMipmaps)
      , m_sampleCount(desc.sampleCount)
  {}

  Texture(rcp<rive::gpu::GPUResourceManager> manager, const TextureDesc& desc)
      : rive::gpu::GPUResource(std::move(manager))
      , m_width(desc.width)
      , m_height(desc.height)
      , m_depthOrArrayLayers(desc.depthOrArrayLayers)
      , m_format(desc.format)
      , m_type(desc.type)
      , m_renderTarget(desc.renderTarget)
      , m_storageBinding(desc.storageBinding)
      , m_numMipmaps(desc.numMipmaps)
      , m_sampleCount(desc.sampleCount)
  {}

  uint32_t m_width;
  uint32_t m_height;
  uint32_t m_depthOrArrayLayers;
  TextureFormat m_format;
  TextureType m_type;
  bool m_renderTarget;
  bool m_storageBinding;
  uint32_t m_numMipmaps;
  uint32_t m_sampleCount;

private:
  // Why the last uploadImpl could not upload, empty when it did.
  std::string m_uploadFailure;
};

class TextureView : public rive::gpu::GPUResource,
                    public ENABLE_LITE_RTTI(TextureView)
{
public:
  Texture* texture() const { return m_texture.get(); }
  TextureViewDimension dimension() const { return m_dimension; }
  TextureAspect aspect() const { return m_aspect; }
  uint32_t baseMipLevel() const { return m_baseMipLevel; }
  uint32_t mipCount() const { return m_mipCount; }
  uint32_t baseLayer() const { return m_baseLayer; }
  uint32_t layerCount() const { return m_layerCount; }
  // Extent of the base mip level, which is what a pass over this view
  // renders into.
  uint32_t width() const
  {
    return std::max(1u, m_texture->width() >> m_baseMipLevel);
  }
  uint32_t height() const
  {
    return std::max(1u, m_texture->height() >> m_baseMipLevel);
  }
  // Slices a pass can render into one at a time, zero unless the view is 3D.
  uint32_t depthSlices() const
  {
    return m_dimension == TextureViewDimension::texture3D
               ? std::max(1u, m_texture->depthOrArrayLayers() >> m_baseMipLevel)
               : 0;
  }

  virtual ~TextureView() = default;

protected:
  friend class Context;
  friend class RenderPass;

  TextureView(rcp<Texture> texture, const TextureViewDesc& desc)
      : rive::gpu::GPUResource(nullptr)
      , m_texture(std::move(texture))
      , m_dimension(desc.dimension)
      , m_aspect(desc.aspect)
      , m_baseMipLevel(desc.baseMipLevel)
      , m_mipCount(desc.mipCount)
      , m_baseLayer(desc.baseLayer)
      , m_layerCount(desc.layerCount)
  {}

  TextureView(
      rcp<rive::gpu::GPUResourceManager> manager,
      rcp<Texture> texture,
      const TextureViewDesc& desc)
      : rive::gpu::GPUResource(std::move(manager))
      , m_texture(std::move(texture))
      , m_dimension(desc.dimension)
      , m_aspect(desc.aspect)
      , m_baseMipLevel(desc.baseMipLevel)
      , m_mipCount(desc.mipCount)
      , m_baseLayer(desc.baseLayer)
      , m_layerCount(desc.layerCount)
  {}

  rcp<Texture> m_texture;
  TextureViewDimension m_dimension;
  TextureAspect m_aspect;
  uint32_t m_baseMipLevel;
  uint32_t m_mipCount;
  uint32_t m_baseLayer;
  uint32_t m_layerCount;
};

// A device takes no upload inside a pass of its own, as WebGPU's encoder.
inline constexpr const char* kUploadInsidePass =
    "upload: an upload cannot go inside a pass of the device's own";

inline bool uploadFail(std::string* outError, const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
inline bool uploadFail(std::string* outError, const char* fmt, ...)
{
  if (outError != nullptr)
  {
    va_list args;
    va_start(args, fmt);
    char buf[256];
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    *outError = buf;
  }
  return false;
}

inline bool Texture::upload(TextureDataDesc data, std::string* outError)
{
  if (data.data == nullptr)
  {
    return uploadFail(outError, "upload: data is null");
  }
  if (m_sampleCount > 1)
  {
    return uploadFail(
        outError,
        "upload: a multisampled texture takes no upload");
  }
  const bool depth16 = m_format == TextureFormat::depth16unorm;
  if (textureFormatIsDepthStencil(m_format) && !depth16)
  {
    return uploadFail(
        outError,
        "upload: of the depth and stencil formats only depth16unorm takes "
        "an upload");
  }
  if (data.mipLevel >= m_numMipmaps)
  {
    return uploadFail(
        outError,
        "upload: mipLevel %u exceeds %u levels",
        data.mipLevel,
        m_numMipmaps);
  }
  uint32_t layers = arrayLayers();
  if (data.layer >= layers)
  {
    return uploadFail(
        outError,
        "upload: layer %u exceeds %u layers",
        data.layer,
        layers);
  }
  // A compressed mip's last block counts whole, as in WebGPU.
  const uint32_t block = textureFormatBlockSide(m_format);
  uint32_t mipW = (std::max(1u, m_width >> data.mipLevel) + block - 1) / block *
                  block;
  uint32_t mipH = (std::max(1u, m_height >> data.mipLevel) + block - 1) /
                  block * block;
  uint32_t mipD = m_type == TextureType::texture3D
                      ? std::max(1u, m_depthOrArrayLayers >> data.mipLevel)
                      : 1u;
  if (data.x >= mipW || data.y >= mipH || data.z >= mipD)
  {
    return uploadFail(
        outError,
        "upload: origin (%u, %u, %u) outside mip %u (%ux%ux%u)",
        data.x,
        data.y,
        data.z,
        data.mipLevel,
        mipW,
        mipH,
        mipD);
  }
  if (data.width == 0)
  {
    data.width = mipW - data.x;
  }
  if (data.height == 0)
  {
    data.height = mipH - data.y;
  }
  if (data.depth == 0)
  {
    data.depth = mipD - data.z;
  }
  if (data.width > mipW - data.x || data.height > mipH - data.y ||
      data.depth > mipD - data.z)
  {
    return uploadFail(
        outError,
        "upload: region %ux%ux%u at (%u, %u, %u) exceeds mip %u "
        "(%ux%ux%u)",
        data.width,
        data.height,
        data.depth,
        data.x,
        data.y,
        data.z,
        data.mipLevel,
        mipW,
        mipH,
        mipD);
  }
  // As in WebGPU: Direct3D writes a depth texture no other way.
  if (depth16 && (data.width != mipW || data.height != mipH))
  {
    return uploadFail(outError, "upload: a depth texture takes a whole mip");
  }
  if (data.x % block != 0 || data.y % block != 0 || data.width % block != 0 ||
      data.height % block != 0)
  {
    return uploadFail(
        outError,
        "upload: the region is not made of whole %ux%u blocks of its "
        "compressed format",
        block,
        block);
  }
  const char* unit = block == 1 ? "texels" : "blocks";
  const uint32_t blockBytes = textureFormatBlockBytes(m_format);
  const uint32_t rowBytes = textureDataRowBytes(data, m_format);
  if (data.bytesPerRow == 0)
  {
    data.bytesPerRow = rowBytes;
  }
  else if (data.bytesPerRow % blockBytes != 0 || data.bytesPerRow < rowBytes)
  {
    return uploadFail(
        outError,
        "upload: bytesPerRow %u is not a multiple of %u bytes that covers "
        "%u %s",
        data.bytesPerRow,
        blockBytes,
        data.width / block,
        unit);
  }
  const uint32_t rows = textureDataRows(data, m_format);
  if (data.rowsPerImage == 0)
  {
    data.rowsPerImage = rows;
  }
  else if (data.rowsPerImage < rows)
  {
    return uploadFail(
        outError,
        "upload: rowsPerImage %u is less than the region's %u rows of %s",
        data.rowsPerImage,
        rows,
        unit);
  }
  uint64_t bytesPerImage = uint64_t(data.bytesPerRow) * data.rowsPerImage;
  // Three 32 bit factors can wrap 64 bits, and dataSize counts 32.
  if (bytesPerImage > UINT32_MAX / data.depth)
  {
    return uploadFail(
        outError,
        "upload: bytesPerRow %u by rowsPerImage %u by depth %u spans 4 GiB "
        "or more",
        data.bytesPerRow,
        data.rowsPerImage,
        data.depth);
  }
  uint64_t required = bytesPerImage * data.depth;
  if (data.dataSize != 0 && data.dataSize < required)
  {
    return uploadFail(
        outError,
        "upload: data is %u bytes but the region needs %llu",
        data.dataSize,
        static_cast<unsigned long long>(required));
  }
  m_uploadFailure.clear();
  zeroAround(data);
  uploadImpl(data);
  return m_uploadFailure.empty() ||
         uploadFail(outError, "%s", m_uploadFailure.c_str());
}

// A volume's mip is filled as one, its slices together.
inline void Texture::nothingFilled()
{
  m_unfilled.assign(std::max(1u, m_numMipmaps) * arrayLayers(), true);
}

inline void Texture::markFilled(uint32_t mip, uint32_t layer)
{
  if (m_unfilled.empty() || mipDepth(mip) > 1)
    return;
  if (m_type == TextureType::texture3D)
    layer = 0;
  m_unfilled[mip * arrayLayers() + layer] = false;
}

inline void Texture::zeroAround(const TextureDataDesc& data)
{
  if (m_unfilled.empty())
    return;
  const bool volume = m_type == TextureType::texture3D;
  const bool whole = data.x == 0 && data.y == 0 &&
                     uploadWidth(data) ==
                         std::max(1u, m_width >> data.mipLevel) &&
                     uploadHeight(data) ==
                         std::max(1u, m_height >> data.mipLevel) &&
                     (!volume ||
                      (data.z == 0 && data.depth == mipDepth(data.mipLevel)));
  const uint32_t layer = volume ? 0 : data.layer;
  const size_t at = data.mipLevel * arrayLayers() + layer;
  if (!m_unfilled[at])
    return;
  m_unfilled[at] = false;
  if (!whole)
    zeroImpl(data.mipLevel, layer);
}

inline void Texture::zeroUnfilled()
{
  const uint32_t perMip = arrayLayers();
  for (size_t at = 0; at < m_unfilled.size(); ++at)
  {
    if (m_unfilled[at])
      zeroImpl(
          static_cast<uint32_t>(at / perMip),
          static_cast<uint32_t>(at % perMip));
  }
  m_unfilled.clear();
}

// The clear value of an attachment whose format is an unsigned integer one,
// false for any other, which clears to floats.
inline bool integerClearColor(
    const ColorAttachment& attachment,
    std::array<uint32_t, 4>& outColor)
{
  const Texture* texture = attachment.view != nullptr
                               ? attachment.view->texture()
                               : nullptr;
  if (texture == nullptr || !textureFormatIsUint(texture->format()))
    return false;
  outColor = clearColorAsUint(attachment.clearColor, texture->format());
  return true;
}

// The array layer or 3D slice the attachment renders into.
inline uint32_t attachmentLayer(const ColorAttachment& attachment)
{
  return attachment.depthSlice != kDepthSliceUndefined
             ? attachment.depthSlice
             : attachment.view->baseLayer();
}

} // namespace rive::ore
