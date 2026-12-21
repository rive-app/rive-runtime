/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"
#include "rive/renderer/vulkan/vulkan_context.hpp"
#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

namespace rive::ore
{
class BufferVulkan;
class TextureVulkan;
class TextureViewVulkan;

// What a host exposes of a Vulkan target to scripts, hidden unless its format
// is one Ore reports.
inline Context::TargetDesc targetDescFor(const gpu::RenderTargetVulkan& target)
{
  switch (target.framebufferFormat())
  {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM:
      return Context::TargetDesc::color8(
          target.width(),
          target.height(),
          target.framebufferFormat() == VK_FORMAT_B8G8R8A8_UNORM);
    default:
      return {};
  }
}

// Refcounted VkDescriptorPool. Dies in one shot when its last ref
// (ContextVulkan or any BindGroupVulkan) is released.
class DescriptorPoolGeneration : public RefCnt<DescriptorPoolGeneration>
{
public:
  static constexpr uint32_t kMaxSetsPerGeneration = 256;

  DescriptorPoolGeneration(rcp<rive::gpu::VulkanContext> vk);
  ~DescriptorPoolGeneration();

  // Returns VK_NULL_HANDLE if this generation is full.
  VkDescriptorSet tryAllocate(VkDescriptorSetLayout dsl);

  bool hasCapacity() const { return m_setsAllocated < kMaxSetsPerGeneration; }

private:
  rcp<rive::gpu::VulkanContext> m_vk;
  VkDescriptorPool m_vkPool = VK_NULL_HANDLE;
  uint32_t m_setsAllocated = 0;
};

// Key used to cache VkRenderPass objects (one per unique format+load/store
// combination). Stored by value — small enough for linear scan.
//
// `colorHasResolve[i]` flags MSAA color attachments that should resolve
// into a single-sample target at end-of-pass. The render pass declares
// a parallel set of resolve attachments and the framebuffer must
// include the resolve image views (handled in beginRenderPass). A
// resolve attachment is meaningful only when `sampleCount > 1`; a
// single-sample render pass with `colorHasResolve[i] = true` produces
// an invalid Vulkan render pass.
struct VKRenderPassKey
{
  TextureFormat colorFormats[4] = {};
  uint32_t colorCount = 0;
  LoadOp colorLoadOps[4] = {};
  StoreOp colorStoreOps[4] = {};
  bool colorHasResolve[4] = {};
  // A slice that clears still enters in the attachment layout. A 3D mip level
  // has one layout, so entering undefined would drop its other slices.
  bool colorKeepsLayout[4] = {};
  TextureFormat depthFormat = TextureFormat::depth24plusStencil8;
  LoadOp depthLoadOp = LoadOp::dontCare;
  StoreOp depthStoreOp = StoreOp::discard;
  LoadOp stencilLoadOp = LoadOp::dontCare;
  StoreOp stencilStoreOp = StoreOp::discard;
  bool hasDepth = false;
  uint32_t sampleCount = 1;
  uint32_t multiview = 0;
  // A fragment density map is the last attachment.
  bool densityMap = false;

  bool operator==(const VKRenderPassKey& o) const
  {
    if (colorCount != o.colorCount || hasDepth != o.hasDepth ||
        sampleCount != o.sampleCount || multiview != o.multiview ||
        densityMap != o.densityMap)
      return false;
    for (uint32_t i = 0; i < colorCount; ++i)
    {
      if (colorFormats[i] != o.colorFormats[i] ||
          colorLoadOps[i] != o.colorLoadOps[i] ||
          colorStoreOps[i] != o.colorStoreOps[i] ||
          colorHasResolve[i] != o.colorHasResolve[i] ||
          colorKeepsLayout[i] != o.colorKeepsLayout[i])
        return false;
    }
    if (hasDepth &&
        (depthFormat != o.depthFormat || depthLoadOp != o.depthLoadOp ||
         depthStoreOp != o.depthStoreOp || stencilLoadOp != o.stencilLoadOp ||
         stencilStoreOp != o.stencilStoreOp))
      return false;
    return true;
  }
};

struct SpirvEntryScratch;

class ContextVulkan : public Context
{
public:
  // The caller is responsible for creating all Vulkan objects and the VMA
  // allocator. Ore does not manage device lifetime.
  static std::unique_ptr<ContextVulkan> Make(
      const rcp<rive::gpu::VulkanContext> vk);

