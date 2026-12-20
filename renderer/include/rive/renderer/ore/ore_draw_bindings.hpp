/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "rive/renderer/ore/ore_buffer_data.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_draw_bounds.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"

#include <cstdarg>
#include <cstdio>
#include <new>
#include <cstring>
#include <string>
#include <vector>

namespace rive::ore
{

// Same entries, native slots included, so groups of either bind alike.
inline bool bindGroupLayoutsMatch(
    const BindGroupLayout& a,
    const BindGroupLayout& b)
{
  if (&a == &b)
    return true;
  if (a.groupIndex() != b.groupIndex() ||
      a.entries().size() != b.entries().size())
    return false;
  for (const BindGroupLayoutEntry& e : a.entries())
  {
    const BindGroupLayoutEntry* other = b.findEntry(e.binding);
    if (other == nullptr || std::memcmp(&e, other, sizeof(e)) != 0)
      return false;
  }
  return true;
}

#ifdef WITH_RIVE_TOOLS
constexpr bool kAuthoring = true;
#else
constexpr bool kAuthoring = false;
#endif

// Whether a script's draws are held to their buffers here beyond their
// counts: where scripts are authored, so an error shows at edit time on any
// device, and wherever the device does not hold a draw to its buffers
// itself.
inline bool boundsScriptDraws(
    const Context& context,
    bool authoring = kAuthoring)
{
  return authoring ||
         !(context.featuresKnown() && context.features().boundsDraws);
}

// What a script's pass has bound, so each draw or dispatch can check it
// against the pipeline's layouts as WebGPU does, rather than misbind.
class DrawBindings
{
public:
  DrawBindings() = default;
  DrawBindings(const DrawBindings&) = delete;
  DrawBindings& operator=(const DrawBindings&) = delete;
  ~DrawBindings()
  {
    for (const rcp<IndexBounds>& indices : m_held)
      indices->release(this);
  }

  // Back to a new pass's, with the indices its draws held let go.
  void clear()
  {
    this->~DrawBindings();
    new (this) DrawBindings();
  }

  // The pass these are of, which outlives them. Once it has finished, the
  // indices its draws held are free again.
  void setPass(const Pass* pass) { m_pass = pass; }

  // What a render pass draws into, which it cannot also store to.
  void setAttachments(const RenderPassDesc& desc)
  {
    m_attached.clear();
    for (uint32_t i = 0; i < desc.colorCount; ++i)
    {
      attach(desc.colorAttachments[i].view);
      attach(desc.colorAttachments[i].resolveTarget);
    }
    attach(desc.depthStencil.view);
  }

  void setPipeline(Pipeline* pipeline) { m_pipeline = ref_rcp(pipeline); }
  void setPipeline(ComputePipeline* pipeline)
  {
    m_computePipeline = ref_rcp(pipeline);
  }

  void setBindGroup(uint32_t groupIndex, BindGroup* group)
  {
    if (groupIndex < kMaxBindGroups)
      m_groups[groupIndex] = ref_rcp(group);
  }

  void setVertexBuffer(uint32_t slot, Buffer* buffer, uint32_t offset)
  {
    if (slot < kMaxVertexBufferSlots)
      m_vertexSlots[slot] = {ref_rcp(buffer), offset};
  }

  // `indices` follows what the script writes to `buffer`.
  void setIndexBuffer(
      Buffer* buffer,
      IndexBounds* indices,
      IndexFormat format,
      uint32_t offset)
  {
    m_indexBuffer = ref_rcp(buffer);
    m_indices = ref_rcp(indices);
    m_indexFormat = format;
    m_indexOffset = offset;
    m_indexVersion = indices != nullptr ? indices->version() : 0;
    m_indexReplaced = false;
  }

  // True when a shader may have written the indices set and they could name
  // a vertex that is not held, which only the GPU can then keep them from.
  bool indicesUnknown() const
  {
    uint32_t slot = 0;
    return m_indexBuffer != nullptr && m_indexBuffer->gpuOwned() &&
           m_pipeline != nullptr &&
           leastHeld(VertexStepMode::vertex, &slot) != kUnbounded;
  }

  IndexRange indexRange() const
  {
    return {
        m_indexBuffer.get(),
        m_indexFormat,
        m_indexOffset / indexFormatSize(m_indexFormat),
        limit(indicesHeld())};
  }

  // Sets `clamped` on `pass` for one draw to read in place of those set.
  void replaceIndexBuffer(RenderPass& pass, Buffer* clamped)
  {
    pass.setIndexBuffer(clamped, m_indexFormat, 0);
    m_indexReplaced = true;
  }

