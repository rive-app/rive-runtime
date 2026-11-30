#pragma once
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/refcnt.hpp"

#import <Metal/Metal.h>

namespace rive::ore
{
class ContextMetal;

class RenderPassMetal : public RenderPass
{
public:
  void setPipeline(Pipeline* pipeline) override;
  void setVertexBuffer(uint32_t slot, Buffer* buffer, uint32_t offset = 0)
      override;
  void setIndexBuffer(Buffer* buffer, IndexFormat format, uint32_t offset = 0)
      override;
  void setBindGroup(
      uint32_t groupIndex,
      BindGroup* bg,
      const uint32_t* dynamicOffsets = nullptr,
      uint32_t dynamicOffsetCount = 0) override;
  void setViewport(
      float x,
      float y,
      float width,
      float height,
      float minDepth = 0.0f,
      float maxDepth = 1.0f) override;
  void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
      override;
  void setStencilReference(uint32_t ref) override;
  void setBlendColor(float r, float g, float b, float a) override;
  void draw(
      uint32_t vertexCount,
      uint32_t instanceCount = 1,
      uint32_t firstVertex = 0,
      uint32_t firstInstance = 0) override;
  void drawIndexed(
      uint32_t indexCount,
      uint32_t instanceCount = 1,
      uint32_t firstIndex = 0,
      int32_t baseVertex = 0,
      uint32_t firstInstance = 0) override;
  void finish() override;
  void validate() const override;

protected:
  void drawIndirectImpl(Buffer* args, uint32_t offset, bool indexed) override;

public:
  RenderPassMetal() = default;
  RenderPassMetal(Context* context) : RenderPass(context) {}
  ~RenderPassMetal() override;

private:
  friend class ContextMetal;

  // At the pipeline's slots, which differ from its layout's when the layout
  // came from another shader.
  void applyBindGroup(uint32_t groupIndex);

  // At the slot the pipeline placed it.
  void applyVertexBuffer(uint32_t slot);

  // The bound sizes the pipeline's shaders read, once a group or the pipeline
  // changed them.
  void applyBufferSizes();

  id<MTLRenderCommandEncoder> m_mtlEncoder = nil;
  id<MTLCommandBuffer> m_mtlCommandBuffer = nil;
  // The backing each vertex buffer had when it was set, as the index buffer's.
  struct VertexBufferBacking
  {
    id<MTLBuffer> buffer = nil;
    NSUInteger offset = 0;
  };
  VertexBufferBacking m_mtlVertexBuffers[kMaxVertexBufferSlots];
  id<MTLBuffer> m_mtlIndexBuffer = nil;
  MTLIndexType m_mtlIndexType = MTLIndexTypeUInt16;
  NSUInteger m_mtlIndexBufferOffset = 0;
  MTLPrimitiveType m_mtlPrimitiveType = MTLPrimitiveTypeTriangle;
  rcp<Pipeline> m_currentPipeline;
  bool m_sizesStale = false;
  std::vector<uint32_t> m_sizes;
};
} // namespace rive::ore
