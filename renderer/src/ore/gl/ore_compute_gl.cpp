/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "ore_bind_group_gl.hpp"
#include "ore_buffer_gl.hpp"
#include "ore_compute_gl.hpp"
#include "ore_sampler_gl.hpp"
#include "ore_texture_gl.hpp"

#include <algorithm>

namespace rive::ore
{

#if defined(ORE_BACKEND_GL) && !defined(RIVE_WEBGL)

ComputePipelineGL::~ComputePipelineGL()
{
  if (m_glProgram != 0)
    glDeleteProgram(m_glProgram);
}

ComputePassGL::ComputePassGL(ContextGL* context)
    : ComputePass(context)
    , m_glContext(context)
{}

ComputePassGL::~ComputePassGL() { finish(); }

void ComputePassGL::applyPipeline(ComputePipeline*) {}

template <typename T> static void remember(std::vector<T>& bound, T value)
{
  if (std::find(bound.begin(), bound.end(), value) == bound.end())
    bound.push_back(value);
}

// The layout names a storage buffer read only or read write, and the map has
// a row for the one the shader declared.
static uint16_t storageSlot(
    const BindingMap& map,
    uint32_t group,
    uint32_t binding)
{
  constexpr BindingMap::Stage stage = BindingMap::Stage::CS;
  const uint16_t slot = map.lookup(
      group,
      binding,
      ResourceKind::StorageBufferRW,
      stage);
  return slot != BindingMap::kAbsent
             ? slot
             : map.lookup(group, binding, ResourceKind::StorageBufferRO, stage);
}

void ComputePassGL::bind()
{
  auto* pipeline = static_cast<ComputePipelineGL*>(m_pipeline.get());
  const BindingMap& map = pipeline->m_bindingMap;
  constexpr BindingMap::Stage stage = BindingMap::Stage::CS;
  glUseProgram(pipeline->m_glProgram);
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    // A group left at an index this pipeline binds nothing at stays out.
    auto* group = static_cast<BindGroupGL*>(m_groups[g].get());
    if (group == nullptr || !hasEntries(pipeline->m_layouts[g]))
      continue;
    uint32_t dynamicIndex = 0;
    for (const auto& ubo : group->m_glUBOs)
    {
      uint32_t offset = ubo.offset;
      if (ubo.hasDynamicOffset && dynamicIndex < m_groupOffsetCounts[g])
        offset += m_groupOffsets[g][dynamicIndex++];
      const uint16_t slot = map.lookup(
          g,
          ubo.binding,
          ResourceKind::UniformBuffer,
          stage);
      if (slot == BindingMap::kAbsent)
        continue;
      glBindBufferRange(GL_UNIFORM_BUFFER, slot, ubo.buffer, offset, ubo.size);
      remember(m_glUniformSlots, slot);
    }
    for (const auto& storage : group->m_glStorage)
    {
      const uint16_t slot = storageSlot(map, g, storage.binding);
      if (slot == BindingMap::kAbsent)
        continue;
      glBindBufferRange(
          GL_SHADER_STORAGE_BUFFER,
          slot,
          storage.buffer,
          storage.offset,
          storage.size);
      remember(m_glStorageSlots, slot);
    }
    for (const auto& image : group->m_glImages)
    {
      const uint16_t unit = map.lookup(
          g,
          image.binding,
          ResourceKind::StorageTexture,
          stage);
      if (unit == BindingMap::kAbsent)
        continue;
      glBindImageTexture(
          unit,
          image.texture,
          image.level,
          image.layered,
          image.layer,
          image.access,
          image.format);
      remember(m_glImageUnits, unit);
    }
    for (const auto& texture : group->m_glTextures)
    {
      const uint16_t unit = map.lookup(
          g,
          texture.binding,
          ResourceKind::SampledTexture,
          stage);
      if (unit == BindingMap::kAbsent)
        continue;
      // GLSL reads a texture and its sampler as one uniform at the texture's
      // unit, and its reads of another kind or sampler at its twins.
      const auto& pairs = pipeline->m_textureSamplerPairs;
      bindUnit(
          unit,
          texture,
          glPairedSampler(
              pairs,
              0,
              m_groups,
              g,
              texture.binding,
              pipeline->m_units.comparesAt(unit)));
      if (texture.owned != nullptr)
      {
        const bool whole = samplesOtherLevels(texture);
        texture.owned->setSampledLevels(
            unit,
            whole ? 0 : texture.baseLevel,
            whole ? texture.owned->numMipmaps() - 1 : texture.maxLevel);
      }
      for (const GLSamplerUnits::UnitTwin& twin : pipeline->m_units.twins)
      {
        if (twin.unit == unit)
          bindUnit(
              twin.twin,
              texture,
              twin.ownSampler ? glBoundSampler(
                                    m_groups,
                                    twin.samplerGroup,
                                    twin.samplerBinding)
                              : glPairedSampler(
                                    pairs,
                                    0,
                                    m_groups,
                                    g,
                                    texture.binding,
                                    false));
      }
    }
  }
  glActiveTexture(GL_TEXTURE0);
}