  // False when the draw would read past a vertex buffer the pipeline's
  // layout reads, which a device is free to do anything with.
  bool boundsDraw(
      uint32_t vertexCount,
      uint32_t instanceCount,
      uint32_t firstVertex,
      uint32_t firstInstance,
      std::string* outError) const
  {
    if (m_pipeline == nullptr || vertexCount == 0 || instanceCount == 0)
      return true;
    return boundsStep(
               VertexStepMode::vertex,
               uint64_t(firstVertex) + vertexCount,
               outError) &&
           boundsStep(
               VertexStepMode::instance,
               uint64_t(firstInstance) + instanceCount,
               outError);
  }

  // As boundsDraw, for the indices read. With `reach`, a script must have
  // written them, and every index of the buffer must name a vertex that is
  // held and stays that way while the pass is open.
  bool boundsDrawIndexed(
      uint32_t indexCount,
      uint32_t instanceCount,
      uint32_t firstIndex,
      int32_t baseVertex,
      uint32_t firstInstance,
      bool reach,
      std::string* outError)
  {
    if (m_indexBuffer == nullptr)
      return refuse(outError, "no index buffer is set");
    if (m_pipeline == nullptr || indexCount == 0 || instanceCount == 0)
      return true;
    const uint64_t last = uint64_t(firstIndex) + indexCount;
    if (last > indicesHeld())
    {
      return refuse(
          outError,
          "the draw reads up to index %llu of an index buffer that holds %llu",
          static_cast<unsigned long long>(last),
          static_cast<unsigned long long>(indicesHeld()));
    }
    if (!boundsStep(
            VertexStepMode::instance,
            uint64_t(firstInstance) + instanceCount,
            outError))
    {
      return false;
    }
    if (!reach)
      return true;
    uint32_t slot = 0;
    const uint64_t vertices = leastHeld(VertexStepMode::vertex, &slot);
    // The GPU keeps a shader's indices to the vertices held, where the base
    // leaves an index one to name.
    if (m_indexBuffer->gpuOwned())
    {
      const int64_t lowest = std::max<int64_t>(0, -int64_t(baseVertex));
      const int64_t widest = m_indexFormat == IndexFormat::uint32 ? UINT32_MAX
                                                                  : UINT16_MAX;
      if (vertices == kUnbounded)
        return true;
      if (!boundsStep(VertexStepMode::vertex, 1, outError))
        return false;
      if (baseVertex < int64_t(vertices) && lowest <= widest)
        return true;
      return refuse(
          outError,
          "baseVertex=%d leaves no index a vertex to name: vertex buffer slot "
          "%u holds %llu",
          baseVertex,
          slot,
          static_cast<unsigned long long>(vertices));
    }
    if (m_indices == nullptr || !m_indices->bounded())
      return refuse(outError, "the index buffer's contents are not known");
    const uint64_t stride = indexFormatSize(m_indexFormat);
    if (!m_indices->written(
            m_indexOffset + firstIndex * stride,
            m_indexOffset + last * stride))
    {
      return refuse(outError, "the draw reads indices nothing has written");
    }
    if (vertices == kUnbounded)
      return true;
    const IndexBounds::Reach indices = m_indices->reach(m_indexFormat);
    if (int64_t(indices.lowest) + baseVertex < 0)
    {
      return refuse(
          outError,
          "baseVertex=%d takes index %u of the index buffer below the first "
          "vertex",
          baseVertex,
          indices.lowest);
    }
    if (uint64_t(int64_t(indices.highest) + baseVertex) >= vertices)
    {
      return refuse(
          outError,
          "the index buffer's indices reach vertex %lld of vertex buffer slot "
          "%u, which holds %llu",
          static_cast<long long>(int64_t(indices.highest) + baseVertex),
          slot,
          static_cast<unsigned long long>(vertices));
    }
    holdIndices(
        baseVertex < 0 ? limit(-int64_t(baseVertex)) : 0,
        limit(vertices - 1 - baseVertex));
    return true;
  }

