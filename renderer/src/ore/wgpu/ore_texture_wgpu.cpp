/*
 * Copyright 2025 Rive
 */

#include "ore_texture_wgpu.hpp"
#include "rive/renderer/ore/ore_context_wgpu.hpp"
#include "rive/renderer/ore/ore_types.hpp"
#include "rive/rive_types.hpp"
#include <cstring>
#include <vector>

namespace rive::ore
{

TextureWGPU::~TextureWGPU()
{
  // A browser frees a dropped handle's memory only once it collects garbage.
  if (manager() != nullptr && m_wgpuTexture != nullptr)
    m_wgpuTexture.Destroy();
}

void TextureWGPU::uploadImpl(const TextureDataDesc& data)
{
  assert(m_wgpuTexture != nullptr);
  assert(data.data != nullptr);
  // A queue write would land ahead of a copy or a pass the frame has
  // already encoded.
  if (m_wgpuOreContext != nullptr && m_wgpuOreContext->uploadFollowsFrame(this))
  {
    m_wgpuOreContext->uploadInOrder(this, data);
    return;
  }
  wgpu::TexelCopyTextureInfo dst{};

  dst.texture = m_wgpuTexture;
  dst.mipLevel = data.mipLevel;
  // A 3D texture's third coordinate is its depth, and it has one layer.
  dst.origin = {
      data.x,
      data.y,
      type() == TextureType::texture3D ? data.z : data.layer};
  dst.aspect = wgpu::TextureAspect::All;

  constexpr uint32_t kDawnBytesPerRowAlignment = 256;
  uint32_t bpt = textureFormatBytesPerTexel(m_format);
  uint32_t actualBytesPerRow = data.bytesPerRow;
  uint32_t rowsPerImage = data.rowsPerImage;

  // Dawn requires bytesPerRow to be a multiple of 256 when height > 1.
  // If the data is tightly packed and doesn't meet alignment, upload row by
  // row for uncompressed 2D textures (bpt != 0, depth == 1): height == 1 per
  // call allows WGPU_COPY_STRIDE_UNDEFINED, avoiding the alignment
  // requirement. Block compressed formats (bpt == 0) go as they are, in rows
  // of blocks. For depth > 1, bytesPerRow and rowsPerImage must be
  // valid — callers are expected to supply aligned strides for 3D/array
  // uploads.
  bool needsRowByRow = (bpt != 0) && (data.height > 1) && (data.depth == 1) &&
                       (actualBytesPerRow % kDawnBytesPerRowAlignment != 0);
  // WebGPU writes a depth texture only whole, so its rows are moved apart.
  std::vector<uint8_t> apart;
  if (needsRowByRow && textureFormatIsDepthStencil(m_format))
  {
    const uint32_t rowBytes = data.width * bpt;
    const uint32_t stride = (rowBytes + kDawnBytesPerRowAlignment - 1) /
                            kDawnBytesPerRowAlignment *
                            kDawnBytesPerRowAlignment;
    apart.resize(size_t(stride) * data.height);
    for (uint32_t y = 0; y < data.height; ++y)
    {
      memcpy(
          &apart[size_t(y) * stride],
          static_cast<const uint8_t*>(data.data) +
              size_t(y) * actualBytesPerRow,
          rowBytes);
    }
    actualBytesPerRow = stride;
    rowsPerImage = data.height;
    needsRowByRow = false;
  }
  const void* texels = apart.empty() ? data.data : apart.data();
  if (needsRowByRow)
  {
    // Use the packed pixel size (no padding) as the data size passed to
    // WriteTexture — WGPU_COPY_STRIDE_UNDEFINED means Dawn expects packed
    // data for a single row. Advance rowPtr by the full source stride so
    // any caller-provided row padding is correctly skipped.
    uint32_t packedRowBytes = data.width * bpt;
    wgpu::TexelCopyBufferLayout rowLayout{};

    rowLayout.bytesPerRow = WGPU_COPY_STRIDE_UNDEFINED;
    rowLayout.rowsPerImage = WGPU_COPY_STRIDE_UNDEFINED;
    wgpu::Extent3D rowExtent{data.width, 1, 1};
    const uint8_t* rowPtr = static_cast<const uint8_t*>(data.data);
    for (uint32_t y = 0; y < data.height; ++y)
    {
      dst.origin.y = data.y + y;
      m_wgpuQueue
          .WriteTexture(&dst, rowPtr, packedRowBytes, &rowLayout, &rowExtent);
      rowPtr += actualBytesPerRow;
    }
    return;
  }

  wgpu::TexelCopyBufferLayout layout{};
  layout.bytesPerRow = actualBytesPerRow;
  layout.rowsPerImage = rowsPerImage;

  wgpu::Extent3D extent{data.width, data.height, data.depth};

  uint32_t dataSize = actualBytesPerRow * rowsPerImage * data.depth;
  m_wgpuQueue.WriteTexture(&dst, texels, dataSize, &layout, &extent);
}

} // namespace rive::ore
