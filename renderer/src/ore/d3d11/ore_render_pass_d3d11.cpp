/*
 * Copyright 2025 Rive
 */

#include "ore_render_pass_d3d11.hpp"
#include "ore_bind_group_d3d11.hpp"
#include "ore_buffer_d3d11.hpp"
#include "ore_texture_d3d11.hpp"
#include "ore_sampler_d3d11.hpp"
#include "ore_pipeline_d3d11.hpp"
#include "ore_shader_module_d3d11.hpp"
#include "../ore_hlsl_draw_base.hpp"
#include "rive/renderer/ore/ore_context_d3d11.hpp" // for RenderPassD3D11 inline bodies
#include "rive/rive_types.hpp"

#include <algorithm>
#include <d3d11.h>

namespace rive::ore
{

// ============================================================================
// D3D11 static helpers — used by both the standalone D3D11-only RenderPassD3D11
// methods below and by the combined D3D11+D3D12 dispatch file
// (ore_render_pass_d3d11_d3d12.cpp) which #includes this file.
// ============================================================================

#if defined(ORE_BACKEND_D3D11)

[[maybe_unused]] static D3D11_PRIMITIVE_TOPOLOGY oreTopologyToD3D(
    PrimitiveTopology topo)
{
  switch (topo)
  {
    case PrimitiveTopology::pointList:
      return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    case PrimitiveTopology::lineList:
      return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case PrimitiveTopology::lineStrip:
      return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case PrimitiveTopology::triangleList:
      return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case PrimitiveTopology::triangleStrip:
      return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
  }
  RIVE_UNREACHABLE();
}

[[maybe_unused]] static DXGI_FORMAT oreIndexFormatToDXGI(IndexFormat format)
{
  switch (format)
  {
    case IndexFormat::uint16:
      return DXGI_FORMAT_R16_UINT;
    case IndexFormat::uint32:
      return DXGI_FORMAT_R32_UINT;
    case IndexFormat::none:
      break;
  }
  RIVE_UNREACHABLE();
}

#endif // ORE_BACKEND_D3D11

// ============================================================================
// RenderPassD3D11 — D3D11-only method definitions
// ============================================================================

#if defined(ORE_BACKEND_D3D11)

RenderPassD3D11::~RenderPassD3D11()
{
  if (!m_finished && m_d3d11Context != nullptr)
  {
    finish();
  }
}

RenderPassD3D11::RenderPassD3D11(RenderPassD3D11&& other) noexcept
    : m_d3d11Context(other.m_d3d11Context)
    , m_currentPipeline(std::move(other.m_currentPipeline))
    , m_d3d11Topology(other.m_d3d11Topology)
    , m_d3d11IndexFormat(other.m_d3d11IndexFormat)
    , m_d3d11IndexOffset(other.m_d3d11IndexOffset)
    , m_d3d11StencilRef(other.m_d3d11StencilRef)
    , m_d3d11ResolveCount(other.m_d3d11ResolveCount)
    , m_d3d11SliceStoreCount(other.m_d3d11SliceStoreCount)
    , m_d3d11FrameSerial(other.m_d3d11FrameSerial)
{
  m_d3d11BlendFactor[0] = other.m_d3d11BlendFactor[0];
  m_d3d11BlendFactor[1] = other.m_d3d11BlendFactor[1];
  m_d3d11BlendFactor[2] = other.m_d3d11BlendFactor[2];
  m_d3d11BlendFactor[3] = other.m_d3d11BlendFactor[3];
  for (uint32_t i = 0; i < m_d3d11ResolveCount; ++i)
    m_d3d11Resolves[i] = other.m_d3d11Resolves[i];
  for (uint32_t i = 0; i < m_d3d11SliceStoreCount; ++i)
    m_d3d11SliceStores[i] = std::move(other.m_d3d11SliceStores[i]);
  other.m_d3d11Context = nullptr;
}

RenderPassD3D11& RenderPassD3D11::operator=(RenderPassD3D11&& other) noexcept
{
  if (this != &other)
  {
    if (!m_finished && m_d3d11Context != nullptr)
    {
      finish();
    }
    m_d3d11Context = other.m_d3d11Context;
    m_currentPipeline = std::move(other.m_currentPipeline);
    m_d3d11Topology = other.m_d3d11Topology;
    m_d3d11IndexFormat = other.m_d3d11IndexFormat;
    m_d3d11IndexOffset = other.m_d3d11IndexOffset;
    m_d3d11StencilRef = other.m_d3d11StencilRef;
    m_d3d11BlendFactor[0] = other.m_d3d11BlendFactor[0];
    m_d3d11BlendFactor[1] = other.m_d3d11BlendFactor[1];
    m_d3d11BlendFactor[2] = other.m_d3d11BlendFactor[2];
    m_d3d11BlendFactor[3] = other.m_d3d11BlendFactor[3];
    m_d3d11ResolveCount = other.m_d3d11ResolveCount;
    for (uint32_t i = 0; i < m_d3d11ResolveCount; ++i)
      m_d3d11Resolves[i] = other.m_d3d11Resolves[i];
    m_d3d11SliceStoreCount = other.m_d3d11SliceStoreCount;
    for (uint32_t i = 0; i < m_d3d11SliceStoreCount; ++i)
      m_d3d11SliceStores[i] = std::move(other.m_d3d11SliceStores[i]);
    m_d3d11FrameSerial = other.m_d3d11FrameSerial;
    other.m_d3d11Context = nullptr;
  }
  return *this;
}

void RenderPassD3D11::validate() const
{
  assert(!m_finished && "RenderPassD3D11 already finished");
  assert(m_d3d11Context != nullptr);
}

void RenderPassD3D11::setPipeline(Pipeline* inPipeline)
{
  validate();
  auto* pipeline = static_cast<PipelineD3D11*>(inPipeline);
  // A recompile or play stop can destroy the pipeline under a straddling
  // deferred frame; drop the bind so draw skips instead of dereferencing.
  if (pipeline == nullptr)
  {
    m_currentPipeline = nullptr;
    return;
  }
  if (!checkPipelineCompat(pipeline))
    return;
  m_unappliedGroups |= movedGroups(m_currentPipeline.get(), pipeline);
  // What the last pipeline wrote, this one may bind elsewhere or not at all.
  m_d3d11UAVsDirty = true;
  m_currentPipeline = ref_rcp(pipeline);

  const auto& desc = pipeline->desc();

  m_d3d11Context->VSSetShader(pipeline->m_d3dVS, nullptr, 0);
  m_d3d11Context->PSSetShader(pipeline->m_d3dPS, nullptr, 0);
  m_d3d11Context->IASetInputLayout(pipeline->m_d3dInputLayout.Get());
  // Strides come from this pipeline, so bound buffers rebind at the draw.
  m_dirtyVertexSlots = kAllVertexSlotsDirty;

  m_d3d11Topology = oreTopologyToD3D(desc.topology);
  m_d3d11Context->IASetPrimitiveTopology(m_d3d11Topology);

  m_d3d11Context->RSSetState(pipeline->m_d3dRasterizer.Get());
  m_d3d11Context->OMSetDepthStencilState(
      pipeline->m_d3dDepthStencil.Get(),
      m_d3d11StencilRef);
  m_d3d11Context->OMSetBlendState(
      pipeline->m_d3dBlend.Get(),
      m_d3d11BlendFactor,
      0xFFFFFFFF);
}

void RenderPassD3D11::setVertexBuffer(
    uint32_t slot,
    Buffer* inBuffer,
    uint32_t offset)
{
  validate();
  // A null buffer was destroyed under a straddling deferred frame; the
  // empty slot makes the draw skip it.
  setVertexBufferSlot(slot, inBuffer, offset);
}

void RenderPassD3D11::applyVertexBuffer(uint32_t slot)
{
  const auto& slotState = m_vertexBufferSlots[slot];
  if (slotState.buffer == nullptr ||
      slot >= m_currentPipeline->desc().vertexBufferCount)
    return;
  auto buffer = static_cast<BufferD3D11*>(slotState.buffer.get());
  UINT stride = m_currentPipeline->desc().vertexBuffers[slot].stride;
  ID3D11Buffer* buf = buffer->m_d3d11Buffer.Get();
  UINT off = slotState.offset;
  m_d3d11Context->IASetVertexBuffers(slot, 1, &buf, &stride, &off);
  if (buffer->gpuOwned())
    m_d3d11StorageVertices.push_back(slot);
}

void RenderPassD3D11::setIndexBuffer(
    Buffer* inBuffer,
    IndexFormat format,
    uint32_t offset)
{
  validate();
  auto buffer = static_cast<BufferD3D11*>(inBuffer);
  if (buffer == nullptr) // destroyed under a straddling deferred frame
    return;
  m_d3d11IndexFormat = oreIndexFormatToDXGI(format);
  m_d3d11IndexOffset = offset;
  m_d3d11Context->IASetIndexBuffer(
      buffer->m_d3d11Buffer.Get(),
      m_d3d11IndexFormat,
      offset);
  m_d3d11StorageIndices = buffer->gpuOwned();
}

void RenderPassD3D11::setBindGroup(
    uint32_t groupIndex,
    BindGroup* inBg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount)
{
  validate();
  if (inBg == nullptr) // destroyed under a straddling deferred frame
    return;
  storeBindGroup(groupIndex, inBg, dynamicOffsets, dynamicOffsetCount);
}

void RenderPassD3D11::applyBindGroup(uint32_t groupIndex)
{
  auto* bg = static_cast<BindGroupD3D11*>(m_boundGroups[groupIndex].get());
  const Pipeline* pipeline = m_currentPipeline.get();
  const uint32_t* dynamicOffsets = m_groupOffsets[groupIndex];
  const uint32_t dynamicOffsetCount = m_groupOffsetCounts[groupIndex];

  // m_d3d11UBOs is sorted by WGSL `@binding` ascending at makeBindGroup
  // time, so `dynamicOffsets[i]` here pairs with the i-th dynamic UBO
  // in BindGroupLayout-entry order — matching WebGPU semantics
  // independently of the caller's `desc.ubos[]` order.
  uint32_t dynIdx = 0;

  // Bind UBOs per-stage. If an offset (static or dynamic) is non-zero,
  // route through VSSetConstantBuffers1 / PSSetConstantBuffers1 whose
  // firstConstant / numConstants take units of 16 bytes (one shader
  // constant). D3D11 additionally requires firstConstant to be a
  // multiple of 16 constants (256 bytes) — WebGPU's
  // minUniformBufferOffsetAlignment default matches this, so a
  // spec-compliant caller's offsets are already aligned.
  //
  // Per-stage emit: VS and PS register namespaces are independent on
  // D3D11. Skip the stage whose slot is `kAbsent` so we don't clobber
  // another resource's register.
  ID3D11DeviceContext1* ctx1 = m_context ? static_cast<ContextD3D11*>(m_context)
                                               ->m_d3d11Context1.Get()
                                         : nullptr;
  for (const auto& ubo : bg->m_d3d11UBOs)
  {
    ID3D11Buffer* buf = ubo.buffer;
    uint32_t offsetBytes = ubo.offset;
    if (ubo.hasDynamicOffset && dynIdx < dynamicOffsetCount)
    {
      offsetBytes += dynamicOffsets[dynIdx];
      ++dynIdx;
    }
    const Pipeline::StageSlots slots = pipeline->slots(
        groupIndex,
        ubo.binding,
        SlotSpace::buffer);
    if (slots.vs == BindingMap::kAbsent && slots.fs == BindingMap::kAbsent)
      continue;
    // ubo.size was resolved to a concrete byte count at
    // makeBindGroup time (see d3d11MakeBindGroup). `0` can only
    // occur for an impossibly 0-sized buffer — fall back to
    // whole-buffer bind in that case.
    //
    // D3D11.1 spec: `NumConstants` must be a multiple of 16
    // constants (= 256 bytes). NVIDIA's driver enforces this
    // strictly — passing `1` (= 16 bytes, our default for a
    // single vec4 UBO) silently drops the offset and falls back
    // to binding from the buffer's start, producing wrong
    // colors on `ore_binding_dynamic_ubo` (CI regen flagged a
    // red-instead-of-yellow render on `nvidia_quadrop4000/d3datomic`).
    // Round up to the spec-required multiple of 16, with a
    // minimum of 16 (the smallest legal value). The shader
    // still only reads `ubo.size` bytes; binding more is
    // harmless for the shader and required for the API.
    if (offsetBytes != 0 && ctx1 == nullptr)
    {
      // Without D3D11.1 a constant buffer always binds from its start,
      // which would draw with another slot's data.
      if (m_context != nullptr)
        m_context->setLastError("a uniform buffer offset needs "
                                "Direct3D 11.1, which this device "
                                "lacks");
      continue;
    }
    const bool
        useOffsetPath = (offsetBytes != 0 && ctx1 != nullptr && ubo.size != 0);
    const D3D11ConstantRange range = d3d11ConstantRange(offsetBytes, ubo.size);
    const UINT firstConstant = range.first;
    const UINT numConstants = range.count;
    if (slots.vs != BindingMap::kAbsent)
    {
      if (useOffsetPath)
        ctx1->VSSetConstantBuffers1(
            slots.vs,
            1,
            &buf,
            &firstConstant,
            &numConstants);
      else
        m_d3d11Context->VSSetConstantBuffers(slots.vs, 1, &buf);
    }
    if (slots.fs != BindingMap::kAbsent)
    {
      if (useOffsetPath)
        ctx1->PSSetConstantBuffers1(
            slots.fs,
            1,
            &buf,
            &firstConstant,
            &numConstants);
      else
        m_d3d11Context->PSSetConstantBuffers(slots.fs, 1, &buf);
    }
  }

  // SRVs and samplers, per-stage. Skipping kAbsent stages (rather than
  // binding to both unconditionally) means a VS-only or PS-only
  // resource can share a register number with a different resource in
  // the other stage, matching D3D11's per-stage register file.
  for (const auto& tex : bg->m_d3d11Textures)
  {
    const Pipeline::StageSlots slots = pipeline->slots(
        groupIndex,
        tex.binding,
        SlotSpace::texture);
    if (slots.vs != BindingMap::kAbsent)
    {
      m_d3d11Context->VSSetShaderResources(slots.vs, 1, &tex.srv);
      m_d3d11StorageVS.push_back(slots.vs);
    }
    if (slots.fs != BindingMap::kAbsent)
    {
      m_d3d11Context->PSSetShaderResources(slots.fs, 1, &tex.srv);
      m_d3d11StoragePS.push_back(slots.fs);
    }
  }

  for (const auto& samp : bg->m_d3d11Samplers)
  {
    const Pipeline::StageSlots slots = pipeline->slots(
        groupIndex,
        samp.binding,
        SlotSpace::sampler);
    if (slots.vs != BindingMap::kAbsent)
      m_d3d11Context->VSSetSamplers(slots.vs, 1, &samp.sampler);
    if (slots.fs != BindingMap::kAbsent)
      m_d3d11Context->PSSetSamplers(slots.fs, 1, &samp.sampler);
  }

  for (const auto& storage : bg->m_d3d11Storage)
  {
    const Pipeline::StageSlots slots = pipeline->slots(
        groupIndex,
        storage.binding,
        storage.texture ? SlotSpace::texture : SlotSpace::buffer);
    if (storage.uav != nullptr)
    {
      // Only a fragment shader writes one. The draw sets them all at once.
      m_d3d11UAVsDirty = true;
      continue;
    }
    ID3D11ShaderResourceView* srv = storage.srv.Get();
    if (slots.vs != BindingMap::kAbsent)
    {
      m_d3d11Context->VSSetShaderResources(slots.vs, 1, &srv);
      m_d3d11StorageVS.push_back(slots.vs);
    }
    if (slots.fs != BindingMap::kAbsent)
    {
      m_d3d11Context->PSSetShaderResources(slots.fs, 1, &srv);
      m_d3d11StoragePS.push_back(slots.fs);
    }
  }
}

void RenderPassD3D11::applyUAVs()
{
  if (!m_d3d11UAVsDirty)
    return;
  m_d3d11UAVsDirty = false;
  // Rebuilt from the groups this pipeline reads, so a view an earlier
  // pipeline bound cannot stay set beside another view of its buffer.
  ID3D11UnorderedAccessView* uavs[D3D11_1_UAV_SLOT_COUNT] = {};
  uint32_t first = D3D11_1_UAV_SLOT_COUNT;
  uint32_t end = 0;
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    auto* group = static_cast<BindGroupD3D11*>(m_boundGroups[g].get());
    if (group == nullptr)
      continue;
    for (const auto& storage : group->m_d3d11Storage)
    {
      const uint32_t slot = m_currentPipeline
                                ->slots(
                                    g,
                                    storage.binding,
                                    storage.texture ? SlotSpace::texture
                                                    : SlotSpace::buffer)
                                .fs;
      if (storage.uav == nullptr || slot >= D3D11_1_UAV_SLOT_COUNT)
        continue;
      uavs[slot] = storage.uav.Get();
      first = std::min(first, slot);
      end = std::max(end, slot + 1);
    }
  }
  if (end == 0)
  {
    clearUAVs();
    return;
  }
  m_d3d11FirstUAV = first;
  m_d3d11UAVCount = end - first;
  // One call takes the whole set, and unbinds every slot outside its range.
  m_d3d11Context->OMSetRenderTargetsAndUnorderedAccessViews(
      D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,
      nullptr,
      nullptr,
      first,
      end - first,
      &uavs[first],
      nullptr);
}

