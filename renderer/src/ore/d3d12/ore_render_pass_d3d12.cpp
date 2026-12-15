/*
 * Copyright 2025 Rive
 */

#include "ore_render_pass_d3d12.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_context_d3d12.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/rive_types.hpp"
#include "ore_d3d12_bind_group_apply.hpp"
#include "../ore_hlsl_draw_base.hpp"

#include <d3d12.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include "ore_buffer_d3d12.hpp"

namespace rive::ore
{

// ============================================================================
// RenderPass — lifecycle
// ============================================================================

RenderPassD3D12::~RenderPassD3D12()
{
  if (!m_finished && m_d3dCmdList != nullptr)
    finish();
}

RenderPassD3D12::RenderPassD3D12(RenderPassD3D12&& other) noexcept
#if defined(ORE_BACKEND_D3D12)
    : m_d3dCmdList(other.m_d3dCmdList)
    , m_d3dDevice(other.m_d3dDevice)
    , m_d3dContext(other.m_d3dContext)
    , m_d3dCurrentPipeline(std::move(other.m_d3dCurrentPipeline))
    , m_d3dHeapGeneration(other.m_d3dHeapGeneration)
    , m_d3dFrameSerial(other.m_d3dFrameSerial)
    , m_d3dIndexFormat(other.m_d3dIndexFormat)
    , m_d3dIndexOffset(other.m_d3dIndexOffset)
    , m_d3dStencilRef(other.m_d3dStencilRef)
    , m_d3dColorCount(other.m_d3dColorCount)
    , m_d3dDepthRange(other.m_d3dDepthRange)
#endif
{
#if defined(ORE_BACKEND_D3D12)
  for (int i = 0; i < 8; ++i)
  {
    m_d3dPendingUBOs[i] = other.m_d3dPendingUBOs[i];
    m_d3dPendingSrvHandles[i] = other.m_d3dPendingSrvHandles[i];
    m_d3dPendingSamplerHandles[i] = other.m_d3dPendingSamplerHandles[i];
  }
  m_unappliedGroups = other.m_unappliedGroups;
  for (int i = 0; i < 4; ++i)
  {
    std::copy_n(other.m_groupOffsets[i], kMaxDynamicOffsets, m_groupOffsets[i]);
    m_groupOffsetCounts[i] = other.m_groupOffsetCounts[i];
    m_d3dBlendFactor[i] = other.m_d3dBlendFactor[i];
    m_d3dColorResources[i] = other.m_d3dColorResources[i];
    m_d3dColorTextures[i] = other.m_d3dColorTextures[i];
    m_d3dColorRanges[i] = other.m_d3dColorRanges[i];
    m_d3dColorFinalStates[i] = other.m_d3dColorFinalStates[i];
    m_d3dResolves[i] = other.m_d3dResolves[i];
  }
  m_d3dDepthTexture = other.m_d3dDepthTexture;
  m_d3dResolveCount = other.m_d3dResolveCount;
  other.m_d3dCmdList = nullptr;
  other.m_d3dDevice = nullptr;
  other.m_d3dContext = nullptr;
  other.m_d3dDepthTexture = nullptr;
  other.m_d3dColorCount = 0;
  other.m_d3dResolveCount = 0;
#endif
}

RenderPassD3D12& RenderPassD3D12::operator=(RenderPassD3D12&& other) noexcept
{
  if (this != &other)
  {
    if (!m_finished && m_d3dCmdList != nullptr)
      finish();
#if defined(ORE_BACKEND_D3D12)
    m_d3dCmdList = other.m_d3dCmdList;
    m_d3dDevice = other.m_d3dDevice;
    m_d3dContext = other.m_d3dContext;
    m_d3dCurrentPipeline = std::move(other.m_d3dCurrentPipeline);
    m_unappliedGroups = other.m_unappliedGroups;
    m_d3dHeapGeneration = other.m_d3dHeapGeneration;
    m_d3dFrameSerial = other.m_d3dFrameSerial;
    m_d3dIndexFormat = other.m_d3dIndexFormat;
    m_d3dIndexOffset = other.m_d3dIndexOffset;
    m_d3dStencilRef = other.m_d3dStencilRef;
    m_d3dColorCount = other.m_d3dColorCount;
    m_d3dDepthRange = other.m_d3dDepthRange;
    for (int i = 0; i < 8; ++i)
    {
      m_d3dPendingUBOs[i] = other.m_d3dPendingUBOs[i];
      m_d3dPendingSrvHandles[i] = other.m_d3dPendingSrvHandles[i];
      m_d3dPendingSamplerHandles[i] = other.m_d3dPendingSamplerHandles[i];
    }
    for (int i = 0; i < 4; ++i)
    {
      std::copy_n(
          other.m_groupOffsets[i],
          kMaxDynamicOffsets,
          m_groupOffsets[i]);
      m_groupOffsetCounts[i] = other.m_groupOffsetCounts[i];
      m_d3dBlendFactor[i] = other.m_d3dBlendFactor[i];
      m_d3dColorResources[i] = other.m_d3dColorResources[i];
      m_d3dColorTextures[i] = other.m_d3dColorTextures[i];
      m_d3dColorRanges[i] = other.m_d3dColorRanges[i];
      m_d3dColorFinalStates[i] = other.m_d3dColorFinalStates[i];
      m_d3dResolves[i] = other.m_d3dResolves[i];
    }
    m_d3dDepthTexture = other.m_d3dDepthTexture;
    m_d3dResolveCount = other.m_d3dResolveCount;
    other.m_d3dCmdList = nullptr;
    other.m_d3dDevice = nullptr;
    other.m_d3dContext = nullptr;
    other.m_d3dDepthTexture = nullptr;
    other.m_d3dColorCount = 0;
    other.m_d3dResolveCount = 0;
#endif
  }
  return *this;
}

void RenderPassD3D12::validate() const
{
  assert(!m_finished && "RenderPass already finished");
#if defined(ORE_BACKEND_D3D12)
  assert(m_d3dCmdList != nullptr);
#endif
}

// ============================================================================
// setPipeline
// ============================================================================

void RenderPassD3D12::setPipeline(Pipeline* inPipeline)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  auto pipeline = lite_rtti_cast<PipelineD3D12*>(inPipeline);
  if (pipeline == nullptr || !checkPipelineCompat(pipeline))
  {
    // lastError says why. Binds and draws are skipped until a pipeline
    // fits, rather than running against the previous one or none.
    m_d3dCurrentPipeline = nullptr;
    return;
  }
  m_d3dCurrentPipeline = ref_rcp(pipeline);