// Conflicting views sample the whole chain, as a render pass's do.
bool ComputePassGL::samplesOtherLevels(
    const BindGroupGL::GLTexBinding& texture) const
{
  for (const auto& bound : m_groups)
  {
    auto* group = static_cast<BindGroupGL*>(bound.get());
    if (group == nullptr)
      continue;
    for (const auto& other : group->m_glTextures)
    {
      if (other.owned == texture.owned &&
          (other.baseLevel != texture.baseLevel ||
           other.maxLevel != texture.maxLevel))
        return true;
    }
  }
  return false;
}

void ComputePassGL::bindUnit(
    uint16_t unit,
    const BindGroupGL::GLTexBinding& texture,
    SamplerGL* sampler)
{
  glActiveTexture(GL_TEXTURE0 + unit);
  glBindTexture(texture.target, texture.texture);
  glBindSampler(unit, sampler != nullptr ? sampler->m_glSampler : 0);
  remember(m_glTextureUnits, GLUnit{unit, texture.target});
}

void ComputePassGL::dispatch(uint32_t x, uint32_t y, uint32_t z)
{
  bind();
  glDispatchCompute(x, y, z);
  // As Vulkan's barrier after each dispatch: whatever comes next may read or
  // write what this one did.
  glMemoryBarrier(GL_ALL_BARRIER_BITS);
}

void ComputePassGL::dispatchIndirect(Buffer* counts, uint32_t offset)
{
  DispatchBounds& bounds = m_glContext->m_dispatchBounds;
  if (!bounds.prepare(*m_glContext))
    return;
  const GLuint scratch = static_cast<BufferGL*>(bounds.scratch.get())
                             ->m_glBuffer;
  glBindBuffer(GL_COPY_READ_BUFFER, static_cast<BufferGL*>(counts)->m_glBuffer);
  glBindBuffer(GL_COPY_WRITE_BUFFER, scratch);
  glCopyBufferSubData(
      GL_COPY_READ_BUFFER,
      GL_COPY_WRITE_BUFFER,
      offset,
      DispatchBounds::kAsked,
      3 * sizeof(uint32_t));
  glBindBuffer(GL_COPY_READ_BUFFER, 0);
  glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
  boundCounts(bounds);
  bind();
  glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, scratch);
  glDispatchComputeIndirect(DispatchBounds::kCounts);
  glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
  glMemoryBarrier(GL_ALL_BARRIER_BITS);
}

void ComputePassGL::end()
{
  for (uint16_t slot : m_glUniformSlots)
    glBindBufferBase(GL_UNIFORM_BUFFER, slot, 0);
  for (uint16_t slot : m_glStorageSlots)
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, slot, 0);
  for (uint16_t unit : m_glImageUnits)
    glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
  for (const GLUnit& bound : m_glTextureUnits)
  {
    glActiveTexture(GL_TEXTURE0 + bound.unit);
    glBindTexture(bound.target, 0);
    glBindSampler(bound.unit, 0);
  }
  glActiveTexture(GL_TEXTURE0);
  m_glUniformSlots.clear();
  m_glStorageSlots.clear();
  m_glImageUnits.clear();
  m_glTextureUnits.clear();
  m_glContext->m_glComputeOpen = false;
  m_glContext->glEndProfilePass(m_glProfileQuery);
}

#endif // ORE_BACKEND_GL && !RIVE_WEBGL

} // namespace rive::ore