void RenderPassD3D11::clearUAVs()
{
  if (m_d3d11UAVCount == 0)
    return;
  m_d3d11Context->OMSetRenderTargetsAndUnorderedAccessViews(
      D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,
      nullptr,
      nullptr,
      m_d3d11FirstUAV,
      m_d3d11UAVCount,
      kD3D11NoUAVs,
      nullptr);
  m_d3d11UAVCount = 0;
}

void RenderPassD3D11::unbindStorage()
{
  // Left bound, a storage buffer could not be written by a later dispatch,
  // nor one this pass wrote read by a later draw.
  ID3D11ShaderResourceView* noSRV = nullptr;
  for (uint32_t slot : m_d3d11StorageVS)
    m_d3d11Context->VSSetShaderResources(slot, 1, &noSRV);
  for (uint32_t slot : m_d3d11StoragePS)
    m_d3d11Context->PSSetShaderResources(slot, 1, &noSRV);
  m_d3d11StorageVS.clear();
  m_d3d11StoragePS.clear();
  clearUAVs();
  ID3D11Buffer* noBuffer = nullptr;
  const UINT zero = 0;
  for (uint32_t slot : m_d3d11StorageVertices)
    m_d3d11Context->IASetVertexBuffers(slot, 1, &noBuffer, &zero, &zero);
  m_d3d11StorageVertices.clear();
  if (m_d3d11StorageIndices)
    m_d3d11Context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
  m_d3d11StorageIndices = false;
}

