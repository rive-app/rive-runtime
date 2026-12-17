#pragma once
#include "rive/renderer/ore/ore_buffer.hpp"
#include <d3d11.h>
#include <wrl/client.h>
#include <vector>

namespace rive::ore
{
class ContextD3D11;

// A copy into a readback buffer, held in a staging resource until the GPU
// has run it.
struct D3D11Arriving
{
  Microsoft::WRL::ComPtr<ID3D11Resource> staging;
  // The staging resource's subresources, and the slices in each.
  uint32_t held;
  uint32_t slices;
  uint32_t offset;
  uint32_t rowBytes;
  uint32_t rows;
  uint32_t stride;
  uint64_t imageBytes;
  uint32_t landed = 0;
};

class BufferD3D11 : public LITE_RTTI_OVERRIDE(Buffer, BufferD3D11)
{
public:
  BufferD3D11(uint32_t size, BufferUsage usage)
      : lite_rtti_override(size, usage)
  {}
  ~BufferD3D11() override = default; // ComPtr released automatically
  void update(const void* data, uint32_t size, uint32_t offset) override;
  void writeUnsynchronized(const void* data,
                           uint32_t size,
                           uint32_t offset,
                           bool discard) override;

private:
  friend class ContextD3D11;
  friend class RenderPassD3D11;
  friend class ComputePassD3D11;
  Microsoft::WRL::ComPtr<ID3D11Buffer> m_d3d11Buffer;
  ID3D11DeviceContext* m_d3d11Context = nullptr; // Weak ref.
  ContextD3D11* m_ctx = nullptr;
  // The buffer's contents, kept once anything writes less than all of
  // it: every map discards, so a partial write rewrites the whole buffer.
  // A readback buffer is only this, and has no Direct3D buffer.
  std::vector<uint8_t> m_shadow;

  // Oldest first.
  std::vector<D3D11Arriving> m_d3d11Arriving;
  // A copy could not be read, so the next read fails.
  bool m_d3d11Lost = false;
};
} // namespace rive::ore
