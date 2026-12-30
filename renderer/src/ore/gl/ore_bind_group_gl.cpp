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
    if (pair.textureGroup != group || pair.textureBinding != binding ||
        pair.samplerGroup >= kMaxBindGroups)
      continue;
    auto* glBg = lite_rtti_cast<BindGroupGL*>(groups[pair.samplerGroup].get());
    if (glBg == nullptr)
      continue;
    for (const auto& samp : glBg->m_glSamplers)
    {
      if (samp.binding != pair.samplerBinding)
        continue;
      if (samp.sampler == nullptr || samp.sampler->comparison() == comparison)
        return samp.sampler;
    }
  }
  return nullptr;
}

} // namespace rive::ore