void RenderPassD3D11::setViewport(
    float x,
    float y,
    float width,
    float height,
    float minDepth,
    float maxDepth)
{
  validate();
  D3D11_VIEWPORT vp{};
  vp.TopLeftX = x;
  vp.TopLeftY = y;
  vp.Width = width;
  vp.Height = height;
  vp.MinDepth = minDepth;
  vp.MaxDepth = maxDepth;
  m_d3d11Context->RSSetViewports(1, &vp);
  // The rasterizer state always has ScissorEnable=TRUE. Reset the scissor
  // rect to cover the full viewport so draws are not silently clipped when
  // the caller has not issued an explicit setScissorRect. D3D11 initialises
  // scissor rects to {0,0,0,0} which discards every pixel.
  D3D11_RECT scissor{};
  scissor.left = static_cast<LONG>(x);
  scissor.top = static_cast<LONG>(y);
  scissor.right = static_cast<LONG>(x + width);
  scissor.bottom = static_cast<LONG>(y + height);
  m_d3d11Context->RSSetScissorRects(1, &scissor);
}

void RenderPassD3D11::setScissorRect(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
  validate();
  D3D11_RECT rect{};
  rect.left = static_cast<LONG>(x);
  rect.top = static_cast<LONG>(y);
  rect.right = static_cast<LONG>(x + width);
  rect.bottom = static_cast<LONG>(y + height);
  m_d3d11Context->RSSetScissorRects(1, &rect);
}

