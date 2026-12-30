/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_compute_pass.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "ore_bind_group_gl.hpp"
#include "ore_pipeline_gl.hpp"

#include <vector>

namespace rive::ore
{

class ContextGL;

class ComputePipelineGL
    : public LITE_RTTI_OVERRIDE(ComputePipeline, ComputePipelineGL)
{
public:
  ComputePipelineGL(const ComputePipelineDesc& desc)
      : lite_rtti_override(nullptr, desc)
  {}
  ~ComputePipelineGL() override;

private:
  friend class ContextGL;
  friend class ComputePassGL;

  unsigned int m_glProgram = 0; // GLuint
  GLSamplerUnits m_units;
  std::vector<TextureSamplerPair> m_textureSamplerPairs;
};

class ComputePassGL : public ComputePass
{
public:
  explicit ComputePassGL(ContextGL* context);
  ~ComputePassGL() override;

protected:
  void applyPipeline(ComputePipeline* pipeline) override;
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override;
  void dispatchIndirect(Buffer* counts, uint32_t offset) override;
  void end() override;

private:
  friend class ContextGL;

  void bind();
  bool samplesOtherLevels(const BindGroupGL::GLTexBinding& texture) const;
  void bindUnit(
      uint16_t unit,
      const BindGroupGL::GLTexBinding& texture,
      SamplerGL* sampler);

  struct GLUnit
  {
    uint16_t unit;
    unsigned int target; // GLenum
    bool operator==(const GLUnit& o) const
    {
      return unit == o.unit && target == o.target;
    }
  };

  ContextGL* m_glContext;
  unsigned int m_glProfileQuery = 0;
  // What this pass bound, to unbind at its end.
  std::vector<uint16_t> m_glUniformSlots;
  std::vector<uint16_t> m_glStorageSlots;
  std::vector<uint16_t> m_glImageUnits;
  std::vector<GLUnit> m_glTextureUnits;
};

} // namespace rive::ore
