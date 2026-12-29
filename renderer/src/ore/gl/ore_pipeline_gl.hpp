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

// The units a linked program's shadow samplers read, and the twin unit each
// moved the plain samplers of the same texture to, since GL fails a draw or
// dispatch that reads a unit through two sampler types.
struct GLShadowUnits
{
  // A texture shadow samplers read at `unit` and plain samplers at `twin`.
  struct UnitTwin
  {
    uint16_t unit;
    uint16_t twin;
    bool operator==(const UnitTwin& o) const
    {
      return unit == o.unit && twin == o.twin;
    }
  };

  uint16_t twinOf(uint16_t unit) const
  {
    for (const UnitTwin& t : twins)
    {
      if (t.unit == unit)
        return t.twin;
    }
    return BindingMap::kAbsent;
  }

  bool comparesAt(uint16_t unit) const
  {
    return std::find(shadows.begin(), shadows.end(), unit) != shadows.end();
  }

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
  PipelineGL(const PipelineDesc& desc) : lite_rtti_override(desc) {}
  ~PipelineGL() override;

  uint16_t twinOf(uint16_t unit) const { return m_units.twinOf(unit); }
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
  GLShadowUnits m_units;

  // A deferred link holds its modules: settling reads their fixup tables.
  BuildStatus m_status = BuildStatus::ready;
  std::shared_ptr<ParkedGLNames> m_parked;
  rcp<ShaderModule> m_linkingVS;
  rcp<ShaderModule> m_linkingFS;
  std::string m_linkError;
};
} // namespace rive::ore