  ~ContextVulkan() override;

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override;
  rcp<Texture> makeTexture(const TextureDesc& desc) override;
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override;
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
  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override;

  void beginFrame(const FrameDescriptor&) override;
  void endFrame() override;
  void waitForGPU() override;
  void flushGpuPassTimings() override;

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget*) override;
  bool copyLayerToCanvas(
      Texture* source,
      uint32_t layer,
      gpu::RenderCanvas* canvas) override;
  // Borrows a host's image, which arrives as an attachment and is left as
  // one. `densityMap` foveates every pass that draws or resolves into it.
  rcp<Texture> wrapAttachmentImage(
      VkImage image,
      const TextureDesc& desc,
      VkImageView densityMap = VK_NULL_HANDLE);
  rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) override;

  ShaderTarget shaderTarget() const override { return ShaderTarget::spirv; }

  VkRenderPass getOrCreateRenderPass(const VKRenderPassKey&);

  // Device-specific VkFormat for ambiguous TextureFormat values (e.g.
  // depth24plusStencil8 picks D24S8 or D32S8 based on probe). Mirrors Dawn.
  VkFormat vkFormatFor(TextureFormat fmt) const;

  // For tests: resolve as old Adreno drivers need, on any driver. Returns
  // what it was.
  bool vkSetResolvesAfterPass(bool on)
  {
    return std::exchange(m_vkResolvesAfterPass, on);
  }

  ContextVulkan(const ContextVulkan&) = delete;
  ContextVulkan& operator=(const ContextVulkan&) = delete;