  m_d3dCmdList->SetPipelineState(pipeline->m_d3dPSO.Get());
  m_d3dCmdList->IASetPrimitiveTopology(pipeline->m_d3dTopology);
  // Strides come from this pipeline, so bound buffers rebind at the draw.
  m_dirtyVertexSlots = kAllVertexSlotsDirty;
  // Each pipeline owns its own root sig (RFC v5 §3.2.2). Rebind on
  // change; D3D12 resets all root-parameter state when the sig
  // changes.
  ID3D12RootSignature* rootSig = pipeline->m_d3dRootSigOwned.Get();
  if (rootSig != m_d3dCurrentRootSig)
  {
    m_d3dCmdList->SetGraphicsRootSignature(rootSig);
    m_d3dCurrentRootSig = rootSig;
    // Bound groups outlive the pipeline as in WebGPU, so the next draw
    // applies the ones the caller didn't bind again.
    unapplyBoundGroups();
  }
  // Stencil / blend colour — re-apply with new pipeline state.
  m_d3dCmdList->OMSetStencilRef(m_d3dStencilRef);
  m_d3dCmdList->OMSetBlendFactor(m_d3dBlendFactor);
#else
  (void)pipeline;
#endif
}

// ============================================================================
// setVertexBuffer
// ============================================================================

void RenderPassD3D12::setVertexBuffer(
    uint32_t slot,
    Buffer* inBuffer,
    uint32_t offset)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  setVertexBufferSlot(slot, inBuffer, offset);
#else
  (void)slot;
  (void)inBuffer;
  (void)offset;
#endif
}

