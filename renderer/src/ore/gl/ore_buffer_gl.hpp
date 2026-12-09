#pragma once
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/gl/gl_utils.hpp"
#include <vector>

namespace rive::ore
{
class ContextGL;
class RenderPassGL;

// How glReadPixels hands a format back, and what of that its texels keep.
struct GLReadForm
{
  unsigned int format = 0; // GLenum, zero for a format that is not read
  unsigned int type = 0;   // GLenum
  uint8_t readTexelBytes = 0;
  uint8_t readChannelBytes = 0;
  uint8_t channels = 0;
  uint8_t channelBytes = 0;
  bool halves = false;
  bool swapsRedAndBlue = false;
};

// Texels read into `pack`, on their way to a readback buffer.
struct GLArriving
{
  unsigned int pack = 0; // GLuint
  glutils::Fence fence;
  GLReadForm form;
  uint32_t offset = 0;
  uint32_t width = 0;
  uint32_t rows = 0;
  uint32_t images = 0;
  uint32_t stride = 0;
  uint64_t imageBytes = 0;
};

class BufferGL : public LITE_RTTI_OVERRIDE(Buffer, BufferGL)
{
public:
  BufferGL(uint32_t size, BufferUsage usage) : lite_rtti_override(size, usage)
  {}
  ~BufferGL() override;
  void update(const void* data, uint32_t size, uint32_t offset) override;

  friend class ContextGL;
  friend class RenderPassGL;
  unsigned int m_glBuffer = 0;
  unsigned int m_glTarget = 0;
  // A readback buffer is this memory and no GL buffer, as WebGL maps none.
  std::vector<uint8_t> m_glShadow;
  std::vector<GLArriving> m_glArriving;
  bool m_glLost = false;
  // The context that made a readback buffer. Weak.
  const ContextGL* m_glOreContext = nullptr;
};
} // namespace rive::ore