  // What the buffers set hold, for a draw whose arguments a shader wrote.
  // The indices then stay within what was told while the pass is open.
  DrawLimits indirectLimits(bool indexed)
  {
    DrawLimits limits;
    if (m_pipeline == nullptr)
      return limits;
    uint32_t slot = 0;
    limits.indexed = indexed ? 1 : 0;
    limits.instances = limit(leastHeld(VertexStepMode::instance, &slot));
    const uint64_t vertices = leastHeld(VertexStepMode::vertex, &slot);
    if (!indexed)
    {
      limits.held = limit(vertices);
      return limits;
    }
    uint64_t held = m_indexBuffer != nullptr ? indicesHeld() : 0;
    const bool known = m_indices != nullptr && m_indices->bounded();
    // Only the indices a script wrote in one run from the offset are known.
    if (known)
    {
      held = std::min(
          held,
          (m_indices->writtenTo(m_indexOffset) - m_indexOffset) /
              indexFormatSize(m_indexFormat));
    }
    limits.held = limit(held);
    limits.vertices = limit(vertices);
    if (vertices == kUnbounded)
      return limits;
    // Indices unknown reach anywhere.
    limits.highest = UINT32_MAX;
    if (known && held != 0)
    {
      const IndexBounds::Reach indices = m_indices->reach(m_indexFormat);
      limits.lowest = indices.lowest;
      limits.highest = indices.highest;
      holdIndices(indices.lowest, indices.highest);
    }
    return limits;
  }

  // Sets the index buffer on `pass` again when it was written since, so the
  // draw reads the bytes its indices were bounded by on every backend.
  void refreshIndexBuffer(RenderPass& pass)
  {
    const bool written = m_indices != nullptr &&
                         m_indexVersion != m_indices->version();
    if (!written && !m_indexReplaced)
      return;
    if (written)
      m_indexVersion = m_indices->version();
    m_indexReplaced = false;
    pass.setIndexBuffer(m_indexBuffer.get(), m_indexFormat, m_indexOffset);
  }

  // Call as a render pass sets `group`. False when the pass would bind one
  // storage buffer read_write and read only, or store to a texture it also
  // reads or draws into, which WebGPU refuses pass wide.
  bool joinRenderPass(BindGroup* group, std::string* outError)
  {
    if (group->storageUses().empty() && group->textureUses().empty())
      return true;
    bool joined = false;
    for (const rcp<BindGroup>& set : m_passGroups)
      joined = joined || set.get() == group;
    for (const BindGroup::TextureUse& use : group->textureUses())
    {
      const char* problem = textureClash(*group, use, false);
      for (const rcp<BindGroup>& set : m_passGroups)
      {
        if (problem == nullptr && set.get() != group)
          problem = textureClash(*set, use, false);
      }
      for (const BindGroup::TextureUse& attached : m_attached)
      {
        if (use.stored && use.overlaps(attached))
          problem = "a render pass cannot store to a texture it draws into";
      }
      if (problem != nullptr)
        return fail(outError, group->groupIndex(), use.slot, problem);
    }
    for (const BindGroup::StorageUse& use : group->storageUses())
    {
      if (use.writable && drawsFrom(use.buffer))
      {
        return fail(
            outError,
            group->groupIndex(),
            use.slot,
            "a render pass cannot bind read_write a buffer it draws "
            "arguments, vertices or indices from");
      }
      bool mixed = bindsWithOtherAccess(*group, use);
      for (const rcp<BindGroup>& set : m_passGroups)
        mixed = mixed || bindsWithOtherAccess(*set, use);
      if (mixed)
      {
        return fail(
            outError,
            group->groupIndex(),
            use.slot,
            "a render pass cannot bind one storage buffer both read_write "
            "and read only");
      }
    }
    if (!joined)
      m_passGroups.push_back(ref_rcp(group));
    return true;
  }

  // Call as a render pass draws with arguments read from `buffer`. False
  // when the pass also binds it read_write, as for any other read of it.
  bool joinIndirect(Buffer* buffer, std::string* outError)
  {
    return joinRead(
        buffer,
        "a render pass cannot draw with arguments from a buffer it binds "
        "read_write",
        outError);
  }

  // Call as a render pass sets `buffer` for its vertices. False when it is a
  // storage buffer the pass also binds read_write.
  bool joinVertexBuffer(Buffer* buffer, std::string* outError)
  {
    return !buffer->hasUsage(BufferUsage::storage) ||
           joinRead(
               buffer,
               "a render pass cannot take vertices from a buffer it binds "
               "read_write",
               outError);
  }

  // As joinVertexBuffer, for its indices.
  bool joinIndexBuffer(Buffer* buffer, std::string* outError)
  {
    return !buffer->hasUsage(BufferUsage::storage) ||
           joinRead(
               buffer,
               "a render pass cannot take indices from a buffer it binds "
               "read_write",
               outError);
  }

