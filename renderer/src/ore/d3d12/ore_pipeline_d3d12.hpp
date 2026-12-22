#pragma once
#include "rive/renderer/ore/ore_pipeline.hpp"
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

namespace rive::ore
{
class ContextD3D12;

// Per-group descriptor-table shape for D3D12 root signatures.
// Populated by ContextD3D12::makeBindGroupLayout() via
// tallyGroupFromLayoutDesc() and copied into PipelineD3D12::m_d3dGroupParams by
// makePipeline().
struct D3D12GroupRootParams
{
  uint8_t cbvCount = 0;
  uint8_t srvCount = 0;
  uint8_t uavCount = 0;
  uint8_t samplerCount = 0;
  // A draw's vertex stage then its pixel stage, or a compute stage alone.
  static constexpr uint32_t kStages = 2;
  // Root-parameter indices assigned at PSO build time (-1 = absent).
  int8_t cbvSrvUavRootParamIdx[kStages] = {-1, -1};
  int8_t samplerRootParamIdx[kStages] = {-1, -1};
  bool hasViews() const
  {
    return cbvSrvUavRootParamIdx[0] >= 0 || cbvSrvUavRootParamIdx[1] >= 0;
  }
  bool hasSamplers() const
  {
    return samplerRootParamIdx[0] >= 0 || samplerRootParamIdx[1] >= 0;
  }
};

// The first vertex and first instance an indirect draw's record leads with
// when the vertex shader reads them.
constexpr uint32_t kD3D12DrawBaseWords = 2;

constexpr uint32_t d3d12DrawArgumentsSize(bool indexed)
{
  return indexed ? sizeof(D3D12_DRAW_INDEXED_ARGUMENTS)
                 : sizeof(D3D12_DRAW_ARGUMENTS);
}

class PipelineD3D12 : public LITE_RTTI_OVERRIDE(Pipeline, PipelineD3D12)
{
public:
  PipelineD3D12(
      rcp<rive::gpu::GPUResourceManager> manager,
      const PipelineDesc& desc)
      : lite_rtti_override(std::move(manager), desc)
  {}
  ~PipelineD3D12() override = default;

private:
  friend class ContextD3D12;
  friend class RenderPassD3D12;

  // Groups with a descriptor table in this pipeline's root sig.
  uint8_t d3d12GroupMask() const
  {
    uint8_t mask = 0;
    for (uint32_t g = 0; g < kMaxBindGroups; ++g)
    {
      if (m_d3dGroupParams[g].hasViews() || m_d3dGroupParams[g].hasSamplers())
      {
        mask |= static_cast<uint8_t>(1u << g);
      }
    }
    return mask;
  }
  Microsoft::WRL::ComPtr<ID3D12PipelineState> m_d3dPSO;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> m_d3dRootSigOwned;
  D3D12_PRIMITIVE_TOPOLOGY m_d3dTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  // Mirrored from BindGroupLayouts at makePipeline() time.
  D3D12GroupRootParams m_d3dGroupParams[kMaxBindGroups];
  // Per-VB stride for setVertexBuffer().
  uint32_t m_d3dVertexStrides[8] = {};
  // The root parameter each draw writes its first vertex and instance to,
  // -1 unless the vertex shader reads vertex_index or instance_index.
  int8_t m_d3dDrawBaseParam = -1;
  // What ExecuteIndirect reads such a draw by, indexed or not. Made at the
  // first one.
  Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_d3dDrawBaseSignatures[2];
};
} // namespace rive::ore