void RenderPassD3D11::setStencilReference(uint32_t ref)
{
  validate();
  m_d3d11StencilRef = ref;
  if (m_currentPipeline)
  {
    m_d3d11Context->OMSetDepthStencilState(
        m_currentPipeline->m_d3dDepthStencil.Get(),
        ref);
  }
}

void RenderPassD3D11::setBlendColor(float r, float g, float b, float a)
{
  validate();
  m_d3d11BlendFactor[0] = r;
  m_d3d11BlendFactor[1] = g;
  m_d3d11BlendFactor[2] = b;
  m_d3d11BlendFactor[3] = a;
  if (m_currentPipeline)
  {
    m_d3d11Context->OMSetBlendState(
        m_currentPipeline->m_d3dBlend.Get(),
        m_d3d11BlendFactor,
        0xFFFFFFFF);
  }
}

void RenderPassD3D11::draw(
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
  validate();
  if (m_currentPipeline == nullptr) // dropped under a straddling frame
    return;
  flushBindGroups([this](uint32_t g) { applyBindGroup(g); });
  applyUAVs();
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  if (m_currentPipeline->m_readsDrawBase)
  {
    static_cast<ContextD3D11*>(m_context)->d3d11SetDrawBase(
        static_cast<int32_t>(firstVertex),
        firstInstance);
  }
  if (instanceCount > 1 || firstInstance != 0)
  {
    m_d3d11Context
        ->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
  }
  else
  {
    m_d3d11Context->Draw(vertexCount, firstVertex);
  }
}