  // Call as a compute pass dispatches by counts read from `buffer`. False
  // when the dispatch also binds it read_write, which WebGPU refuses.
  bool mayDispatchFrom(const Buffer* buffer, std::string* outError) const
  {
    if (m_computePipeline == nullptr)
      return true;
    const rcp<BindGroupLayout>* layouts = m_computePipeline->m_layouts;
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      if (!groupInUse(layouts, g))
        continue;
      for (const BindGroup::StorageUse& use : m_groups[g]->storageUses())
      {
        if (use.buffer == buffer && use.writable)
        {
          return fail(
              outError,
              g,
              use.slot,
              "a dispatch cannot read its counts from a buffer it binds "
              "read_write");
        }
      }
    }
    return true;
  }

  bool validate(std::string* outError) const
  {
    // A pass is of one kind, so it sets one of the two.
    const rcp<BindGroupLayout>* layouts = m_pipeline != nullptr
                                              ? m_pipeline->m_layouts
                                          : m_computePipeline != nullptr
                                              ? m_computePipeline->m_layouts
                                              : nullptr;
    if (layouts == nullptr)
      return true;
    // A compute pipeline's layouts are its entry point's own.
    const bool entryUseKnown = m_pipeline == nullptr ||
                               m_pipeline->m_entryUseKnown;
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      const BindGroupLayout* layout = layouts[g].get();
      if (!hasEntries(layouts[g]))
        continue;
      const BindGroup* group = m_groups[g].get();
      // An older bake's layouts cover whole files, so an unset group
      // may be one its entry points never read.
      if (group == nullptr && !entryUseKnown)
        continue;
      const char* problem =
          group == nullptr ? "the pipeline binds this group but none "
                             "is set"
          : group->layout() == nullptr ||
                  !bindGroupLayoutsMatch(*group->layout(), *layout)
              ? "the bind group's layout does not match the pipeline's; "
                "build it from this pipeline's getBindGroupLayout, or "
                "share layouts explicitly"
              : nullptr;
      if (problem != nullptr)
      {
        if (outError != nullptr)
        {
          char message[224];
          snprintf(message, sizeof(message), "@group(%u): %s", g, problem);
          *outError = message;
        }
        return false;
      }
    }
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      if (!groupInUse(layouts, g))
        continue;
      for (const BindGroup::StorageUse& use : m_groups[g]->storageUses())
      {
        const char* problem = use.writable ? writeClash(layouts, use) : nullptr;
        if (problem != nullptr)
          return fail(outError, g, use.slot, problem);
      }
      for (const BindGroup::TextureUse& use : m_groups[g]->textureUses())
      {
        for (uint32_t other = 0; use.stored && other < kMaxBindGroups; ++other)
        {
          const char* problem = groupInUse(layouts, other)
                                    ? textureClash(*m_groups[other], use, true)
                                    : nullptr;
          if (problem != nullptr)
            return fail(outError, g, use.slot, problem);
        }
      }
    }
    return true;
  }

