#pragma once
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include <cstdint>
#include <vector>

namespace rive::ore
{
class ContextGL;
class RenderPassGL;
class SamplerGL;
class TextureGL;

class BindGroupGL : public LITE_RTTI_OVERRIDE(BindGroup, BindGroupGL)
{
public:
  struct GLUBOBinding
  {
    unsigned int buffer = 0; // GLuint
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t binding = 0; // WGSL @binding, for sort
    bool hasDynamicOffset = false;
  };
  struct GLTexBinding
  {
    unsigned int texture = 0; // GLuint
    unsigned int target = 0;  // GLenum (GL_TEXTURE_2D etc.)
    uint32_t binding = 0;     // WGSL @binding, for pair lookup
    // Null for borrowed textures, whose mip range belongs to their owner.
    TextureGL* owned = nullptr;
    uint32_t baseLevel = 0;
    uint32_t maxLevel = 0;
  };
  struct GLStorageBinding
  {
    unsigned int buffer = 0; // GLuint
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t binding = 0; // WGSL @binding
  };

  struct GLImageBinding
  {
    unsigned int texture = 0; // GLuint
    uint32_t binding = 0;     // WGSL @binding
    uint32_t level = 0;
    uint32_t layer = 0;
    bool layered = false;
    unsigned int access = 0; // GLenum
    unsigned int format = 0; // GLenum
  };

  struct GLSamplerBinding
  {
    SamplerGL* sampler = nullptr; // held by m_retainedSamplers
    uint32_t binding = 0;         // WGSL @binding, for pair lookup
  };

  BindGroupGL() = default;
  ~BindGroupGL() override;

private:
  friend class ContextGL;
  friend class RenderPassGL;
  friend class ComputePassGL;
  friend SamplerGL* glBoundSampler(
      const rcp<BindGroup>* groups,
      uint32_t group,
      uint32_t binding);
  std::vector<GLUBOBinding> m_glUBOs;
  std::vector<GLStorageBinding> m_glStorage;
  std::vector<GLImageBinding> m_glImages;
  // Views made for m_glImages, deleted with the group.
  std::vector<unsigned int> m_glImageViews;
  std::vector<GLTexBinding> m_glTextures;
  std::vector<GLSamplerBinding> m_glSamplers;
};
// The sampler the bound `groups` hold at (group, binding), or null.
SamplerGL* glBoundSampler(
    const rcp<BindGroup>* groups,
    uint32_t group,
    uint32_t binding);

// The first sampler `pairs` give the texture at (group, binding) from `first`
// on that compares, or that does not, among the bound `groups`.
SamplerGL* glPairedSampler(
    const std::vector<TextureSamplerPair>& pairs,
    size_t first,
    const rcp<BindGroup>* groups,
    uint32_t group,
    uint32_t binding,
    bool comparison);

} // namespace rive::ore