private:
  friend class RenderPassVulkan;
  friend class ComputePassVulkan;
  friend class BindGroupVulkan;
  friend class BufferVulkan;
  friend class TextureVulkan;

  ContextVulkan(const rcp<rive::gpu::VulkanContext> vk);

  // The layout a pipeline binds its groups through, with the shared empty
  // layout where `layouts` has none.
  VkPipelineLayout vkCreatePipelineLayout(
      BindGroupLayout* const* layouts,
      uint32_t count);

  // Copies `data` into a storage buffer in command order, at the next frame's
  // start when none is open. Refused while a pass is open.
  void writeStorageBuffer(
      BufferVulkan* buffer,
      const void* data,
      uint32_t size,
      uint32_t offset);
  void vkFlushPendingStorageCopies();
  // Later shaders and copies wait for `stages` and see what they wrote with
  // `access`.
  void vkBarrierAfter(VkPipelineStageFlags stages, VkAccessFlags access);

  static constexpr const char*
      kVkNoStorage = "this device has no storage buffers";

  struct VkPendingStorageCopy
  {
    rcp<Buffer> source;
    rcp<Buffer> buffer;
    uint32_t sourceOffset;
    uint32_t offset;
    uint32_t size;
  };
  std::vector<VkPendingStorageCopy> m_vkPendingStorageCopies;
  // How many of them a texture's copy to a buffer has had encoded ahead of
  // it.
  size_t m_vkStorageCopiesEncoded = 0;
  void vkEncodeStorageCopies(size_t end);

  // A read settles once the frame that holds the copies before it is done.
  struct VkWaitingRead
  {
    rcp<Buffer> buffer;
    uint32_t offset;
    uint32_t size;
    rcp<BufferRead> read;
    // kVkNoFrame until a frame takes what was queued with none open.
    uint64_t frame;
  };
  static constexpr uint64_t kVkNoFrame = UINT64_MAX;
  std::vector<VkWaitingRead> m_vkWaitingReads;
  void vkSettleReads();
  // A render or compute pass is begun and not finished. Vulkan nests none.
  bool m_vkPassOpen = false;
  // Old Adreno drivers resolve a multisampled texture once a frame, and only
  // into a first layer. The other resolves are made after the pass.
  bool m_vkResolvesAfterPass = false;
  bool vkResolvesAfterPass(
      TextureVulkan* source,
      const TextureViewVulkan* into);

  rcp<TextureView> wrapTargetImage(
      gpu::RenderTarget*,
      uint32_t width,
      uint32_t height,
      VkImageLayout layout);

  const rcp<rive::gpu::VulkanContext> m_vk;
  // Reused across pipelines, which one context creates on one thread.
  std::unique_ptr<SpirvEntryScratch> m_spirvScratch;

  VkQueue m_vkQueue = VK_NULL_HANDLE;
  uint32_t m_vkQueueFamily = 0;
  // Probed at Make() time. UNDEFINED until then so a stale read fails loudly.
  VkFormat m_vkDepth24Stencil8Format = VK_FORMAT_UNDEFINED;
  VkCommandPool m_vkCommandPool = VK_NULL_HANDLE;
  VkCommandBuffer m_vkCommandBuffer = VK_NULL_HANDLE;

  VkDescriptorPool m_vkDescriptorPool = VK_NULL_HANDLE;
  VkFence m_vkFrameFence = VK_NULL_HANDLE;
  // True from beginFrame to endFrame, while the host's command buffer takes
  // commands.
  bool m_vkCmdBufRecording = false;
  // Active generation. makeBindGroup rolls a new one when full.
  rcp<DescriptorPoolGeneration> m_currentDescriptorPool;

  // Lazy-created shared empty `VkDescriptorSetLayout`. Substituted for null
  // entries in `PipelineDesc::bindGroupLayouts[]` so Vulkan's
  // `VkPipelineLayoutCreateInfo::pSetLayouts` array is fully populated with
  // valid handles (Vulkan spec VUID-VkPipelineLayoutCreateInfo-
  // graphicsPipelineLibrary-06753 forbids `VK_NULL_HANDLE` slots without
  // the graphicsPipelineLibrary feature). Destroyed at Context teardown via
  // `vkDeferDestroy` if needed.
  VkDescriptorSetLayout m_vkEmptyDSL = VK_NULL_HANDLE;
  VkDescriptorSetLayout vkGetOrCreateEmptyDSL();

  // Allocate a descriptor set from the active generation, rolling a fresh one
  // on capacity. The returned pool ref keeps the set alive. Used by
  // makeBindGroup and by BindGroupVulkan when a UBO orphans onto a new
  // backing and needs a freshly written set.
  struct DescriptorSetAllocation
  {
    VkDescriptorSet set = VK_NULL_HANDLE;
    rcp<DescriptorPoolGeneration> pool;
  };
  DescriptorSetAllocation vkAllocateDescriptorSet(VkDescriptorSetLayout dsl);
  // Render pass cache — typically <10 entries, keyed on format+load/store
  // ops.
  std::vector<std::pair<VKRenderPassKey, VkRenderPass>> m_vkRenderPassCache;

  // Pending image-layout transitions to be emitted before the next render
  // pass / draw.  Recorded in makeBindGroup() (each sampled view needs the
  // image in SHADER_READ_ONLY_OPTIMAL at draw time) and in any path that
  // leaves a texture in a non-default layout (initial UNDEFINED creation,
  // depth/color attachments after a previous pass, etc.).  Flushed at
  // beginFrame() and at the start of beginRenderPass() via a single
  // vkCmdPipelineBarrier — barriers inside a render pass are restricted
  // to declared self-dependencies, so any cross-pass transitions must be
  // emitted between passes.  Mirrors Dawn's PrepareResourcesForSyncScope
  // (src/dawn/native/vulkan/CommandBufferVk.cpp:444):  per-subresource
  // last-known layout is read off the Texture, compared against the
  // required usage at descriptor-write time, and a transition is queued
  // only if the layouts differ.  The rcp<Texture> pins the image alive
  // until the barrier is recorded.
  struct VkPendingImageTransition
  {
    rcp<Texture> texture;
    VkImageSubresourceRange range;
    VkImageLayout newLayout;
  };
  std::vector<VkPendingImageTransition> m_vkPendingInitialTransitions;
  void vkFlushPendingInitialTransitions();
  // WebGPU's zeros for the images nothing has written, whose recycled memory
  // holds another image's texels. Leaves each whole in TRANSFER_DST_OPTIMAL
  // with its queued layout change still to run.
  void vkZeroNewImages();
  void vkZeroNewImage(Texture* texture);
  // A buffer past what a caller's `makeBuffer` is held to.
  rcp<Buffer> vkMakeBuffer(const BufferDesc& desc);
  // Whether the uploads queued ahead of every queued copy write all of it.
  bool vkQueuedUploadsFill(const Texture* texture) const;
  // Textures borrowed from Rive, weak; each unregisters on destruction.
  std::vector<TextureVulkan*> m_vkRiveWrapped;
  void vkSyncRiveTextures();
  // Loading a never written subresource reads undefined contents, and
  // some ICDs then reject every fragment of the pass, so a first use clears.
  // Marks each layer a pass of this many views draws written either way.
  static bool vkFirstUse(TextureView* view, uint32_t multiview);
  // The 2D view a pass attaches for one slice of a 3D view, null when the
  // device cannot make it.
  VkImageView vkSliceView(TextureViewVulkan* view, uint32_t slice);
  // A store gives its mip and layer contents, which a later pass that loads
  // them has to keep.
  static void vkMarkStored(const BindGroup& group);

  // Queue a transition for `texture` from its current m_vkLayout to
  // `newLayout` (typically SHADER_READ_ONLY_OPTIMAL for sampled use).
  // No-op when the texture is already in the target layout.  Safe to
  // call outside any active render pass; the transition is emitted by
  // the next vkFlushPendingInitialTransitions(). m_vkLayout is tracked
  // per image, so a range narrower than the whole image is only for a
  // pass attachment, which finish() moves back with the same range.
  void vkQueueTransitionToLayout(
      Texture* texture,
      const VkImageSubresourceRange& range,
      VkImageLayout newLayout);

  // Deferred texture uploads: upload() can be called with no recording
  // CB (verify hooks, scripted shader setup). Drained on the host CB
  // at the next beginFrame / beginRenderPass.
  struct VkPendingTextureUpload
  {
    // Base types so this header doesn't need TextureVulkan / BufferVulkan.
    rcp<Texture> texture;
    rcp<Buffer> stagingBuffer;
    VkBufferImageCopy region;
    VkImageAspectFlags aspectMask;
  };
  std::vector<VkPendingTextureUpload> m_vkPendingTextureUploads;
  void vkQueuePendingTextureUpload(VkPendingTextureUpload pending);
  // Drains the copies too, each after the uploads written before it.
  void vkFlushPendingTextureUploads();
  void vkEncodeTextureUploads(size_t first, size_t end);

  struct VkPendingTextureCopy
  {
    rcp<Texture> source;
    rcp<Texture> destination;
    VkImageCopy region;
    // How many queued uploads were written ahead of it.
    size_t uploadsBefore;
    // Set in place of `destination` and `region` for a copy to a buffer,
    // with how many queued buffer copies were written ahead of it.
    rcp<Buffer> buffer;
    VkBufferImageCopy toBuffer;
    size_t storageCopiesBefore;
  };
  std::vector<VkPendingTextureCopy> m_vkPendingTextureCopies;
  void vkEncodeTextureCopy(const VkPendingTextureCopy& copy);

  // Per pass timestamps behind gpuProfiling(). Each frame writes one slot,
  // read back once the frame is at or below safeFrameNumber; a frame that
  // finds its slot still pending goes unmeasured rather than stalling.
  static constexpr uint32_t kVkProfileSlots = 3;
  static constexpr uint32_t kVkProfilePassesPerSlot = 64;
  struct VkProfileSlot
  {
    uint64_t frameNumber = 0;
    uint64_t tag = 0;
    bool pending = false;
    std::vector<std::string> labels;
  };
  VkQueryPool m_vkProfilePool = VK_NULL_HANDLE;
  // Latched so a device without timestamps is not retried every frame.
  bool m_vkProfileUnavailable = false;
  bool m_vkProfileOverflowWarned = false;
  uint64_t m_vkTimestampMask = UINT64_MAX;
  VkProfileSlot m_vkProfileSlots[kVkProfileSlots];
  // kVkProfileSlots when this frame has no slot.
  uint32_t m_vkProfileSlot = kVkProfileSlots;
  bool vkCreateProfilePool();
  void vkBeginProfileFrame(const FrameDescriptor& desc);
  // `until` waits that long for stamps the GPU has yet to write.
  void vkResolveProfileSlot(
      uint32_t index,
      const std::chrono::steady_clock::time_point* until = nullptr);
  // Writes the pass's opening timestamp; returns its query index or
  // UINT32_MAX when the pass goes unmeasured.
  uint32_t vkBeginProfilePass(std::string label);
  // Writes the closing timestamp of a pass that opened with `query`.
  void vkEndProfilePass(uint32_t query);
};

} // namespace rive::ore
