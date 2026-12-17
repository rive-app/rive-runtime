/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_handle.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/ore/cmd/ore_make_recording.hpp"
#include "rive/renderer/cmd/id_allocator.hpp"
#include "rive/renderer/cmd/live_recorder_registry.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "rive/renderer.hpp"
#include <cassert>
#include <functional>
#include <unordered_map>
#include <vector>

// Client handle resource objects. A make* returns one immediately with no GPU
// object, carrying its handle, generation, and the descriptor facts validation
// needs. Replay creates the real object at the same handle; destruction
// records a destroy and returns the id for reuse with a bumped generation.
namespace rive::ore::cmd
{

// Pointer keyed handles for resources this recorder did not create: real
// backend objects a frame binds, deduped so repeated binds cost one ref.
// Deferred objects are never in here, they answer for themselves.
using PtrHandleMap = std::
    unordered_map<rive::gpu::GPUResource*, ResourceHandle>;

// Common mixin. The DeferredOreContext owns the stream and allocator and
// outlives every resource, so the back pointers stay valid.
class DeferredResource
{
public:
  DeferredResource(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator)
      : m_clientHandle(handle)
      , m_generation(generation)
      , m_stream(stream)
      , m_allocator(allocator)
  {}
  // Asking the live object is what makes a lookup immune to address
  // recycling: an address only names this handle for as long as this object
  // occupies it.
  ResourceHandle clientHandle() const { return m_clientHandle; }
  uint32_t generation() const { return m_generation; }