void RenderPassD3D11::drawIndirectImpl(
    Buffer* args,
    uint32_t offset,
    bool indexed)
{
  validate();
  if (m_currentPipeline == nullptr) // dropped under a straddling frame
    return;
  flushBindGroups([this](uint32_t g) { applyBindGroup(g); });
  applyUAVs();
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  ID3D11Buffer* buffer = lite_rtti_cast<BufferD3D11*>(args)
                             ->m_d3d11Buffer.Get();
  if (m_currentPipeline->m_readsDrawBase)
  {
    // Either kind of arguments ends with the base vertex and first instance.
    const uint32_t words = indexed ? 5 : 4;
    static_cast<ContextD3D11*>(m_context)->d3d11CopyDrawBase(
        buffer,
        offset + (words - kHlslDrawBaseWords) * sizeof(uint32_t));
  }
  if (indexed)
    m_d3d11Context->DrawIndexedInstancedIndirect(buffer, offset);
  else
    m_d3d11Context->DrawInstancedIndirect(buffer, offset);
}

void RenderPassD3D11::drawIndexed(
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t baseVertex,
    uint32_t firstInstance)
{
  validate();
  if (m_currentPipeline == nullptr) // dropped under a straddling frame
    return;
  flushBindGroups([this](uint32_t g) { applyBindGroup(g); });
  applyUAVs();
  flushVertexBufferSlots([this](uint32_t slot) { applyVertexBuffer(slot); });
  if (m_currentPipeline->m_readsDrawBase)
  {
    static_cast<ContextD3D11*>(m_context)->d3d11SetDrawBase(
        baseVertex,
        firstInstance);
  }
  if (instanceCount > 1 || firstInstance != 0 || baseVertex != 0)
  {
    m_d3d11Context->DrawIndexedInstanced(
        indexCount,
        instanceCount,
        firstIndex,
        baseVertex,
        firstInstance);
  }
  else
  {
    m_d3d11Context->DrawIndexed(indexCount, firstIndex, 0);
  }
}

