/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "ore_bind_group_gl.hpp"

#include "ore_sampler_gl.hpp"

namespace rive::ore
{

#if defined(ORE_BACKEND_GL)
BindGroupGL::~BindGroupGL()
{
  if (!m_glImageViews.empty())
    glDeleteTextures(
        static_cast<GLsizei>(m_glImageViews.size()),
        m_glImageViews.data());
}
#endif

SamplerGL* glBoundSampler(
    const rcp<BindGroup>* groups,
    uint32_t group,
    uint32_t binding)
{
  if (group >= kMaxBindGroups)
    return nullptr;
  auto* glBg = lite_rtti_cast<BindGroupGL*>(groups[group].get());
  if (glBg == nullptr)
    return nullptr;
  for (const auto& samp : glBg->m_glSamplers)
  {
    if (samp.binding == binding)
      return samp.sampler;
  }
  return nullptr;
}

SamplerGL* glPairedSampler(
    const std::vector<TextureSamplerPair>& pairs,
    size_t first,
    const rcp<BindGroup>* groups,
    uint32_t group,
    uint32_t binding,
    bool comparison)
{
  for (size_t i = first; i < pairs.size(); ++i)
  {
    const TextureSamplerPair& pair = pairs[i];
    if (pair.textureGroup != group || pair.textureBinding != binding)
      continue;
    SamplerGL* sampler = glBoundSampler(
        groups,
        pair.samplerGroup,
        pair.samplerBinding);
    if (sampler != nullptr && sampler->comparison() == comparison)
      return sampler;
  }
  return nullptr;
}

} // namespace rive::ore
