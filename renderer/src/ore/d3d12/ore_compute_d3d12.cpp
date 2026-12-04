/*
 * Copyright 2026 Rive
 */

#include "ore_compute_d3d12.hpp"
#include "ore_bind_group_d3d12.hpp"
#include "ore_buffer_d3d12.hpp"
#include "rive/renderer/ore/ore_context_d3d12.hpp"

#include <climits>

namespace rive::ore
{
#if defined(ORE_BACKEND_D3D12)

ComputePassD3D12::ComputePassD3D12(ContextD3D12* context)
    : ComputePass(context)
    , m_d3d12(context)
    , m_d3dFrameSerial(context->m_d3dFrameSerial)
{}

ComputePassD3D12::~ComputePassD3D12() { finish(); }

void ComputePassD3D12::applyPipeline(ComputePipeline*) {}

bool ComputePassD3D12::setGroupTables(const ComputePipelineD3D12& pipeline)
{
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    const D3D12GroupRootParams& params = pipeline.m_d3dGroupParams[g];
    const bool views = params.cbvSrvUavRootParamIdx >= 0;
    const bool samplers = params.samplerRootParamIdx >= 0;
    if (!views && !samplers)
      continue;
    auto* group = lite_rtti_cast<BindGroupD3D12*>(m_groups[g].get());
    if (group == nullptr)
    {
      // A table left unset would be read by the shader all the same.
      m_d3d12->setLastError(
          "dispatchWorkgroups: @group(%u): the pipeline binds this group "
          "but none is set",
          g);
      return false;
    }
    const UINT viewStart = !views ? 0
                                  : m_d3d12->d3d12AllocGpuSlots(
                                        m_d3d12->m_d3dGpuSrvHeap,
                                        uint32_t(params.cbvCount) +
                                            params.srvCount + params.uavCount);
    const UINT samplerStart = !samplers ? 0
                                        : m_d3d12->d3d12AllocGpuSlots(
                                              m_d3d12->m_d3dGpuSamplerHeap,
                                              params.samplerCount);
    if (viewStart == UINT_MAX || samplerStart == UINT_MAX)
      return false;
    m_d3d12->d3d12SetGroupTables(
        params,
        group,
        m_groupOffsets[g],
        m_groupOffsetCounts[g],
        viewStart,
        samplerStart,
        true);
  }
  return true;
}

bool ComputePassD3D12::bind(const ComputePipelineD3D12& pipeline)
{
  ID3D12GraphicsCommandList* list = m_d3d12->m_d3dCmdList;
  list->SetComputeRootSignature(pipeline.m_d3dRootSig.Get());
  list->SetPipelineState(pipeline.m_d3dPSO.Get());
  // Again if a heap filled meanwhile, since that dropped the tables set
  // before it.
  uint32_t generation;
  do
  {
    generation = m_d3d12->m_d3dGpuHeapGeneration;
    if (!setGroupTables(pipeline))
      return false;
  } while (generation != m_d3d12->m_d3dGpuHeapGeneration);
  return true;
}

void ComputePassD3D12::dispatch(uint32_t x, uint32_t y, uint32_t z)
{
  ID3D12GraphicsCommandList* list = m_d3d12->m_d3dCmdList;
  auto* pipeline = lite_rtti_cast<ComputePipelineD3D12*>(m_pipeline.get());
  if (list == nullptr || pipeline == nullptr)
    return;
  if (bind(*pipeline))
  {
    const uint32_t counts[3] = {x, y, z};
    list->SetComputeRoot32BitConstants(
        static_cast<UINT>(pipeline->m_d3dWorkgroupCountParam),
        3,
        counts,
        0);
    list->Dispatch(x, y, z);
  }
  // After a bind that failed too, which may have moved some of them.
  m_d3d12->d3d12RestStoredTextures();
}

void ComputePassD3D12::dispatchIndirect(Buffer* counts, uint32_t offset)
{
  ID3D12GraphicsCommandList* list = m_d3d12->m_d3dCmdList;
  auto* pipeline = lite_rtti_cast<ComputePipelineD3D12*>(m_pipeline.get());
  DispatchBounds& bounds = m_d3d12->m_dispatchBounds;
  if (list == nullptr || pipeline == nullptr || !bounds.prepare(*m_d3d12))
    return;
  auto& signature = pipeline->m_d3dIndirectSignature;
  if (signature == nullptr)
  {
    D3D12_INDIRECT_ARGUMENT_DESC arguments[2] = {};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[0].Constant.RootParameterIndex = static_cast<UINT>(
        pipeline->m_d3dWorkgroupCountParam);
    arguments[0].Constant.Num32BitValuesToSet = 3;
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC desc = {};
    desc.ByteStride = DispatchBounds::kSize - DispatchBounds::kConstants;
    desc.NumArgumentDescs = 2;
    desc.pArgumentDescs = arguments;
    if (FAILED(m_d3d12->m_d3dDevice->CreateCommandSignature(
            &desc,
            pipeline->m_d3dRootSig.Get(),
            IID_PPV_ARGS(signature.GetAddressOf()))))
    {
      m_d3d12->setLastError("dispatchWorkgroupsIndirect: Direct3D 12 made no "
                            "command signature");
      return;
    }
  }

  auto* asked = lite_rtti_cast<BufferD3D12*>(counts);
  auto* scratch = lite_rtti_cast<BufferD3D12*>(bounds.scratch.get());
  m_d3d12->d3d12UseStorage(asked, D3D12_RESOURCE_STATE_COPY_SOURCE);
  m_d3d12->d3d12UseStorage(scratch, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyBufferRegion(
      scratch->m_d3dBuffer.Get(),
      DispatchBounds::kAsked,
      asked->m_d3dBuffer.Get(),
      offset,
      3 * sizeof(uint32_t));

  boundCounts(bounds);
  if (bind(*pipeline))
  {
    m_d3d12->d3d12UseStorage(scratch, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    list->ExecuteIndirect(
        signature.Get(),
        1,
        scratch->m_d3dBuffer.Get(),
        DispatchBounds::kConstants,
        nullptr,
        0);
  }
  m_d3d12->d3d12RestStoredTextures();
}

void ComputePassD3D12::end() { m_d3d12->d3d12ClosePass(m_d3dFrameSerial); }

#endif // ORE_BACKEND_D3D12
} // namespace rive::ore
