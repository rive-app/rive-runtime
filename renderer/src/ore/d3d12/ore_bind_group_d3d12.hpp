#pragma once
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_context_d3d12.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include <d3d12.h>
#include <cstdint>
#include <vector>

namespace rive::ore
{
class ContextD3D12;
class BufferD3D12;

class BindGroupD3D12 : public LITE_RTTI_OVERRIDE(BindGroup, BindGroupD3D12)
{
public:
  BindGroupD3D12(rcp<rive::gpu::GPUResourceManager> manager)
      : lite_rtti_override(std::move(manager))
  {}
  ~BindGroupD3D12() override = default;

private:
  friend class ContextD3D12;
  friend class RenderPassD3D12;
  // Registers of one kind across a shader file's groups, one per mask bit.
  static constexpr uint32_t kSlots = 32;
  // UBO slots. Live buffer back-refs, offsets and sizes indexed by native
  // slot. The GPU-VA is resolved from the buffer at apply time so a post-bind
  // update that orphaned the backing is seen. Buffers kept alive by
  // m_retainedBuffers.
  BufferD3D12* m_d3dUBOBuffers[kSlots] = {};
  uint32_t m_d3dUBOOffsets[kSlots] = {};
  uint32_t m_d3dUBOSizes[kSlots] = {};
  uint32_t m_d3dUBOSlotMask = 0;
  uint32_t m_d3dUBODynamicOffsetMask = 0;
  // SRV texture slots. CPU descriptor handles and texture back-refs. Read
  // only storage buffers take t registers among them.
  D3D12_CPU_DESCRIPTOR_HANDLE m_d3dSrvHandles[kSlots] = {};
  // Weak refs kept alive by m_retainedViews.
  Texture* m_d3dSrvTextures[kSlots] = {};
  uint32_t m_d3dSrvSlotMask = 0;
  // Sampler slots. CPU descriptor handles.
  D3D12_CPU_DESCRIPTOR_HANDLE m_d3dSamplerHandles[kSlots] = {};
  uint32_t m_d3dSamplerSlotMask = 0;

  // A raw view of a storage buffer's bound range. Read only ones share the
  // t registers with textures, writable ones take u registers, and so does
  // the one mip of a storage texture.
  struct D3D12StorageBinding
  {
    BufferD3D12* buffer = nullptr;   // kept alive by m_retainedBuffers
    TextureD3D12* texture = nullptr; // kept alive by m_retainedViews
    uint32_t mip = 0;
    uint32_t baseLayer = 0;
    uint32_t layers = 1;
    D3D12DescriptorSlot view;
    uint32_t slot = 0;
    bool writable = false;
  };
  std::vector<D3D12StorageBinding> m_d3dStorage;
  const D3D12StorageBinding* d3d12Storage(uint32_t slot, bool writable) const
  {
    for (const D3D12StorageBinding& storage : m_d3dStorage)
    {
      if (storage.slot == slot && storage.writable == writable)
        return &storage;
    }
    return nullptr;
  }
};
} // namespace rive::ore