private:
  static constexpr uint64_t kUnbounded = UINT64_MAX;

  static uint32_t limit(uint64_t count)
  {
    return static_cast<uint32_t>(
        std::min<uint64_t>(count, DrawLimits::kUnbounded));
  }

  // A draw this pass recorded reads the indices at replay, after any write
  // a pass begun inside it moves ahead, so they stay in range.
  void holdIndices(uint32_t lowest, uint32_t highest)
  {
    m_indices->hold(this, m_pass, m_indexFormat, lowest, highest);
    for (const rcp<IndexBounds>& held : m_held)
    {
      if (held == m_indices)
        return;
    }
    m_held.push_back(m_indices);
  }

  static bool refuse(std::string* outError, const char* format, ...)
  {
    if (outError != nullptr)
    {
      char message[224];
      va_list args;
      va_start(args, format);
      vsnprintf(message, sizeof(message), format, args);
      va_end(args);
      *outError = message;
    }
    return false;
  }

  uint64_t indicesHeld() const
  {
    const uint32_t size = m_indexBuffer->size();
    return size > m_indexOffset
               ? (size - m_indexOffset) / indexFormatSize(m_indexFormat)
               : 0;
  }

  // Vertices, or instances, of `layout` the buffer set at `slot` holds.
  uint64_t held(uint32_t slot, const VertexBufferLayout& layout) const
  {
    uint64_t read = 0;
    for (uint32_t i = 0; i < layout.attributeCount; ++i)
    {
      const VertexAttribute& attribute = layout.attributes[i];
      read = std::max(
          read,
          uint64_t(attribute.offset) + vertexFormatSize(attribute.format));
    }
    if (read == 0)
      return kUnbounded;
    const VertexSlot& set = m_vertexSlots[slot];
    const uint32_t size = set.buffer != nullptr ? set.buffer->size() : 0;
    const uint64_t bytes = size > set.offset ? size - set.offset : 0;
    if (read > bytes)
      return 0;
    if (layout.stride != 0)
      return 1 + (bytes - read) / layout.stride;
    // Backends differ on a stride of 0: one vertex for all, each attribute
    // packed tight as GL has it, or the attributes' span as the stride. The
    // fewest any of those holds bounds the draw.
    uint64_t fewest = 1 + (bytes - read) / ((read + 3) & ~uint64_t(3));
    for (uint32_t i = 0; i < layout.attributeCount; ++i)
    {
      const VertexAttribute& attribute = layout.attributes[i];
      const uint64_t size = vertexFormatSize(attribute.format);
      fewest = std::min(fewest, (bytes - attribute.offset) / size);
    }
    return fewest;
  }

  // The fewest any slot stepped by `mode` holds, and that slot.
  uint64_t leastHeld(VertexStepMode mode, uint32_t* outSlot) const
  {
    const PipelineDesc& desc = m_pipeline->desc();
    uint64_t least = kUnbounded;
    const uint32_t count = std::min(
        desc.vertexBufferCount,
        kMaxVertexBufferSlots);
    for (uint32_t slot = 0; slot < count; ++slot)
    {
      const VertexBufferLayout& layout = desc.vertexBuffers[slot];
      if (layout.stepMode != mode)
        continue;
      const uint64_t holds = held(slot, layout);
      if (holds < least)
      {
        least = holds;
        *outSlot = slot;
      }
    }
    return least;
  }

  bool boundsStep(VertexStepMode mode, uint64_t read, std::string* outError)
      const
  {
    uint32_t slot = 0;
    const uint64_t holds = leastHeld(mode, &slot);
    if (read <= holds)
      return true;
    if (m_vertexSlots[slot].buffer == nullptr)
    {
      return refuse(
          outError,
          "the pipeline reads vertex buffer slot %u and none is set",
          slot);
    }
    return refuse(
        outError,
        "the draw reads %llu %s of vertex buffer slot %u, which holds %llu",
        static_cast<unsigned long long>(read),
        mode == VertexStepMode::vertex ? "vertices" : "instances",
        slot,
        static_cast<unsigned long long>(holds));
  }

  static bool fail(
      std::string* outError,
      uint32_t group,
      uint32_t binding,
      const char* problem)
  {
    if (outError != nullptr)
    {
      char message[224];
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): %s",
          group,
          binding,
          problem);
      *outError = message;
    }
    return false;
  }

  bool joinRead(Buffer* buffer, const char* refusal, std::string* outError)
  {
    for (const rcp<BindGroup>& set : m_passGroups)
    {
      for (const BindGroup::StorageUse& use : set->storageUses())
      {
        if (use.buffer == buffer && use.writable)
        {
          if (outError != nullptr)
            *outError = refusal;
          return false;
        }
      }
    }
    if (!drawsFrom(buffer))
      m_passDrawn.push_back(ref_rcp(buffer));
    return true;
  }

  bool drawsFrom(const Buffer* buffer) const
  {
    for (const rcp<Buffer>& drawn : m_passDrawn)
    {
      if (drawn.get() == buffer)
        return true;
    }
    return false;
  }

  static bool bindsWithOtherAccess(
      const BindGroup& group,
      const BindGroup::StorageUse& use)
  {
    for (const BindGroup::StorageUse& other : group.storageUses())
    {
      if (other.buffer == use.buffer && other.writable != use.writable)
        return true;
    }
    return false;
  }

  // Null, or why `use` cannot share a render pass, or a dispatch, with what
  // `group` binds. WebGPU reads no texture the pass stores to, and stores to
  // one through a single binding of a draw or dispatch, so two groups set in
  // turn may store to the same one.
  static const char* textureClash(
      const BindGroup& group,
      const BindGroup::TextureUse& use,
      bool sameDraw)
  {
    for (const BindGroup::TextureUse& other : group.textureUses())
    {
      if (&other == &use || !use.overlaps(other))
        continue;
      if (use.stored != other.stored)
      {
        return "a texture is stored to and also read in one render pass or "
               "dispatch";
      }
      if (use.stored && sameDraw)
      {
        return "a texture is stored to through two bindings of one draw or "
               "dispatch";
      }
    }
    return nullptr;
  }

  // Only a texture made for storing to can clash with a store.
  void attach(const TextureView* view)
  {
    const Texture* texture = view != nullptr ? view->texture() : nullptr;
    if (texture == nullptr || !texture->isStorageBinding())
      return;
    m_attached.push_back(
        {0,
         texture,
         view->baseMipLevel(),
         view->mipCount(),
         view->baseLayer(),
         view->layerCount(),
         false});
  }

  bool groupInUse(const rcp<BindGroupLayout>* layouts, uint32_t g) const
  {
    return hasEntries(layouts[g]) && m_groups[g] != nullptr;
  }

  // Null, or why a draw or dispatch that writes through `written` is refused.
  // Direct3D 11 keeps only one writable view of a buffer bound.
  const char* writeClash(
      const rcp<BindGroupLayout>* layouts,
      const BindGroup::StorageUse& written) const
  {
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      if (!groupInUse(layouts, g))
        continue;
      for (const BindGroup::StorageUse& other : m_groups[g]->storageUses())
      {
        if (&other == &written || other.buffer != written.buffer)
          continue;
        return other.writable
                   ? "a storage buffer is bound read_write twice in one draw "
                     "or dispatch"
                   : "a storage buffer bound read_write is also bound read "
                     "only in the same draw or dispatch";
      }
    }
    return nullptr;
  }

  const Pass* m_pass = nullptr;
  rcp<Pipeline> m_pipeline;
  rcp<ComputePipeline> m_computePipeline;
  rcp<BindGroup> m_groups[kMaxBindGroups];
  struct VertexSlot
  {
    rcp<Buffer> buffer;
    uint32_t offset = 0;
  };
  VertexSlot m_vertexSlots[kMaxVertexBufferSlots];
  rcp<Buffer> m_indexBuffer;
  rcp<IndexBounds> m_indices;
  IndexFormat m_indexFormat = IndexFormat::uint16;
  uint32_t m_indexOffset = 0;
  uint64_t m_indexVersion = 0;
  // A draw set its clamped indices on the pass, which the next takes back.
  bool m_indexReplaced = false;
  // Every buffer whose indices this pass's draws hold.
  std::vector<rcp<IndexBounds>> m_held;
  // Every group with a storage buffer, or a texture made for storing to,
  // that the render pass has set.
  std::vector<rcp<BindGroup>> m_passGroups;
  // The buffers a shader can write that its draws read arguments, vertices
  // or indices from.
  std::vector<rcp<Buffer>> m_passDrawn;
  // What the render pass draws into of textures made for storing to.
  std::vector<BindGroup::TextureUse> m_attached;
};

