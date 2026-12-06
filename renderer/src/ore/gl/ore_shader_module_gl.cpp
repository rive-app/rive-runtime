/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "ore_shader_module_gl.hpp"

namespace rive::ore
{

#if defined(ORE_BACKEND_GL)

ShaderModuleGL::~ShaderModuleGL()
{
  if (m_glShader == 0)
    return;
  GLint done = GL_TRUE;
  if (m_parked != nullptr && m_parked->contextAlive)
    glGetShaderiv(m_glShader, GL_COMPLETION_STATUS_KHR, &done);
  if (done)
    glDeleteShader(m_glShader);
  else
    m_parked->shaders.push_back(m_glShader);
}

#endif // ORE_BACKEND_GL

} // namespace rive::ore
