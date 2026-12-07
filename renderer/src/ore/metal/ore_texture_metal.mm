/*
 * Copyright 2025 Rive
 */

#include "ore_texture_metal.hpp"
#include "rive/renderer/ore/ore_context_metal.hpp"
#include "rive/rive_types.hpp"

#import <Metal/Metal.h>

namespace rive::ore
{

void TextureMetal::uploadImpl(const TextureDataDesc& data)
{
  assert(m_mtlTexture != nil);
  assert(data.data != nullptr);

  // Private textures (ContextMetal::mtlMakeTexture) take no `replaceRegion:`,
  // and a write here could land ahead of a copy the GPU has yet to run.
  if (m_mtlOreContext != nullptr &&
      (m_mtlCopied || m_mtlTexture.storageMode == MTLStorageModePrivate))
  {
    m_mtlOreContext->uploadThroughBlit(this, data);
    return;
  }

  // A compressed block that overhangs the mip stops at its edge.
  MTLRegion region = MTLRegionMake3D(
      data.x,
      data.y,
      data.z,
      uploadWidth(data),
      uploadHeight(data),
      data.depth);

  // Apple's `replaceRegion:` docs require `bytesPerImage = 0` for
  // non-array 2D textures (Metal API Validation aborts on any other
  // value). For texture3D / array2D the value is the per-slice stride.
  const NSUInteger mtlBytesPerImage = (m_type == TextureType::texture3D ||
                                       m_type == TextureType::array2D)
                                          ? static_cast<NSUInteger>(
                                                data.bytesPerRow) *
                                                data.rowsPerImage
                                          : 0;

  [m_mtlTexture replaceRegion:region
                  mipmapLevel:data.mipLevel
                        slice:data.layer
                    withBytes:data.data
                  bytesPerRow:data.bytesPerRow
                bytesPerImage:mtlBytesPerImage];
}

} // namespace rive::ore
