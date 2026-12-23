#pragma once
#include "rive/renderer/ore/ore_shader_module.hpp"
#include <memory>

namespace rive::ore
{
class ContextGL;
struct ParkedGLNames;

class ShaderModuleGL : public LITE_RTTI_OVERRIDE(ShaderModule, ShaderModuleGL)
{
public:
  ShaderModuleGL() = default;
  ~ShaderModuleGL() override;

private:
  friend class ContextGL;
  friend class ComputePassGL;
  unsigned int m_glShader = 0;     // GLuint
  unsigned int m_glShaderType = 0; // GLenum
  bool m_glES310 = false;
  // Where a destroy parks the shader if its deferred compile is still running.
  std::shared_ptr<ParkedGLNames> m_parked;
};
} // namespace rive::ore
