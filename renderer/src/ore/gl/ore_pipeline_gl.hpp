#pragma once
#include "rive/renderer/ore/ore_pipeline.hpp"
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace rive::ore
{
class ContextGL;
class RenderPassGL;
struct ParkedGLNames;

// GL numbers each kind once per program, so either stage's slot is the unit.
inline uint16_t glUnit(Pipeline::StageSlots slots)
{
  return slots.vs != BindingMap::kAbsent ? slots.vs : slots.fs;
}

// The units a linked program's shadow samplers read, and the twin units that
// keep a texture's other reads off them, since GL fails a draw or dispatch
// that reads a unit through two sampler types and a unit holds one sampler.
struct GLSamplerUnits
{
  // A texture shadow samplers read at `unit` and plain samplers at `twin`, or
  // one the fragment stage samples at `twin` through a sampler of its own.
  struct UnitTwin
  {
    uint16_t unit;
    uint16_t twin;
    bool fragment = false;
    bool operator==(const UnitTwin& o) const
    {
      return unit == o.unit && twin == o.twin && fragment == o.fragment;
    }
  };

  bool comparesAt(uint16_t unit) const
  {
    return std::find(shadows.begin(), shadows.end(), unit) != shadows.end();
  }

  // Moves the fragment stage's sampler uniforms to units of their own where
  // the vertex stage samples the same texture through another sampler.
  bool separateStages(
      unsigned int program,
      const Pipeline& pipeline,
      size_t fragmentPairsAt,
      const ShaderModule* fragment,
      std::string* error);

  // Moves `program`'s plain samplers off its shadow samplers' units, to units
  // past every texture `map` binds.
  bool separate(
      unsigned int program,
      const BindingMap& map,
      std::string* error);

  std::vector<UnitTwin> twins;
  std::vector<uint16_t> shadows;
};

class PipelineGL : public LITE_RTTI_OVERRIDE(Pipeline, PipelineGL)
{
public:
  PipelineGL(const PipelineDesc& desc)
      : lite_rtti_override(desc)
      , m_fragmentPairsAt(
            desc.vertexModule != nullptr
                ? desc.vertexModule->samplerPairs(desc.vertexEntryPoint).size()
                : 0)
  {}
  ~PipelineGL() override;

  bool comparesAt(uint16_t unit) const { return m_units.comparesAt(unit); }

private:
  friend class ContextGL;
  friend class RenderPassGL;

  // A uniform block's binding point and a sampler's unit are set after link,
  // so a program counts its own from 0, however many its file holds.
  void numberPerProgram()
  {
    m_bindingMap.renumber(ResourceKind::UniformBuffer);
    m_bindingMap.renumber(ResourceKind::SampledTexture);
    indexGroupSlots();
  }

  unsigned int m_glProgram = 0; // GLuint; 0 = unlinked
  GLSamplerUnits m_units;
  // Where the fragment stage's pairs start in m_textureSamplerPairs.
  size_t m_fragmentPairsAt;

  // A deferred link holds its modules: settling reads their fixup tables.
  BuildStatus m_status = BuildStatus::ready;
  std::shared_ptr<ParkedGLNames> m_parked;
  rcp<ShaderModule> m_linkingVS;
  rcp<ShaderModule> m_linkingFS;
  std::string m_linkError;
};
} // namespace rive::ore
