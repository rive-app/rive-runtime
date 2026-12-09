#pragma once
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/rive_render_image.hpp"
#include <vector>

namespace rive::ore
{
class ContextGL;
class RenderPassGL;

class TextureGL : public LITE_RTTI_OVERRIDE(Texture, TextureGL)
{
public:
  TextureGL(const TextureDesc& desc) : lite_rtti_override(desc) {}
  ~TextureGL() override;
  void uploadImpl(const TextureDataDesc& data) override;
  // GLES3 has no texture views, so a sampled view's mip range is texture
  // state. Expects the texture bound at `unit`.
  void setSampledLevels(uint32_t unit, uint32_t base, uint32_t max);
  unsigned int glTexture() const { return m_glTexture; }
  // A clear or a whole upload fills it, so it needs no zeros.
  void glMarkFilled(uint32_t mip, uint32_t layer);

private:
  friend class ContextGL;
  friend class RenderPassGL;
  unsigned int m_glTexture = 0;
  unsigned int m_glRenderbuffer = 0;
  unsigned int m_glTarget = 0; // GLenum
  // False only for textures wrapped from outside, which aren't ours to
  // delete.
  bool m_glOwnsTexture = true;
  // The context that made it, null for one wrapped from outside. Weak.
  const ContextGL* m_glOreContext = nullptr;
  uint32_t m_glBaseLevel = 0;
  uint32_t m_glMaxLevel = 0;
  // GL ES 3.0 cannot bind a multisampled texture, so a shader that reads
  // this one reads this single sample copy, resolved as each pass finishes.
  rcp<TextureGL> m_resolved;
  // Native GL makes a texture holding what its memory held. One flag per mip
  // of each layer or face nothing has filled yet, empty once none is left.
  std::vector<bool> m_glUnfilled;
  void glNothingFilled();
  // Zeros what an upload leaves of a mip nothing has filled.
  void glZeroAround(const TextureDataDesc& data);
  void glZero(uint32_t mip, uint32_t layer);
  void glZeroUnfilled();
};

// Attaches one mip of one layer, face or slice to the bound framebuffer, by
// the call its kind of texture takes.
void glAttachTextureLayer(
    unsigned int framebuffer, // GLenum
    unsigned int attachment,  // GLenum
    TextureType type,
    unsigned int texture,
    uint32_t mipLevel,
    uint32_t layer);

class TextureViewGL : public LITE_RTTI_OVERRIDE(TextureView, TextureViewGL)
{
public:
  TextureViewGL(rcp<Texture> texture, const TextureViewDesc& desc)
      : lite_rtti_override(std::move(texture), desc)
  {}
};
} // namespace rive::ore
