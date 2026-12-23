/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "ore_buffer_gl.hpp"
#include "rive/rive_types.hpp"

namespace rive::ore
{

#if defined(ORE_BACKEND_GL)

void BufferGL::update(const void* data, uint32_t size, uint32_t offset)
{
  assert(offset + size <= m_size);
  assert(m_glBuffer != 0);
  // As every other backend, where a copy cannot sit beside an open pass.
  if (gpuOwned() &&
      (m_glOreContext->glPassOpen() || m_glOreContext->hasOpenPasses()))
  {
    m_glOreContext->setLastError(
        "Buffer.update: a storage buffer cannot be updated while a pass is "
        "open");
    return;
  }

  if (m_usage == BufferUsage::index)
  {
    // WebGL forbids binding a buffer to GL_ELEMENT_ARRAY_BUFFER if it was
    // ever bound to a different target, so index buffers must use their
    // native target. GL_ELEMENT_ARRAY_BUFFER is VAO state, so we
    // save/restore the current binding to avoid clobbering the host
    // renderer's VAO.
    GLint prevEBO;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prevEBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_glBuffer);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, offset, size, data);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prevEBO);
  }
  else if (gpuOwned())
  {
    // On Adreno, glBufferSubData drops what a dispatch wrote to the rest of
    // the buffer.
    GLuint staging = 0;
    glGenBuffers(1, &staging);
    glBindBuffer(GL_COPY_READ_BUFFER, staging);
    glBufferData(GL_COPY_READ_BUFFER, size, data, GL_STREAM_DRAW);
    glBindBuffer(GL_COPY_WRITE_BUFFER, m_glBuffer);
    glCopyBufferSubData(
        GL_COPY_READ_BUFFER,
        GL_COPY_WRITE_BUFFER,
        0,
        offset,
        size);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    glDeleteBuffers(1, &staging);
  }
  else
  {
    // Non-index buffers use GL_COPY_WRITE_BUFFER to avoid disturbing
    // the host renderer's VAO element-buffer binding.
    glBindBuffer(GL_COPY_WRITE_BUFFER, m_glBuffer);
    glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, data);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
  }
}

BufferGL::~BufferGL()
{
  for (const GLArriving& copy : m_glArriving)
    glDeleteBuffers(1, &copy.pack);
  if (m_glBuffer != 0)
  {
    GLuint buf = m_glBuffer;
    glDeleteBuffers(1, &buf);
  }
}

#endif // ORE_BACKEND_GL

} // namespace rive::ore
