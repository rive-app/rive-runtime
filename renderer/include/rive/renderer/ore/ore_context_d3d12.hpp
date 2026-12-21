/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/d3d12/d3d12_utils.hpp"

#include <d3d12.h>
#include <wrl/client.h>
#include <climits>
#include <functional>
#include <string>
#include <vector>

namespace rive::ore
{
class BindGroupD3D12;
class BufferD3D12;
class TextureD3D12;
class PipelineD3D12;
class D3D12DescriptorSlots;
struct D3D12GroupRootParams;

// One slot in a CPU descriptor heap, given back when this goes away.
struct D3D12DescriptorSlot
{
  rcp<D3D12DescriptorSlots> pool;
  UINT index = UINT_MAX;

  D3D12DescriptorSlot() = default;
  D3D12DescriptorSlot(rcp<D3D12DescriptorSlots> p, UINT i)
      : pool(std::move(p))
      , index(i)
  {}
  D3D12DescriptorSlot(D3D12DescriptorSlot&& other) noexcept
      : pool(std::move(other.pool))
      , index(other.index)
  {
    other.index = UINT_MAX;
  }
  D3D12DescriptorSlot& operator=(D3D12DescriptorSlot&& other) noexcept;
  D3D12DescriptorSlot(const D3D12DescriptorSlot&) = delete;
  D3D12DescriptorSlot& operator=(const D3D12DescriptorSlot&) = delete;
  ~D3D12DescriptorSlot() { release(); }

  explicit operator bool() const { return pool != nullptr; }
  D3D12_CPU_DESCRIPTOR_HANDLE handle() const;
  void release();
};

// Slots in CPU descriptor heaps of one type. Views and samplers hold theirs
// and give them back when destroyed, which can be after the context goes.
// Scripts that make views every frame can have many waiting on Luau's GC, so
// a full heap adds another rather than refusing.
class D3D12DescriptorSlots : public RefCnt<D3D12DescriptorSlots>
{
public:
  D3D12DescriptorSlots(
      ID3D12Device* device,
      D3D12_DESCRIPTOR_HEAP_TYPE type,
      UINT heapSize)
      : m_device(device)
      , m_type(type)
      , m_heapSize(heapSize)
      , m_descriptorSize(device->GetDescriptorHandleIncrementSize(type))
  {}

  // Empty when another heap can't be made.
  D3D12DescriptorSlot take()
  {
    UINT index;
    if (!m_free.empty())
    {
      index = m_free.back();
      m_free.pop_back();
    }
    else
    {
      if (m_next == m_heapSize * static_cast<UINT>(m_starts.size()) &&
          !addHeap())
      {
        return {};
      }
      index = m_next++;
    }
    return D3D12DescriptorSlot(ref_rcp(this), index);
  }

  D3D12_CPU_DESCRIPTOR_HANDLE handle(UINT index) const
  {
    D3D12_CPU_DESCRIPTOR_HANDLE h = m_starts[index / m_heapSize];
    h.ptr += static_cast<SIZE_T>(index % m_heapSize) * m_descriptorSize;
    return h;
  }

  size_t heapCount() const { return m_heaps.size(); }

private:
  friend struct D3D12DescriptorSlot;

  bool addHeap()
  {
    D3D12_DESCRIPTOR_HEAP_DESC desc = {};
    desc.Type = m_type;
    desc.NumDescriptors = m_heapSize;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(m_device->CreateDescriptorHeap(
            &desc,
            IID_PPV_ARGS(heap.GetAddressOf()))))
    {
      return false;
    }
    m_starts.push_back(heap->GetCPUDescriptorHandleForHeapStart());
    m_heaps.push_back(std::move(heap));
    return true;
  }

  void giveBack(UINT index) { m_free.push_back(index); }

  Microsoft::WRL::ComPtr<ID3D12Device> m_device;
  D3D12_DESCRIPTOR_HEAP_TYPE m_type;
  UINT m_heapSize;
  UINT m_descriptorSize;
  std::vector<Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>> m_heaps;
  std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> m_starts;
  UINT m_next = 0;
  std::vector<UINT> m_free;
};

