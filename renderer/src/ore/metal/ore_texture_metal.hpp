#pragma once
#include "rive/renderer/ore/ore_texture.hpp"
#import <Metal/Metal.h>

namespace rive::ore
{
class ContextMetal;

class TextureMetal : public LITE_RTTI_OVERRIDE(Texture, TextureMetal)
{
public:
  TextureMetal(const TextureDesc& desc) : lite_rtti_override(desc) {}
  ~TextureMetal() override = default; // ARC releases m_mtlTexture
  void uploadImpl(const TextureDataDesc& data) override;
  id<MTLTexture> mtlTexture() const { return m_mtlTexture; }

private:
  friend class ContextMetal;
  id<MTLTexture> m_mtlTexture = nil;
  // Uploads into Private storage go through the context's command buffers.
  ContextMetal* m_mtlOreContext = nullptr;
  // Once a copy has read or written it, a CPU write could overtake the copy,
  // so its uploads go through command buffers too.
  bool m_mtlCopied = false;
  // The frame whose command buffer holds its last copy.
  uint64_t m_mtlCopyFrame = 0;
};

class TextureViewMetal
    : public LITE_RTTI_OVERRIDE(TextureView, TextureViewMetal)
{
public:
  TextureViewMetal(rcp<Texture> texture, const TextureViewDesc& desc)
      : lite_rtti_override(std::move(texture), desc)
  {}
  ~TextureViewMetal() override = default;
  id<MTLTexture> mtlTexture() const
  {
    return m_mtlTextureView
               ? m_mtlTextureView
               : static_cast<TextureMetal*>(m_texture.get())->mtlTexture();
  }

private:
  friend class ContextMetal;
  id<MTLTexture> m_mtlTextureView = nil;
};
} // namespace rive::ore