void RenderPassD3D12::applyVertexBuffer(uint32_t slot)
{
#if defined(ORE_BACKEND_D3D12)
  const auto& slotState = m_vertexBufferSlots[slot];
  if (slotState.buffer == nullptr ||
      slot >= m_d3dCurrentPipeline->desc().vertexBufferCount)
    return;
  auto buffer = lite_rtti_cast<BufferD3D12*>(slotState.buffer.get());
  assert(buffer->m_d3dBuffer != nullptr);

  buffer->markBound();
  if (buffer->gpuOwned())
  {
    m_d3dContext->d3d12UseStorage(
        buffer,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
  }
  D3D12_VERTEX_BUFFER_VIEW vbv = {};
  vbv.BufferLocation = buffer->currentGpuVA() + slotState.offset;
  vbv.SizeInBytes = buffer->m_size - slotState.offset;
  vbv.StrideInBytes = m_d3dCurrentPipeline->m_d3dVertexStrides[slot];
  m_d3dCmdList->IASetVertexBuffers(slot, 1, &vbv);
#else
  (void)slot;
#endif
}

// ============================================================================
// setIndexBuffer
// ============================================================================

void RenderPassD3D12::setIndexBuffer(
    Buffer* inBuffer,
    IndexFormat format,
    uint32_t offset)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  auto buffer = lite_rtti_cast<BufferD3D12*>(inBuffer);
  assert(buffer->m_d3dBuffer != nullptr);

  m_d3dIndexFormat = (format == IndexFormat::uint32) ? DXGI_FORMAT_R32_UINT
                                                     : DXGI_FORMAT_R16_UINT;
  m_d3dIndexOffset = offset;

  buffer->markBound();
  if (buffer->gpuOwned())
    m_d3dContext->d3d12UseStorage(buffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
  D3D12_INDEX_BUFFER_VIEW ibv = {};
  ibv.BufferLocation = buffer->currentGpuVA() + offset;
  ibv.SizeInBytes = buffer->m_size - offset;
  ibv.Format = m_d3dIndexFormat;
  m_d3dCmdList->IASetIndexBuffer(&ibv);
#else
  (void)buffer;
  (void)format;
  (void)offset;
#endif
}

void RenderPassD3D12::setBindGroup(
    uint32_t groupIndex,
    BindGroup* inBg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  auto bg = lite_rtti_cast<BindGroupD3D12*>(inBg);
  assert(bg != nullptr);
  // The draw applies it, once, against the root signature bound by then.
  storeBindGroup(groupIndex, bg, dynamicOffsets, dynamicOffsetCount);
#else
  (void)groupIndex;
  (void)bg;
  (void)dynamicOffsets;
  (void)dynamicOffsetCount;
#endif
}

// ============================================================================
// setViewport / setScissorRect
// ============================================================================

void RenderPassD3D12::setViewport(
    float x,
    float y,
    float width,
    float height,
    float minDepth,
    float maxDepth)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  D3D12_VIEWPORT vp = {x, y, width, height, minDepth, maxDepth};
  m_d3dCmdList->RSSetViewports(1, &vp);

  // Reset scissor to full viewport.
  D3D12_RECT scissor =
      {(LONG)x, (LONG)y, (LONG)(x + width), (LONG)(y + height)};
  m_d3dCmdList->RSSetScissorRects(1, &scissor);
#else
  (void)x;
  (void)y;
  (void)width;
  (void)height;
  (void)minDepth;
  (void)maxDepth;
#endif
}

void RenderPassD3D12::setScissorRect(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  D3D12_RECT rect = {(LONG)x, (LONG)y, (LONG)(x + width), (LONG)(y + height)};
  m_d3dCmdList->RSSetScissorRects(1, &rect);
#else
  (void)x;
  (void)y;
  (void)width;
  (void)height;
#endif
}

// ============================================================================
// setStencilReference / setBlendColor
// ============================================================================

void RenderPassD3D12::setStencilReference(uint32_t ref)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  m_d3dStencilRef = ref;
  m_d3dCmdList->OMSetStencilRef(ref);
#else
  (void)ref;
#endif
}

void RenderPassD3D12::setBlendColor(float r, float g, float b, float a)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  m_d3dBlendFactor[0] = r;
  m_d3dBlendFactor[1] = g;
  m_d3dBlendFactor[2] = b;
  m_d3dBlendFactor[3] = a;
  m_d3dCmdList->OMSetBlendFactor(m_d3dBlendFactor);
#else
  (void)r;
  (void)g;
  (void)b;
  (void)a;
#endif
}

// ============================================================================
// draw / drawIndexed
// ============================================================================

bool RenderPassD3D12::d3d12FlushBindGroups()
{
#if defined(ORE_BACKEND_D3D12)
  // A pass that outlived its frame has no list left to draw on, even where
  // the host hands the next frame the same one.
  if (m_d3dCurrentPipeline == nullptr || m_d3dCmdList == nullptr ||
      m_d3dContext->m_d3dCmdList != m_d3dCmdList ||
      m_d3dContext->m_d3dFrameSerial != m_d3dFrameSerial)
  {
    return false;
  }
  rebindAfterBufferMoves();
  const uint8_t groups = m_d3dCurrentPipeline->d3d12GroupMask();
  // Again if a heap filled meanwhile, since that dropped the tables set
  // before it.
  uint32_t generation;
  do
  {
    generation = m_d3dContext->m_d3dGpuHeapGeneration;
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      if (m_unappliedGroups & groups & groupBit(g))
      {
        d3d12ApplyBindGroup(g);
      }
    }
  } while (generation != m_d3dContext->m_d3dGpuHeapGeneration);
  // Groups never bound don't hold a draw back, since older bakes' layouts
  // name groups their entry points never read.
  return (m_unappliedGroups & groups) == 0;
