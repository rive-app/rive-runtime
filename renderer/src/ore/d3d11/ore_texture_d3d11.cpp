/*
 * Copyright 2025 Rive
 */

#include "ore_texture_d3d11.hpp"
#include "rive/renderer/ore/ore_context_d3d11.hpp"
#include "rive/rive_types.hpp"

#include <d3d11.h>

namespace rive::ore
{

#if defined(ORE_BACKEND_D3D11)

void TextureD3D11::uploadImpl(const TextureDataDesc& data)
{
  assert(m_d3d11Context != nullptr);
  assert(m_d3d11Texture != nullptr);
  assert(data.data != nullptr);
  if (m_d3d11OreContext != nullptr && m_d3d11OreContext->m_d3d11PassOpen)
  {
    failUpload(kUploadInsidePass);
    return;
  }

  UINT subresource = D3D11CalcSubresource(
      data.mipLevel,
      data.layer,
      m_numMipmaps);

  D3D11_BOX box{};
  box.left = data.x;
  box.top = data.y;
  box.front = data.z;
  box.right = data.x + data.width;
  box.bottom = data.y + data.height;
  box.back = data.z + data.depth;

  // A depth texture is written whole and with no box, as ANGLE writes one.
  m_d3d11Context->UpdateSubresource(
      m_d3d11Texture.Get(),
      subresource,
      textureFormatIsDepthStencil(m_format) ? nullptr : &box,
      data.data,
      data.bytesPerRow,
      data.bytesPerRow * data.rowsPerImage);
}

void TextureD3D11::zeroImpl(uint32_t mip, uint32_t layer)
{
  m_d3d11OreContext->d3d11Zero(this, mip, layer);
}

#endif // ORE_BACKEND_D3D11

} // namespace rive::ore