inline D3D12DescriptorSlot& D3D12DescriptorSlot::operator=(
    D3D12DescriptorSlot&& other) noexcept
{
  if (this != &other)
  {
    release();
    pool = std::move(other.pool);
    index = other.index;
    other.index = UINT_MAX;
  }
  return *this;
}

inline D3D12_CPU_DESCRIPTOR_HANDLE D3D12DescriptorSlot::handle() const
{
  return pool->handle(index);
}

inline void D3D12DescriptorSlot::release()
{
  if (pool != nullptr)
  {
    pool->giveBack(index);
    pool = nullptr;
    index = UINT_MAX;
  }
}

// Defined in ore_context_d3d12.cpp.
class D3D12ShaderCache;

class ContextD3D12 : public Context
{
public:
  // Takes the D3D12 device and command queue. Ore shares the caller's
  // queue so that canvas-texture renders are visible to the host renderer
  // without cross-queue synchronization.
  static std::unique_ptr<ContextD3D12> Make(
      rcp<rive::gpu::D3D12ResourceManager> manager,
      ID3D12Device* device);

  ~ContextD3D12() override;

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override;
  rcp<Texture> makeTexture(const TextureDesc& desc) override;
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override;
  bool copyTextureImpl(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError) override;
  bool copyTextureToBufferImpl(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout,
      std::string* outError) override;
  bool copyBufferImpl(
      Buffer* source,
      uint32_t sourceOffset,
      Buffer* destination,
      uint32_t destinationOffset,
      uint32_t size,
      std::string* outError) override;
  bool readBufferImpl(
      Buffer* buffer,
      uint32_t offset,
      uint32_t size,
      const rcp<BufferRead>& read,
      std::string* outError) override;
  void earlierFramesSubmitted() override;
  rcp<Sampler> makeSampler(const SamplerDesc& desc) override;
  rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc& desc) override;
  rcp<BindGroupLayout> makeBindGroupLayout(
      const BindGroupLayoutDesc& desc) override;
  rcp<Pipeline> makePipeline(
      const PipelineDesc& desc,
      std::string* outError = nullptr) override;
  rcp<BindGroup> makeBindGroup(const BindGroupDesc& desc) override;

  std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError = nullptr) override;
  rcp<ComputePipeline> makeComputePipelineImpl(
      const ComputePipelineDesc& desc,
      std::string* outError) override;
  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override;

  void beginFrame(const FrameDescriptor&) override;
  void endFrame() override;
  void waitForGPU() override;
  void flushGpuPassTimings() override;
  // The queue the host executes this context's lists on, which is what
  // knows how long a timestamp tick is. Passes go untimed without it.
  void d3d12SetCommandQueue(ID3D12CommandQueue* queue)
  {
    m_d3dProfileQueue = queue;
  }

  // Frame numbers from the host, used by BufferD3D12 to version backings:
  // a backing bound in `currentFrameNumber` is reclaimable once
  // `safeFrameNumber` reaches it.
  uint64_t currentFrameNumber() const { return m_currentFrameNumber; }
  uint64_t safeFrameNumber() const { return m_safeFrameNumber; }

  // Lets tests check freed slots come back instead of the heaps growing.
  size_t d3d12CpuHeapCount() const;

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget* target) override;
  rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) override;

  ShaderTarget shaderTarget() const override { return ShaderTarget::hlsl; }

  ContextD3D12(const ContextD3D12&) = delete;
  ContextD3D12& operator=(const ContextD3D12&) = delete;