  // A handle resolves against the table this resource's stream feeds, so a
  // reader that writes a different stream must not use it.
  bool recordsInto(const OreCommandBuffer* stream) const
  {
    return m_stream != nullptr && m_stream == stream;
  }

protected:
  ~DeferredResource()
  {
    // Destructors run on any thread, possibly after the owning context
    // died, so stragglers no-op and live destroys queue for the drain.
    std::lock_guard<std::mutex> lock(rive::cmd::recorderRegistryMutex());
    if (m_stream != nullptr)
    {
      if (rive::cmd::liveRecorders().count(m_stream) == 0)
      {
        return; // the context died first, nothing to record into
      }
      m_stream->queueDestroy({m_clientHandle, m_generation, m_allocator});
      return;
    }
    if (m_allocator != nullptr &&
        rive::cmd::liveRecorders().count(m_allocator) == 0)
    {
      return;
    }
    if (m_allocator != nullptr)
    {
      m_allocator->release(m_clientHandle, m_generation);
    }
  }
  OreCommandBuffer* stream() const { return m_stream; }

private:
  ResourceHandle m_clientHandle;
  uint32_t m_generation;
  OreCommandBuffer* m_stream;
  rive::IdAllocator<ResourceHandle>* m_allocator;
};

class DeferredBuffer : public LITE_RTTI_OVERRIDE(Buffer, DeferredBuffer),
                       public DeferredResource
{
public:
  DeferredBuffer(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      Context* context,
      const BufferDesc& desc)
      : LITE_RTTI_OVERRIDE(Buffer, DeferredBuffer)(desc.size, desc.usage)
      , DeferredResource(handle, generation, stream, allocator)
      , m_context(context)
  {
    m_usages |= desc.extraUsage;
  }

  // Recorded, replayed on the real buffer before the passes.
  void update(const void* data, uint32_t size, uint32_t offset) override
  {
    if (stream() == nullptr)
    {
      return;
    }
    const bool storage = gpuOwned();
    if (storage && m_context->refusesStorageUpdate(this))
    {
      return;
    }
    const size_t begin = stream()->commandBytes().size();
    recordBufferUpdate(*stream(), clientHandle(), data, size, offset);
    if (storage)
    {
      m_context->hoistAheadOfOpenPass(*stream(), begin, clientHandle());
    }
    else
    {
      m_context->noteBufferUpdate(*stream(), clientHandle());
    }
  }

private:
  // The recorder, valid for as long as the stream is.
  Context* m_context;
};

// The remaining types carry the descriptor so record time validation works
// with no GPU object.

class DeferredTexture : public LITE_RTTI_OVERRIDE(Texture, DeferredTexture),
                        public DeferredResource
{
public:
  DeferredTexture(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      Context* context,
      const TextureDesc& desc)
      : LITE_RTTI_OVERRIDE(Texture, DeferredTexture)(desc)
      , DeferredResource(handle, generation, stream, allocator)
      , m_context(context)
  {}

  // Recorded ahead of a pass open here, so replay runs it in call order and
  // never inside a device's pass.
  void uploadImpl(const TextureDataDesc& data) override
  {
    if (stream() == nullptr)
    {
      return;
    }
    const size_t begin = stream()->commandBytes().size();
    recordTextureUpload(*stream(), clientHandle(), data, m_format);
    m_context->hoistAheadOfOpenPass(
        *stream(),
        begin,
        clientHandle(),
        kInvalidHandle);
  }

private:
  // The recorder, valid for as long as the stream is.
  Context* m_context;
};

class DeferredTextureView
    : public LITE_RTTI_OVERRIDE(TextureView, DeferredTextureView),
      public DeferredResource
{
public:
  DeferredTextureView(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      rcp<Texture> texture,
      const TextureViewDesc& desc)
      : LITE_RTTI_OVERRIDE(TextureView, DeferredTextureView)(
            std::move(texture),
            desc)
      , DeferredResource(handle, generation, stream, allocator)
  {}

  // Stands in for the host render target, wrapped anew each frame.
  bool hostTarget = false;
  // The numbered host output this stands in for, or negative, and whether
  // it is that output's depth.
  int32_t outputSlot = -1;
  bool outputDepth = false;
  // The canvas or foreign image this view wraps, so the scheduler sees what a
  // pass reads and writes.
  rcp<RenderImage> canvasImage;
};

class DeferredSampler : public LITE_RTTI_OVERRIDE(Sampler, DeferredSampler),
                        public DeferredResource
{
public:
  DeferredSampler(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator)
      : DeferredResource(handle, generation, stream, allocator)
  {}
};

class DeferredShaderModule
    : public LITE_RTTI_OVERRIDE(ShaderModule, DeferredShaderModule),
      public DeferredResource
{
public:
  DeferredShaderModule(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator)
      : DeferredResource(handle, generation, stream, allocator)
  {}
};

class DeferredBindGroupLayout
    : public LITE_RTTI_OVERRIDE(BindGroupLayout, DeferredBindGroupLayout),
      public DeferredResource
{
public:
  DeferredBindGroupLayout(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      const BindGroupLayoutDesc& desc)
      : DeferredResource(handle, generation, stream, allocator)
  {
    // Recording-side callers query groupIndex()/hasDynamicOffset() before
    // replay, so the layout keeps its descriptor like every backend.
    m_groupIndex = desc.groupIndex;
    m_entries.assign(desc.entries, desc.entries + desc.entryCount);
  }
};

class DeferredPipeline : public LITE_RTTI_OVERRIDE(Pipeline, DeferredPipeline),
                         public DeferredResource
{
public:
  DeferredPipeline(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      const PipelineDesc& desc)
      : LITE_RTTI_OVERRIDE(Pipeline, DeferredPipeline)(desc)
      , DeferredResource(handle, generation, stream, allocator)
  {}
};

class DeferredComputePipeline
    : public LITE_RTTI_OVERRIDE(ComputePipeline, DeferredComputePipeline),
      public DeferredResource
{
public:
  DeferredComputePipeline(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      const ComputePipelineDesc& desc)
      : LITE_RTTI_OVERRIDE(ComputePipeline, DeferredComputePipeline)(
            nullptr,
            desc)
      , DeferredResource(handle, generation, stream, allocator)
  {}
};

class DeferredBindGroup
    : public LITE_RTTI_OVERRIDE(BindGroup, DeferredBindGroup),
      public DeferredResource
{
public:
  DeferredBindGroup(
      ResourceHandle handle,
      uint32_t generation,
      OreCommandBuffer* stream,
      rive::IdAllocator<ResourceHandle>* allocator,
      const BindGroupDesc& desc)
      : DeferredResource(handle, generation, stream, allocator)
  {
    // setBindGroup validates dynamic offset counts at record time, so
    // mirror the backends' bookkeeping.
    m_layoutRef = ref_rcp(desc.layout);
    for (uint32_t i = 0; i < desc.uboCount; ++i)
    {
      if (m_layoutRef != nullptr &&
          m_layoutRef->hasDynamicOffset(desc.ubos[i].slot))
      {
        m_dynamicOffsetCount++;
      }
    }
    recordBindings(desc);
    // An open pass that binds the group holds these from an update. A group
    // made without a layout was never checked, so an entry can be empty.
    for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
    {
      if (Buffer* buffer = desc.storageBuffers[i].buffer)
      {
        m_retainedBuffers.push_back(ref_rcp(buffer));
      }
    }
    // And reads these, whose updates then run ahead with a nested pass.
    for (uint32_t i = 0; i < desc.uboCount; ++i)
    {
      if (Buffer* buffer = desc.ubos[i].buffer)
      {
        m_retainedBuffers.push_back(ref_rcp(buffer));
      }
    }
    for (uint32_t i = 0; i < desc.textureCount; ++i)
    {
      // And its textures from a copy.
      if (desc.textures[i].view != nullptr)
      {
        m_retainedViews.push_back(ref_rcp(desc.textures[i].view));
      }
      auto* view = lite_rtti_cast<DeferredTextureView*>(desc.textures[i].view);
      if (view != nullptr && view->canvasImage != nullptr)
      {
        canvasImages.push_back(view->canvasImage);
      }
    }
  }

  // Canvases a pass reads when it binds this group.
  std::vector<rcp<RenderImage>> canvasImages;
};

} // namespace rive::ore::cmd