#else
  return false;
#endif
}

void RenderPassD3D12::draw(
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  if (!d3d12FlushBindGroups())
  {
    return;
  }
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  d3d12SetDrawBase(static_cast<int32_t>(firstVertex), firstInstance);
  m_d3dCmdList
      ->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
#else
  (void)vertexCount;
  (void)instanceCount;
  (void)firstVertex;
  (void)firstInstance;
#endif
}

void RenderPassD3D12::d3d12SetDrawBase(
    int32_t firstVertex,
    uint32_t firstInstance)
{
#if defined(ORE_BACKEND_D3D12)
  const int8_t param = m_d3dCurrentPipeline->m_d3dDrawBaseParam;
  if (param < 0)
  {
    return;
  }
  const int32_t base[kD3D12DrawBaseWords] = {
      firstVertex,
      static_cast<int32_t>(firstInstance)};
  m_d3dCmdList->SetGraphicsRoot32BitConstants(
      static_cast<UINT>(param),
      kD3D12DrawBaseWords,
      base,
      kHlslDrawBaseFirstWord);
#else
  (void)firstVertex;
  (void)firstInstance;
#endif
}

void RenderPassD3D12::drawIndirectImpl(
    Buffer* args,
    uint32_t offset,
    bool indexed)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  if (!d3d12FlushBindGroups())
  {
    return;
  }
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  ID3D12CommandSignature* signature = m_d3dContext->d3d12DrawSignature(
      *m_d3dCurrentPipeline,
      indexed);
  if (signature == nullptr)
  {
    return;
  }
  auto* buffer = lite_rtti_cast<BufferD3D12*>(args);
  if (m_d3dCurrentPipeline->m_d3dDrawBaseParam >= 0)
  {
    // The signature reads the first vertex and instance ahead of the
    // arguments, which end with them.
    BufferD3D12* scratch = m_d3dContext->d3d12DrawBaseScratch();
    if (scratch == nullptr)
    {
      return;
    }
    const uint32_t size = d3d12DrawArgumentsSize(indexed);
    const uint32_t base = kD3D12DrawBaseWords * sizeof(uint32_t);
    m_d3dContext->d3d12UseStorage(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
    m_d3dContext->d3d12UseStorage(scratch, D3D12_RESOURCE_STATE_COPY_DEST);
    m_d3dCmdList->CopyBufferRegion(
        scratch->m_d3dBuffer.Get(),
        0,
        buffer->m_d3dBuffer.Get(),
        offset + size - base,
        base);
    m_d3dCmdList->CopyBufferRegion(
        scratch->m_d3dBuffer.Get(),
        base,
        buffer->m_d3dBuffer.Get(),
        offset,
        size);
    buffer = scratch;
    offset = 0;
  }
  m_d3dContext->d3d12UseStorage(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
  m_d3dCmdList->ExecuteIndirect(
      signature,
      1,
      buffer->m_d3dBuffer.Get(),
      offset,
      nullptr,
      0);
#else
  (void)args;
  (void)offset;
  (void)indexed;
#endif
}

void RenderPassD3D12::drawIndexed(
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t baseVertex,
    uint32_t firstInstance)
{
#if defined(ORE_BACKEND_D3D12)
  validate();
  if (!d3d12FlushBindGroups())
  {
    return;
  }
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  d3d12SetDrawBase(baseVertex, firstInstance);
  m_d3dCmdList->DrawIndexedInstanced(
      indexCount,
      instanceCount,
      firstIndex,
      baseVertex,
      firstInstance);
#else
  (void)indexCount;
  (void)instanceCount;
  (void)firstIndex;
  (void)baseVertex;
  (void)firstInstance;
#endif
}

// ============================================================================
// finish
// ============================================================================

void RenderPassD3D12::finish()
{
  if (m_finished)
    return;
  m_finished = true;
  releaseBoundResources();

#if defined(ORE_BACKEND_D3D12)
  // Once a later frame began, the list may be that frame's, and the pass open
  // on it is not this one's to close.
  if (m_d3dCmdList == nullptr ||
      m_d3dContext->m_d3dFrameSerial != m_d3dFrameSerial)
  {
    return;
  }

  // MSAA resolve, if any. Pattern per resolve pair:
  //   msaa: RENDER_TARGET → RESOLVE_SOURCE
  //   dst:  prior-state   → RESOLVE_DEST
  //   ResolveSubresource
  //   msaa: RESOLVE_SOURCE → final colour state (handled by loop below)
  //   dst:  RESOLVE_DEST   → dst's final state (handled here, since it
  //                          isn't a colour attachment of this pass)
  // A single barrier batch is issued for each phase so the driver can
  // schedule efficiently.
  if (m_d3dResolveCount > 0)
  {
    // Phase 1: transition MSAA srcs to RESOLVE_SOURCE and resolve dsts
    // to RESOLVE_DEST.
    D3D12_RESOURCE_BARRIER pre[8] = {};
    uint32_t preCount = 0;
    for (uint32_t i = 0; i < m_d3dResolveCount; ++i)
    {
      const auto& r = m_d3dResolves[i];
      pre[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[preCount].Transition.pResource = r.msaa;
      pre[preCount].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
      pre[preCount].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
      pre[preCount].Transition.Subresource = r.msaaSubresource;
      ++preCount;

      pre[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[preCount].Transition.pResource = r.resolve;
      pre[preCount].Transition.StateBefore = r.resolvePriorState;
      pre[preCount].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_DEST;
      pre[preCount].Transition.Subresource = r.resolveSubresource;
      ++preCount;
    }
    m_d3dCmdList->ResourceBarrier(preCount, pre);

    // Phase 2: execute resolves.
    for (uint32_t i = 0; i < m_d3dResolveCount; ++i)
    {
      const auto& r = m_d3dResolves[i];
      m_d3dCmdList->ResolveSubresource(
          r.resolve,
          r.resolveSubresource,
          r.msaa,
          r.msaaSubresource,
          r.format);
    }

    // Phase 3: transition resolve dsts back. MSAA srcs still need a
    // RESOLVE_SOURCE → final-state transition, which we fold into the
    // colour-final-state loop below by adjusting StateBefore.
    D3D12_RESOURCE_BARRIER post[4] = {};
    uint32_t postCount = 0;
    for (uint32_t i = 0; i < m_d3dResolveCount; ++i)
    {
      const auto& r = m_d3dResolves[i];
      post[postCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      post[postCount].Transition.pResource = r.resolve;
      post[postCount]
          .Transition.StateBefore = D3D12_RESOURCE_STATE_RESOLVE_DEST;
      post[postCount].Transition.StateAfter = r.resolveFinalState;
      post[postCount].Transition.Subresource = r.resolveSubresource;
      ++postCount;
      // Keep the resolve target's tracked state in sync with the
      // actual resource state so its next use (begin of a future pass,
      // or an upload, etc.) sees the right StateBefore.
      if (r.resolveTex != nullptr)
        r.resolveTex->m_d3dCurrentState = r.resolveFinalState;
    }
    if (postCount > 0)
      m_d3dCmdList->ResourceBarrier(postCount, post);
  }

  // Transition colour attachments back to their post-pass state.
  // A resolved MSAA src's base layer is in RESOLVE_SOURCE; the rest are in
  // RENDER_TARGET. Keep Texture::m_d3dCurrentState synced so the next
  // use of the texture sees the right StateBefore.
  for (uint32_t i = 0; i < m_d3dColorCount; ++i)
  {
    if (!m_d3dColorResources[i])
      continue;

    TextureD3D12* tex = m_d3dColorTextures[i];
    D3D12AttachedRange range = m_d3dColorRanges[i];
    const uint32_t baseSubresource = tex->d3dSubresource(
        range.mip,
        range.baseLayer);
    for (uint32_t r = 0; r < m_d3dResolveCount; ++r)
    {
      if (m_d3dResolves[r].msaa == m_d3dColorResources[i] &&
          m_d3dResolves[r].msaaSubresource == baseSubresource)
      {
        tex->d3dTransition(
            m_d3dCmdList,
            {range.mip, range.baseLayer, 1},
            D3D12_RESOURCE_STATE_RESOLVE_SOURCE,
            m_d3dColorFinalStates[i]);
        ++range.baseLayer;
        --range.layerCount;
        break;
      }
    }

    tex->d3dTransition(
        m_d3dCmdList,
        range,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        m_d3dColorFinalStates[i]);
    tex->m_d3dCurrentState = m_d3dColorFinalStates[i];
  }

  if (m_d3dDepthTexture != nullptr)
  {
    m_d3dDepthTexture->d3dTransition(
        m_d3dCmdList,
        m_d3dDepthRange,
        D3D12_RESOURCE_STATE_DEPTH_WRITE,
        m_d3dDepthTexture->m_d3dCurrentState);
  }

  m_d3dContext->d3d12ClosePass(m_d3dFrameSerial);
  m_d3dCmdList = nullptr;
  m_d3dDevice = nullptr;
  m_d3dContext = nullptr;
#endif
}
} // namespace rive::ore