// Makes a script's buffer, and what follows an index buffer's writes. Where
// its draws are `bounded` here that bounds them, and draw arguments no shader
// can write keep their bytes. Nothing may change the desc's data meanwhile.
// Null, with `context`'s last error set, when it cannot be made.
inline rcp<Buffer> makeScriptBuffer(
    Context& context,
    const BufferDesc& desc,
    bool bounded,
    rcp<IndexBounds>* outIndices,
    rcp<BufferData>* outArguments)
{
  const uint16_t usages = bufferUsages(desc);
  if (usages == bufferUsageBit(BufferUsage::index))
  {
    rcp<Buffer> buffer = context.makeBuffer(desc);
    if (buffer == nullptr)
      return nullptr;
    *outIndices = make_rcp<IndexBounds>(desc.size, bounded);
    if (desc.data != nullptr)
      (*outIndices)->write(desc.data, desc.size, 0);
    return buffer;
  }
  if (!bounded || usages != bufferUsageBit(BufferUsage::indirect))
    return context.makeBuffer(desc);
  rcp<BufferData> kept = BufferData::make(desc.size);
  if (kept == nullptr)
  {
    context.setLastError(
        "GPUBuffer.new: an indirect buffer no shader writes holds at most %u "
        "bytes",
        BufferData::kMaxSize);
    return nullptr;
  }
  if (desc.data != nullptr)
    kept->write(desc.data, desc.size, 0);
  BufferDesc made = desc;
  made.data = kept->bytes();
  rcp<Buffer> buffer = context.makeBuffer(made);
  if (buffer != nullptr)
    *outArguments = std::move(kept);
  return buffer;
}

} // namespace rive::ore