private:
  friend class RenderPassD3D12;
  friend class ComputePassD3D12;
  friend class BindGroupD3D12;
  friend class TextureD3D12;
  friend class BufferD3D12;

  ContextD3D12(rcp<rive::gpu::GPUResourceManager> manager)
      : Context(std::move(manager))
  {}

  // D3D12 implementation helpers — defined in ore_context_d3d12.cpp.
  rcp<Buffer> d3d12MakeBuffer(const BufferDesc& desc);
  // Create + persistently map one UPLOAD-heap backing of exactly
  // `alignedSize` bytes. Shared by buffer creation and orphan-on-bound.
  bool d3d12AllocBufferBacking(
      UINT64 alignedSize,
      Microsoft::WRL::ComPtr<ID3D12Resource>& outResource,
      void** outMapped);
  rcp<Texture> d3d12MakeTexture(const TextureDesc& desc);
  rcp<TextureView> d3d12MakeTextureView(const TextureViewDesc& desc);
  rcp<Sampler> d3d12MakeSampler(const SamplerDesc& desc);
  rcp<ShaderModule> d3d12MakeShaderModule(const ShaderModuleDesc& desc);
  rcp<Pipeline> d3d12MakePipeline(
      const PipelineDesc& desc,
      std::string* outError);
  rcp<BindGroup> d3d12MakeBindGroup(const BindGroupDesc& desc);
  rcp<BindGroupLayout> d3d12MakeBindGroupLayout(
      const BindGroupLayoutDesc& desc);
  std::unique_ptr<RenderPass> d3d12BeginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError);
  rcp<TextureView> d3d12WrapTarget(gpu::RenderTarget* target, bool canvas);
  rcp<TextureView> d3d12WrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t w,
      uint32_t h);

  // Recording a copy directly would land on the host command list even while
  // it is closed between frames, so uploads stage here until one is live.
  struct D3D12PendingTextureUpload
  {
    rcp<Texture> texture;
    rcp<Buffer> staging;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    UINT subresource;
    UINT dstX;
    UINT dstY;
    UINT dstZ;
    // Set for a copy written with no frame open, which waits in its place
    // among the uploads. `texture` then holds its destination.
    rcp<Texture> copyFrom;
    TextureCopySide copySource;
    TextureCopySide copyDestination;
    TextureCopySize copySize;
    // Set for a copy into a buffer, which the buffer copies written before
    // it run ahead of.
    rcp<Buffer> copyToBuffer;
    TextureBufferLayout copyLayout;
    size_t storageCopiesBefore;
  };
  void d3d12QueuePendingTextureUpload(D3D12PendingTextureUpload pending);
  void d3d12FlushPendingTextureUploads();
  void d3d12CopyTexture(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size);
  void d3d12CopyTextureToBuffer(
      const TextureCopySide& source,
      const TextureCopySize& size,
      BufferD3D12* destination,
      const TextureBufferLayout& layout);
  // A buffer of at least `bytes` each slice of a copy goes through, in the
  // copy destination state. Null if none can be made.
  ID3D12Resource* d3d12CopyScratch(uint32_t bytes);
  // Dropped at the end of a frame that made no such copy.
  rcp<Buffer> m_d3dCopyScratch;
  bool m_d3dCopyScratchUsed = false;

  // A storage buffer takes its bytes by a copy on the command list, staged
  // the same way and recorded in the order the updates were made. A copy
  // between buffers waits among them, with its source as the staging.
  struct D3D12PendingStorageCopy
  {
    rcp<Buffer> buffer;
    rcp<Buffer> staging;
    uint32_t offset;
    uint32_t size;
    uint32_t stagingOffset;
  };
  void d3d12QueueStorageCopy(
      BufferD3D12* buffer,
      const void* data,
      uint32_t size,
      uint32_t offset);
  void d3d12WriteStorageBuffer(
      BufferD3D12* buffer,
      const void* data,
      uint32_t size,
      uint32_t offset);
  // Records the first `end` of those waiting.
  void d3d12FlushPendingStorageCopies(size_t end = SIZE_MAX);
  size_t m_d3dStorageCopiesFlushed = 0;

  // A read settles once the frame that holds the copies before it is done.
  struct D3D12WaitingRead
  {
    rcp<Buffer> buffer;
    uint32_t offset;
    uint32_t size;
    rcp<BufferRead> read;
    // kD3D12NoFrame until a frame takes what was queued with none open.
    uint64_t frame;
  };
  static constexpr uint64_t kD3D12NoFrame = UINT64_MAX;
  std::vector<D3D12WaitingRead> m_d3dWaitingReads;
  void d3d12SettleReads();
  // Moves a storage buffer to `state` for the open pass, after any copy
  // into it that is still waiting.
  void d3d12UseStorage(BufferD3D12* buffer, D3D12_RESOURCE_STATES state);
  // Moves one mip of a texture to where a shader stores to it, for the open
  // pass. Its other mips stay where a shader reads them.
  void d3d12StoreTo(TextureD3D12* texture, uint32_t subresource);
  // Moves a texture a shader only reads to where shaders read it.
  void d3d12ReadFrom(TextureD3D12* texture);
  // Buffers fall back to the common state whenever the host executes the
  // list, so a pass leaves the ones it used there, and puts back the mips it
  // stored to.
  void d3d12RestStorage();
  // Puts back the mips stored to. A dispatch does so as it ends, since the
  // next one of its pass may read them.
  void d3d12RestStoredTextures();
  // What ExecuteIndirect reads one of `pipeline`'s draws by: its arguments,
  // after its first vertex and instance when the vertex shader reads them.
  // Null, with the last error set, when Direct3D makes none.
  ID3D12CommandSignature* d3d12DrawSignature(
      PipelineD3D12& pipeline,
      bool indexed);
  // Where such a draw's first vertex and instance are copied ahead of its
  // arguments. Null, with the last error set, when it cannot be made.
  BufferD3D12* d3d12DrawBaseScratch();
  // Writes a group's descriptor tables at slots already taken and sets them
  // for a draw, or for a dispatch when `compute`.
  void d3d12SetGroupTables(
      const D3D12GroupRootParams& params,
      BindGroupD3D12* group,
      const uint32_t* dynamicOffsets,
      uint32_t dynamicOffsetCount,
      UINT srvStart,
      UINT samplerStart,
      bool compute);

  Microsoft::WRL::ComPtr<ID3D12Device> m_d3dDevice;
  // Compiled HLSL shared by every module this context makes, so a shader a
  // script reloads is compiled once per source rather than once per module.
  // Defined in ore_context_d3d12.cpp over ore_d3d_shader_cache.hpp.
  std::shared_ptr<D3D12ShaderCache> m_d3dShaderCache;
  // Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_d3dQueue;
  //  Active command list for the current frame. Points at m_d3dOwnedCmdList
  //  in owned-CL mode and at the host-provided command list in external-CL
  //  mode. All recording code reads through this pointer, so the two modes
  //  share one code path.
  ID3D12GraphicsCommandList* m_d3dCmdList = nullptr;
  // Drained at the next beginFrame or beginRenderPass.
  std::vector<D3D12PendingTextureUpload> m_d3dPendingUploads;
  std::vector<D3D12PendingStorageCopy> m_d3dPendingStorageCopies;
  std::vector<rcp<Buffer>> m_d3dStorageInUse;
  struct D3D12StoredTo
  {
    rcp<Texture> texture;
    uint32_t subresource;
  };
  std::vector<D3D12StoredTo> m_d3dStoredTo;
  Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_d3dDrawSignatures[2];
  rcp<Buffer> m_d3dDrawBaseScratch;
  // The upload buffer the next storage copies stage their bytes in, and how
  // much of it earlier ones took. Shared, rather than one buffer a copy.
  rcp<Buffer> m_d3dStorageStaging;
  uint32_t m_d3dStorageStagingUsed = 0;
  // A compute pass cannot share the list with another pass.
  bool m_d3dPassOpen = false;
  bool m_d3dComputeOpen = false;
  // Counts frames, so a pass left over from an earlier one leaves this
  // frame's pass open as it finishes.
  uint64_t m_d3dFrameSerial = 0;
  void d3d12ClosePass(uint64_t frameSerial);

  // Per pass timestamps behind gpuProfiling(). Each frame writes one slot,
  // read back once the frame is at or below safeFrameNumber; a frame that
  // finds its slot still pending goes unmeasured rather than stalling.
  static constexpr uint32_t kD3D12ProfileSlots = 3;
  static constexpr uint32_t kD3D12ProfilePassesPerSlot = 64;
  struct D3D12ProfileSlot
  {
    uint64_t frameNumber = 0;
    uint64_t tag = 0;
    bool pending = false;
    std::vector<std::string> labels;
  };
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_d3dProfileQueue;
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> m_d3dProfileHeap;
  Microsoft::WRL::ComPtr<ID3D12Resource> m_d3dProfileReadback;
  // Latched so a device that cannot time passes is not retried every frame.
  bool m_d3dProfileUnavailable = false;
  bool m_d3dProfileOverflowWarned = false;
  D3D12ProfileSlot m_d3dProfileSlots[kD3D12ProfileSlots];
  // kD3D12ProfileSlots when this frame has no slot.
  uint32_t m_d3dProfileSlot = kD3D12ProfileSlots;
  // The open pass's opening query, or UINT32_MAX when it goes unmeasured.
  uint32_t m_d3dProfileQuery = UINT32_MAX;
  bool d3d12CreateProfileHeap();
  void d3d12BeginProfileFrame(const FrameDescriptor& desc);
  void d3d12ResolveProfileSlot(uint32_t index);
  void d3d12BeginProfilePass(std::string label);
  void d3d12EndProfilePass();
  // resource-creation time.
  // Destroyed views and samplers give their slots back.
  rcp<D3D12DescriptorSlots> m_d3dCpuSrvSlots;
  rcp<D3D12DescriptorSlots> m_d3dCpuRtvSlots;
  rcp<D3D12DescriptorSlots> m_d3dCpuDsvSlots;
  rcp<D3D12DescriptorSlots> m_d3dCpuSamplerSlots;
  // Host targets are wrapped anew every frame, so they share one RTV slot,
  // and the null descriptors keep theirs. Held for the context's life.
  D3D12DescriptorSlot m_d3dTargetRtvSlot;
  // One per color attachment for the slice of a 3D view, rewritten by each
  // pass that names one since passes copy RTVs as they record.
  D3D12DescriptorSlot m_d3dSliceRtvSlots[kMaxColorAttachments];
  D3D12DescriptorSlot m_d3dNullSrvSlot;
  D3D12DescriptorSlot m_d3dNullUavSlot;
  D3D12DescriptorSlot m_d3dNullSamplerSlot;
  // Draws read their tables when they execute, so a full heap waits in its
  // pool until its frame is safe.
  struct D3D12GpuHeap
  {
    rcp<gpu::D3D12DescriptorHeapPool> pool;
    rcp<gpu::D3D12DescriptorHeap> heap;
    UINT size = 0;
    UINT allocated = 0;
  };
  static constexpr UINT kGpuSrvHeapSize = 4096;
  static constexpr UINT kGpuSamplerHeapSize = 512;
  D3D12GpuHeap m_d3dGpuSrvHeap;
  D3D12GpuHeap m_d3dGpuSamplerHeap;
  // Bumped each time the heaps are set on the list, which drops every table
  // set before.
  uint32_t m_d3dGpuHeapGeneration = 0;
  void d3d12SetGpuHeaps();
  // Host frame numbers captured at beginFrame for backing reclamation.
  uint64_t m_currentFrameNumber = 0;
  uint64_t m_safeFrameNumber = 0;
  // Called by RenderPass. Moves to a fresh heap when this one is full.
  UINT d3d12AllocGpuSlots(D3D12GpuHeap& gpuHeap, UINT count);
  // Sets lastError when another heap can't be made.
  bool d3d12TakeSlot(
      D3D12DescriptorSlots& slots,
      D3D12DescriptorSlot& out,
      const char* caller,
      const char* kind);
};

} // namespace rive::ore