void RenderPassD3D11::finish()
{
  if (m_finished)
    return;
  m_finished = true;
  releaseBoundResources();
  auto* context = static_cast<ContextD3D11*>(m_context);
  if (context != nullptr)
  {
    // Once a later frame began, what is bound belongs to its pass.
    if (context->m_d3d11FrameSerial != m_d3d11FrameSerial)
      return;
    context->d3d11ClosePass(m_d3d11FrameSerial);
  }
  if (m_d3d11Context != nullptr)
  {
    unbindStorage();
    // Unbind render targets so attached textures can be used as SRVs.
    m_d3d11Context->OMSetRenderTargets(0, nullptr, nullptr);

    for (uint32_t i = 0; i < m_d3d11SliceStoreCount; ++i)
    {
      const auto&
          standIn = context->m_d3d11SliceStandIns[m_d3d11SliceStores[i].slot];
      context->d3d11MoveSlice(
          standIn.srv.Get(),
          false,
          0,
          m_d3d11SliceStores[i].slice.Get(),
          standIn);
    }

    // Resolve MSAA render targets to their 1x resolve targets.
    for (uint32_t i = 0; i < m_d3d11ResolveCount; ++i)
    {
      const auto& r = m_d3d11Resolves[i];
      m_d3d11Context->ResolveSubresource(
          r.resolve,
          r.resolveSubresource,
          r.msaa,
          r.msaaSubresource,
          r.format);
    }

    m_d3d11Context = nullptr;
  }
}

#endif // ORE_BACKEND_D3D11 && !ORE_BACKEND_D3D12

} // namespace rive::ore
