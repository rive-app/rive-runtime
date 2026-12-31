/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_vulkan.hpp"
#include "ore_buffer_vulkan.hpp"
#include "ore_texture_vulkan.hpp"
#include "ore_sampler_vulkan.hpp"
#include "ore_shader_module_vulkan.hpp"
#include "ore_spirv_entry_split.hpp"
#include "ore_pipeline_vulkan.hpp"
#include "ore_compute_vulkan.hpp"
#include "ore_render_pass_vulkan.hpp"
#include "ore_bind_group_vulkan.hpp"
#include "ore_bind_group_layout_vulkan.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"

#include "ore_vulkan_dsl.hpp" // for createDSLFromLayoutDesc

#include <vk_mem_alloc.h>
// VMA_IMPLEMENTATION is defined in src/vulkan/vulkan_memory_allocator.cpp,
// which is compiled when --with_vulkan is passed (required for this backend).

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

namespace rive::ore
{

// ============================================================================
// DescriptorPoolGeneration
// ============================================================================

DescriptorPoolGeneration::DescriptorPoolGeneration(
    rcp<rive::gpu::VulkanContext> vk)
    : m_vk(std::move(vk))
{
  // Sized for the per-layout max from ore_vulkan_dsl.
  constexpr uint32_t kPerType = kMaxSetsPerGeneration * kVkMaxBindingsPerGroup;
  VkDescriptorPoolSize poolSizes[] = {
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kPerType},
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kPerType},
      {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kPerType},
      {VK_DESCRIPTOR_TYPE_SAMPLER, kPerType},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kPerType},
      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kPerType},
  };
  VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  // Whole-pool destroy only, no FREE_DESCRIPTOR_SET_BIT.
  ci.maxSets = kMaxSetsPerGeneration;
  ci.poolSizeCount = sizeof(poolSizes) / sizeof(poolSizes[0]);
  ci.pPoolSizes = poolSizes;
  if (m_vk->CreateDescriptorPool(m_vk->device, &ci, nullptr, &m_vkPool) !=
      VK_SUCCESS)
  {
    m_vkPool = VK_NULL_HANDLE;
  }
}

DescriptorPoolGeneration::~DescriptorPoolGeneration()
{
  if (m_vkPool != VK_NULL_HANDLE)
    m_vk->DestroyDescriptorPool(m_vk->device, m_vkPool, nullptr);
}

VkDescriptorSet DescriptorPoolGeneration::tryAllocate(VkDescriptorSetLayout dsl)
{
  if (m_vkPool == VK_NULL_HANDLE || !hasCapacity())
    return VK_NULL_HANDLE;
  VkDescriptorSetAllocateInfo allocInfo{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocInfo.descriptorPool = m_vkPool;
  allocInfo.descriptorSetCount = 1;
  allocInfo.pSetLayouts = &dsl;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (m_vk->AllocateDescriptorSets(m_vk->device, &allocInfo, &set) !=
      VK_SUCCESS)
  {
    return VK_NULL_HANDLE;
  }
  ++m_setsAllocated;
  return set;
}

ContextVulkan::DescriptorSetAllocation ContextVulkan::vkAllocateDescriptorSet(
    VkDescriptorSetLayout dsl)
{
  if (m_currentDescriptorPool == nullptr)
    m_currentDescriptorPool = make_rcp<DescriptorPoolGeneration>(m_vk);
  VkDescriptorSet set = m_currentDescriptorPool->tryAllocate(dsl);
  if (set == VK_NULL_HANDLE)
  {
    // Capacity or driver refusal. Roll a fresh generation and retry.
    m_currentDescriptorPool = make_rcp<DescriptorPoolGeneration>(m_vk);
    set = m_currentDescriptorPool->tryAllocate(dsl);
  }
  return {set, m_currentDescriptorPool};
}

// ============================================================================
// Enum → VkFormat helper (shared with ore_texture_vulkan.cpp via header,
// but declared again here as a file-local helper for the render pass builder).
// ============================================================================

static VkFormat oreFormatToVkLocal(TextureFormat fmt)
{
  // Mirror of oreFormatToVk in ore_texture_vulkan.cpp.
  switch (fmt)
  {
    case TextureFormat::r8unorm:
      return VK_FORMAT_R8_UNORM;
    case TextureFormat::rg8unorm:
      return VK_FORMAT_R8G8_UNORM;
    case TextureFormat::rgba8unorm:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::rgba8snorm:
      return VK_FORMAT_R8G8B8A8_SNORM;
    case TextureFormat::bgra8unorm:
      return VK_FORMAT_B8G8R8A8_UNORM;
    case TextureFormat::rgba16float:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TextureFormat::rg16float:
      return VK_FORMAT_R16G16_SFLOAT;
    case TextureFormat::r16float:
      return VK_FORMAT_R16_SFLOAT;
    case TextureFormat::rgba32float:
      return VK_FORMAT_R32G32B32A32_SFLOAT;
    case TextureFormat::rg32float:
      return VK_FORMAT_R32G32_SFLOAT;
    case TextureFormat::r32float:
      return VK_FORMAT_R32_SFLOAT;
    case TextureFormat::rgb10a2unorm:
      return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case TextureFormat::r11g11b10float:
      return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case TextureFormat::depth16unorm:
      return VK_FORMAT_D16_UNORM;
    case TextureFormat::depth24plusStencil8:
      // Resolve via ContextVulkan::vkFormatFor(); UNDEFINED here
      // surfaces missing redirection during development.
      return VK_FORMAT_UNDEFINED;
    case TextureFormat::depth32float:
      return VK_FORMAT_D32_SFLOAT;
    case TextureFormat::depth32floatStencil8:
      return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case TextureFormat::bc1unorm:
      return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case TextureFormat::bc3unorm:
      return VK_FORMAT_BC3_UNORM_BLOCK;
    case TextureFormat::bc7unorm:
      return VK_FORMAT_BC7_UNORM_BLOCK;
    case TextureFormat::etc2rgb8:
      return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
    case TextureFormat::etc2rgba8:
      return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    case TextureFormat::astc4x4:
      return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case TextureFormat::astc6x6:
      return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
    case TextureFormat::astc8x8:
      return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
    case TextureFormat::r32uint:
      return VK_FORMAT_R32_UINT;
    case TextureFormat::rg32uint:
      return VK_FORMAT_R32G32_UINT;
    case TextureFormat::rgba8uint:
      return VK_FORMAT_R8G8B8A8_UINT;
  }
  return VK_FORMAT_UNDEFINED;
}

VkFormat ContextVulkan::vkFormatFor(TextureFormat fmt) const
{
  if (fmt == TextureFormat::depth24plusStencil8)
    return m_vkDepth24Stencil8Format;
  return oreFormatToVkLocal(fmt);
}

static bool isDepthStencilFormatLocal(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::depth16unorm:
    case TextureFormat::depth24plusStencil8:
    case TextureFormat::depth32float:
    case TextureFormat::depth32floatStencil8:
      return true;
    default:
      return false;
  }
}

static bool hasStencilLocal(TextureFormat fmt)
{
  return fmt == TextureFormat::depth24plusStencil8 ||
         fmt == TextureFormat::depth32floatStencil8;
}

static VkImageAspectFlags aspectsOf(TextureFormat format)
{
  if (!isDepthStencilFormatLocal(format))
    return VK_IMAGE_ASPECT_COLOR_BIT;
  return hasStencilLocal(format)
             ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
             : VK_IMAGE_ASPECT_DEPTH_BIT;
}

static VkAttachmentLoadOp oreLoadOpToVk(LoadOp op)
{
  switch (op)
  {
    case LoadOp::clear:
      return VK_ATTACHMENT_LOAD_OP_CLEAR;
    case LoadOp::load:
      return VK_ATTACHMENT_LOAD_OP_LOAD;
    case LoadOp::dontCare:
      return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  }
  return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

static VkAttachmentStoreOp oreStoreOpToVk(StoreOp op)
{
  switch (op)
  {
    case StoreOp::store:
      return VK_ATTACHMENT_STORE_OP_STORE;
    case StoreOp::discard:
      return VK_ATTACHMENT_STORE_OP_DONT_CARE;
  }
  return VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

// ============================================================================
// Context lifecycle
// ============================================================================

ContextVulkan::ContextVulkan(const rcp<rive::gpu::VulkanContext> vk)
    : Context(vk)
    , m_vk(vk)
    , m_spirvScratch(std::make_unique<SpirvEntryScratch>())
{}

ContextVulkan::~ContextVulkan()
{
  for (const VkWaitingRead& waiting : m_vkWaitingReads)
    waiting.read->failOnDevice();
  for (TextureVulkan* tex : m_vkRiveWrapped)
    tex->m_vkOreContext = nullptr;

  if (m_vk->device == VK_NULL_HANDLE)
    return;

  // Wait for any in-flight GPU work before tearing down resources. Use
  // QueueWaitIdle to also cover the external-CB path where the host owns
  // the frame fence and may have submitted work Ore doesn't track.
  if (m_vkQueue != VK_NULL_HANDLE)
    m_vk->QueueWaitIdle(m_vkQueue);
  m_dispatchBounds = {};
  if (m_vkFrameFence != VK_NULL_HANDLE)
    m_vk->DestroyFence(m_vk->device, m_vkFrameFence, nullptr);

  // Drain the render pass cache.
  for (auto& [key, rp] : m_vkRenderPassCache)
    m_vk->DestroyRenderPass(m_vk->device, rp, nullptr);
  m_vkRenderPassCache.clear();

  if (m_vkDescriptorPool != VK_NULL_HANDLE)
    m_vk->DestroyDescriptorPool(m_vk->device, m_vkDescriptorPool, nullptr);

  // Generations stay alive via bind group refs.
  m_currentDescriptorPool = nullptr;

  if (m_vkEmptyDSL != VK_NULL_HANDLE)
    m_vk->DestroyDescriptorSetLayout(m_vk->device, m_vkEmptyDSL, nullptr);

  if (m_vkCommandPool != VK_NULL_HANDLE)
    m_vk->DestroyCommandPool(m_vk->device, m_vkCommandPool, nullptr);

  if (m_vkProfilePool != VK_NULL_HANDLE)
    m_vk->DestroyQueryPool(m_vk->device, m_vkProfilePool, nullptr);
}

// ============================================================================
// ContextVulkan::Make
// ============================================================================

std::unique_ptr<ContextVulkan> ContextVulkan::Make(
    const rcp<rive::gpu::VulkanContext> vk)
{
  auto ctx = std::unique_ptr<ContextVulkan>(new ContextVulkan(vk));
  ctx->m_vkQueue = VK_NULL_HANDLE;
  ctx->m_vkQueueFamily = 0;

  // Pick D24S8 if the device supports it for both attachment and sampling;
  // else fall back to D32S8 (always supported per spec). Mirrors Dawn.
  {
    VkFormatProperties props{};
    ctx->m_vk->GetPhysicalDeviceFormatProperties(
        ctx->m_vk->physicalDevice,
        VK_FORMAT_D24_UNORM_S8_UINT,
        &props);
    constexpr VkFormatFeatureFlags
        kNeed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    ctx->m_vkDepth24Stencil8Format = ((props.optimalTilingFeatures & kNeed) ==
                                      kNeed)
                                         ? VK_FORMAT_D24_UNORM_S8_UINT
                                         : VK_FORMAT_D32_SFLOAT_S8_UINT;
  }

  // Command pool: reset-per-command-buffer for single-threaded use.
  VkCommandPoolCreateInfo poolCI{};
  poolCI.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  poolCI.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  poolCI.queueFamilyIndex = ctx->m_vkQueueFamily;
  ctx->m_vk->CreateCommandPool(
      ctx->m_vk->device,
      &poolCI,
      nullptr,
      &ctx->m_vkCommandPool);

  // Single reusable command buffer.
  VkCommandBufferAllocateInfo cbAI{};
  cbAI.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbAI.commandPool = ctx->m_vkCommandPool;
  cbAI.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbAI.commandBufferCount = 1;
  ctx->m_vk->AllocateCommandBuffers(
      ctx->m_vk->device,
      &cbAI,
      &ctx->m_vkCommandBuffer);

  // Descriptor pool: sized generously for per-frame allocation + reset.
  // 3 sets per draw × 256 draws per frame × 3 types = 2304 descriptors.
  VkDescriptorPoolSize poolSizes[3];
  poolSizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2048};
  poolSizes[1] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2048};
  poolSizes[2] = {VK_DESCRIPTOR_TYPE_SAMPLER, 2048};

  VkDescriptorPoolCreateInfo dpCI{};
  dpCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  dpCI.flags = 0; // No FREE_DESCRIPTOR_SET — we reset the whole pool.
  dpCI.maxSets = 768;
  dpCI.poolSizeCount = 3;
  dpCI.pPoolSizes = poolSizes;
  ctx->m_vk->CreateDescriptorPool(
      ctx->m_vk->device,
      &dpCI,
      nullptr,
      &ctx->m_vkDescriptorPool);

  // Frame fence — signaled after each endFrame() QueueSubmit, waited on
  // in the next beginFrame() (or the destructor) so we never destroy
  // resources the GPU is still using.  Created in the signaled state so
  // the first beginFrame() can wait without blocking.
  VkFenceCreateInfo fenceCI{};
  fenceCI.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  fenceCI.flags = VK_FENCE_CREATE_SIGNALED_BIT;
  ctx->m_vk
      ->CreateFence(ctx->m_vk->device, &fenceCI, nullptr, &ctx->m_vkFrameFence);

  // Populate features from physical device properties.
  VkPhysicalDeviceProperties props{};
  ctx->m_vk->GetPhysicalDeviceProperties(ctx->m_vk->physicalDevice, &props);
  // Seen on the Adreno 640's 502 driver and gone by the 830's 800. Qualcomm
  // numbers its own drivers in the minor field, Mesa numbers its in the major.
  ctx->m_vkResolvesAfterPass = props.vendorID ==
                                   gpu::vkutil::vendors::Qualcomm &&
                               VK_API_VERSION_MAJOR(props.driverVersion) == 0 &&
                               VK_API_VERSION_MINOR(props.driverVersion) < 800;
  // Only features the host enabled on the device, not what it supports.
  const gpu::VulkanFeatures& enabled = ctx->m_vk->features;

  Features& f = ctx->m_features;
  f.colorBufferFloat = true; // All Vulkan 1.1+ support rgba16f attachments.
  f.colorBufferHalfFloat = true;
  f.integerTextures = true;
  VkFormatProperties packedFloat{};
  ctx->m_vk->GetPhysicalDeviceFormatProperties(
      ctx->m_vk->physicalDevice,
      VK_FORMAT_B10G11R11_UFLOAT_PACK32,
      &packedFloat);
  constexpr VkFormatFeatureFlags
      kBlended = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                 VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
  f.colorBufferPackedFloat = (packedFloat.optimalTilingFeatures & kBlended) ==
                             kBlended;
  f.perTargetBlend = enabled.independentBlend;
  f.perTargetWriteMask = enabled.independentBlend;
  f.textureViewSampling = true;
  f.drawBaseInstance = true;
  f.depthBiasClamp = enabled.depthBiasClamp;
  f.depthClipControl = enabled.depthClamp;
  f.float32Filterable = true;
  for (VkFormat format :
       {VK_FORMAT_R32_SFLOAT,
        VK_FORMAT_R32G32_SFLOAT,
        VK_FORMAT_R32G32B32A32_SFLOAT})
  {
    VkFormatProperties filtered{};
    ctx->m_vk->GetPhysicalDeviceFormatProperties(
        ctx->m_vk->physicalDevice,
        format,
        &filtered);
    f.float32Filterable = f.float32Filterable &&
                          (filtered.optimalTilingFeatures &
                           VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) !=
                              0;
  }
  f.anisotropicFiltering = enabled.samplerAnisotropy;
  f.texture3D = true;
  // A slice is a 2D view of a 3D image, which the portability subset may lack.
  // PowerVR loads a slice's pixels from other slices before this driver build.
  constexpr uint32_t kPowerVRSliceLoadBuild = 6715691;
  f.depthSlice = !enabled.VK_KHR_portability_subset &&
                 (props.vendorID != gpu::vkutil::vendors::Imagination ||
                  props.driverVersion >= kPowerVRSliceLoadBuild);
  f.textureArrays = true;
  f.multiview = enabled.multiview;
  f.multisampledArrays = true;
  f.multisampledTextureRead = true;
  f.textureCopy = true;
  f.textureCopyPastLevelEdge = true;
  f.bufferReadback = true;
  f.textureReadback = true;
  // Both or neither: where they are on, a fragment shader may write a storage
  // buffer and a stage may bind WebGPU's eight.
  bool storage = enabled.fragmentStoresAndAtomics &&
                 props.limits.maxPerStageDescriptorStorageBuffers >= 8;
#ifdef RIVE_ANDROID
  // Drivers below 1.3 are unproven: an Adreno 640 on 1.1 crashed compiling a
  // vertex shader's arrayLength and drew a buffer a dispatch had half written.
  storage = storage && props.apiVersion >= VK_API_VERSION_1_3;
#endif
  if (storage)
  {
    f.computeShaders = true;
    f.storageBuffers = true;
    // Every storage format has to take a store, two of them only with the
    // extended formats.
    f.storageTextures = enabled.shaderStorageImageExtendedFormats;
    for (TextureFormat format : kStorageTextureFormats)
    {
      VkFormatProperties stored{};
      ctx->m_vk->GetPhysicalDeviceFormatProperties(
          ctx->m_vk->physicalDevice,
          ctx->vkFormatFor(format),
          &stored);
      if ((stored.optimalTilingFeatures &
           VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0)
      {
        f.storageTextures = false;
      }
    }
    f.storageTextureRead = f.storageTextures;
    fillDrawStageStorage(f);
    // Without the feature a first instance other than 0 is undefined, and
    // nothing can check one the GPU wrote.
    f.indirectDraw = enabled.drawIndirectFirstInstance;
    f.indirectDispatch = true;
    f.maxComputeWorkgroupSizeX = props.limits.maxComputeWorkGroupSize[0];
    f.maxComputeWorkgroupSizeY = props.limits.maxComputeWorkGroupSize[1];
    f.maxComputeWorkgroupSizeZ = props.limits.maxComputeWorkGroupSize[2];
    f.maxComputeInvocationsPerWorkgroup = props.limits
                                              .maxComputeWorkGroupInvocations;
    f.maxComputeWorkgroupStorageSize = props.limits.maxComputeSharedMemorySize;
    // WebGPU's default at most. Mali reports 0xffffffff, which no count is
    // past, so one the GPU wrote would never be refused.
    f.maxComputeWorkgroupsPerDimension = std::min(
        {65535u,
         props.limits.maxComputeWorkGroupCount[0],
         props.limits.maxComputeWorkGroupCount[1],
         props.limits.maxComputeWorkGroupCount[2]});
    clampComputeLimits(f);
  }
  // Compressed format support via format properties.
  f.bc = enabled.textureCompressionBC;
  f.etc2 = enabled.textureCompressionETC2;
  f.astc = enabled.textureCompressionASTC_LDR;
  f.maxColorAttachments = std::min(
      props.limits.maxColorAttachments,
      kMaxColorAttachments);
  f.maxTextureSize2D = props.limits.maxImageDimension2D;
  f.maxTextureSizeCube = props.limits.maxImageDimensionCube;
  f.maxTextureSize3D = props.limits.maxImageDimension3D;
  f.maxUniformBufferSize = static_cast<uint32_t>(
      props.limits.maxUniformBufferRange);
  // Never below the default so scripts stay portable to D3D11.
  f.minUniformBufferOffsetAlignment = std::max(
      f.minUniformBufferOffsetAlignment,
      static_cast<uint32_t>(props.limits.minUniformBufferOffsetAlignment));
  f.maxVertexAttributes = props.limits.maxVertexInputAttributes;
  f.maxSamplers = props.limits.maxPerStageDescriptorSamplers;
  // Every image is made sampled, so a shader has to read the count too.
  const VkSampleCountFlags
      sampleCounts = props.limits.framebufferColorSampleCounts &
                     props.limits.framebufferDepthSampleCounts &
                     props.limits.framebufferStencilSampleCounts &
                     props.limits.sampledImageColorSampleCounts &
                     props.limits.sampledImageDepthSampleCounts &
                     props.limits.sampledImageStencilSampleCounts;
  f.maxSamples = 1;
  for (uint32_t count : {8u, 4u, 2u})
  {
    if ((sampleCounts & count) != 0)
    {
      f.maxSamples = count;
      break;
    }
  }

  return ctx;
}

// ============================================================================
// Frame lifecycle
// ============================================================================

// Lazy-create a shared empty `VkDescriptorSetLayout`. Used to fill null
// slots in a pipeline's `pSetLayouts[]` when the user supplies a sparse
// `bindGroupLayouts[]` (e.g. `[NULL, layout1, layout2]` for a shader
// that only binds to groups 1 and 2). Vulkan VUID 06753 forbids
// VK_NULL_HANDLE in pSetLayouts without graphicsPipelineLibrary.
VkDescriptorSetLayout ContextVulkan::vkGetOrCreateEmptyDSL()
{
  if (m_vkEmptyDSL != VK_NULL_HANDLE)
    return m_vkEmptyDSL;
  VkDescriptorSetLayoutCreateInfo ci{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  ci.bindingCount = 0;
  ci.pBindings = nullptr;
  m_vk->CreateDescriptorSetLayout(m_vk->device, &ci, nullptr, &m_vkEmptyDSL);
  return m_vkEmptyDSL;
}

bool ContextVulkan::vkFirstUse(TextureView* view, uint32_t multiview)
{
  auto tex = lite_rtti_cast<TextureVulkan*>(view->texture());
  // A pass that is not multiview renders one layer, so only the base layer
  // gets contents.
  bool written = true;
  for (uint32_t i = 0; i < std::max(multiview, 1u); ++i)
  {
    written = tex->vkMarkWritten(view->baseMipLevel(), view->baseLayer() + i) &&
              written;
  }
  return !written;
}

static bool sameRange(
    const VkImageSubresourceRange& a,
    const VkImageSubresourceRange& b)
{
  return a.baseMipLevel == b.baseMipLevel && a.levelCount == b.levelCount &&
         a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount;
}

void ContextVulkan::vkMarkStored(const BindGroup& group)
{
  for (const BindGroup::TextureUse& use : group.textureUses())
  {
    if (!use.stored)
      continue;
    auto* texture = static_cast<TextureVulkan*>(
        const_cast<Texture*>(use.texture));
    for (uint32_t layer = 0; layer < use.layerCount; ++layer)
      texture->vkMarkWritten(use.baseMip, use.baseLayer + layer);
  }
}

void ContextVulkan::vkQueueTransitionToLayout(
    Texture* texture,
    const VkImageSubresourceRange& range,
    VkImageLayout newLayout)
{
  if (texture == nullptr)
    return;
  auto* vkTex = lite_rtti_cast<TextureVulkan*>(texture);
  if (vkTex == nullptr || vkTex->m_vkImage == VK_NULL_HANDLE)
    return;
  if (vkTex->m_vkLayout == newLayout)
    return;
  // De-dup against an existing pending entry for the same subresources.
  for (auto& existing : m_vkPendingInitialTransitions)
  {
    if (existing.texture.get() == texture && sameRange(existing.range, range))
    {
      existing.range.aspectMask |= range.aspectMask;
      existing.newLayout = newLayout;
      return;
    }
  }
  m_vkPendingInitialTransitions.push_back({ref_rcp(texture), range, newLayout});
}

// Stage flags + access masks compatible with `layout`. Mirrors Dawn's
// VulkanPipelineStage() in src/dawn/native/vulkan/UtilsVulkan.cpp.
static void pipelineStageAndAccessForLayout(
    VkImageLayout layout,
    VkPipelineStageFlags* outStages,
    VkAccessFlags* outAccess)
{
  switch (layout)
  {
    case VK_IMAGE_LAYOUT_UNDEFINED:
      *outStages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
      *outAccess = 0;
      return;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
      *outStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
      *outAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
      return;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
      *outStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
      *outAccess = VK_ACCESS_TRANSFER_READ_BIT;
      return;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
      *outStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      *outAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                   VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
      return;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
      *outStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      *outAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
      return;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
      *outStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                   VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      *outAccess = VK_ACCESS_SHADER_READ_BIT;
      return;
    default:
      // Conservative fallback (GENERAL, PRESENT_SRC_KHR, etc.).
      *outStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      *outAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      return;
  }
}

void ContextVulkan::vkZeroNewImages()
{
  // A new image waits here for its first layout.
  for (const auto& pt : m_vkPendingInitialTransitions)
  {
    auto* vkTex = lite_rtti_cast<TextureVulkan*>(pt.texture.get());
    if (vkTex != nullptr && vkTex->m_vkLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
        vkTex->m_vmaAllocation != VK_NULL_HANDLE && !vkQueuedUploadsFill(vkTex))
    {
      vkZeroNewImage(vkTex);
    }
  }
}

void ContextVulkan::vkFlushPendingInitialTransitions()
{
  if (m_vkPendingInitialTransitions.empty())
    return;
  vkZeroNewImages();

  std::vector<VkImageMemoryBarrier> barriers;
  barriers.reserve(m_vkPendingInitialTransitions.size());
  VkPipelineStageFlags srcStageAcc = 0;
  VkPipelineStageFlags dstStageAcc = 0;
  // Every entry in a batch leaves the layout the texture had before it, so
  // the tracker only moves after the loop.
  for (const auto& pt : m_vkPendingInitialTransitions)
  {
    auto* vkTex = lite_rtti_cast<TextureVulkan*>(pt.texture.get());
    if (vkTex == nullptr)
      continue;
    // Re-check current layout; a same-frame upload may have moved the
    // texture since this was queued.
    if (vkTex->m_vkLayout == pt.newLayout)
      continue;

    VkPipelineStageFlags srcStage, dstStage;
    VkAccessFlags srcAccess, dstAccess;
    pipelineStageAndAccessForLayout(vkTex->m_vkLayout, &srcStage, &srcAccess);
    pipelineStageAndAccessForLayout(pt.newLayout, &dstStage, &dstAccess);
    srcStageAcc |= srcStage;
    dstStageAcc |= dstStage;

    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = vkTex->m_vkLayout;
    b.newLayout = pt.newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = vkTex->m_vkImage;
    b.subresourceRange = pt.range;
    barriers.push_back(b);
  }
  for (const auto& pt : m_vkPendingInitialTransitions)
  {
    if (auto* vkTex = lite_rtti_cast<TextureVulkan*>(pt.texture.get()))
      vkTex->m_vkLayout = pt.newLayout;
  }
  if (!barriers.empty())
  {
    m_vk->CmdPipelineBarrier(
        m_vkCommandBuffer,
        srcStageAcc,
        dstStageAcc,
        0,
        0,
        nullptr,
        0,
        nullptr,
        static_cast<uint32_t>(barriers.size()),
        barriers.data());
  }
  m_vkPendingInitialTransitions.clear();
}

static uint32_t mipSize(uint32_t size, uint32_t mip)
{
  return std::max(1u, size >> mip);
}

bool ContextVulkan::vkQueuedUploadsFill(const Texture* texture) const
{
  const bool volume = texture->type() == TextureType::texture3D;
  const uint32_t mips = std::max(1u, texture->numMipmaps());
  const uint32_t layers = texture->arrayLayers();
  // A copy queued earlier reads the image before the uploads after it.
  const size_t end = m_vkPendingTextureCopies.empty()
                         ? m_vkPendingTextureUploads.size()
                         : m_vkPendingTextureCopies.front().uploadsBefore;
  std::vector<bool> whole(size_t(mips) * layers, false);
  size_t filled = 0;
  for (size_t i = 0; i < end; ++i)
  {
    const VkPendingTextureUpload& upload = m_vkPendingTextureUploads[i];
    const VkBufferImageCopy& region = upload.region;
    const uint32_t mip = region.imageSubresource.mipLevel;
    const uint32_t layer = region.imageSubresource.baseArrayLayer;
    if (upload.texture.get() != texture || mip >= mips || layer >= layers ||
        region.imageOffset.x != 0 || region.imageOffset.y != 0 ||
        region.imageOffset.z != 0 ||
        region.imageExtent.width != mipSize(texture->width(), mip) ||
        region.imageExtent.height != mipSize(texture->height(), mip) ||
        region.imageExtent.depth !=
            (volume ? mipSize(texture->depthOrArrayLayers(), mip) : 1))
    {
      continue;
    }
    const size_t at = size_t(layer) * mips + mip;
    filled += whole[at] ? 0 : 1;
    whole[at] = true;
  }
  return filled == whole.size();
}

void ContextVulkan::vkZeroNewImage(Texture* texture)
{
  auto* image = static_cast<TextureVulkan*>(texture);
  const VkImageSubresourceRange all{
      aspectsOf(image->format()),
      0,
      VK_REMAINING_MIP_LEVELS,
      0,
      VK_REMAINING_ARRAY_LAYERS};
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image->m_vkImage;
  barrier.subresourceRange = all;
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      1,
      &barrier);
  image->m_vkLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  if (all.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT)
  {
    const VkClearDepthStencilValue zero{};
    m_vk->CmdClearDepthStencilImage(
        m_vkCommandBuffer,
        image->m_vkImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &zero,
        1,
        &all);
    return;
  }
  if (textureFormatBytesPerTexel(image->format()) != 0)
  {
    const VkClearColorValue zero{};
    m_vk->CmdClearColorImage(
        m_vkCommandBuffer,
        image->m_vkImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &zero,
        1,
        &all);
    return;
  }
  // No clear takes a compressed image, so blocks of zeros are copied in. At
  // most 16 bytes a block of at least 4 by 4 texels.
  const bool volume = image->type() == TextureType::texture3D;
  BufferDesc zerosDesc;
  zerosDesc.usage = BufferUsage::upload;
  zerosDesc.size = (image->width() + 3) / 4 * ((image->height() + 3) / 4) * 16 *
                   (volume ? image->depthOrArrayLayers() : 1);
  rcp<Buffer> zeros = vkMakeBuffer(zerosDesc);
  if (zeros == nullptr)
    return;
  std::vector<VkBufferImageCopy> regions;
  const uint32_t layers = image->arrayLayers();
  for (uint32_t mip = 0; mip < std::max(1u, image->numMipmaps()); ++mip)
  {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
    region.imageExtent = {
        mipSize(image->width(), mip),
        mipSize(image->height(), mip),
        volume ? mipSize(image->depthOrArrayLayers(), mip) : 1};
    for (uint32_t layer = 0; layer < layers; ++layer)
    {
      region.imageSubresource.baseArrayLayer = layer;
      regions.push_back(region);
    }
  }
  m_vk->CmdCopyBufferToImage(
      m_vkCommandBuffer,
      static_cast<BufferVulkan*>(zeros.get())->current(),
      image->m_vkImage,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      static_cast<uint32_t>(regions.size()),
      regions.data());
}

static bool spansMeet(int32_t a, uint32_t aSize, int32_t b, uint32_t bSize)
{
  return a < b + static_cast<int32_t>(bSize) &&
         b < a + static_cast<int32_t>(aSize);
}

static bool regionsOverlap(
    const VkBufferImageCopy& a,
    const VkBufferImageCopy& b)
{
  return a.imageSubresource.mipLevel == b.imageSubresource.mipLevel &&
         a.imageSubresource.baseArrayLayer ==
             b.imageSubresource.baseArrayLayer &&
         spansMeet(
             a.imageOffset.x,
             a.imageExtent.width,
             b.imageOffset.x,
             b.imageExtent.width) &&
         spansMeet(
             a.imageOffset.y,
             a.imageExtent.height,
             b.imageOffset.y,
             b.imageExtent.height) &&
         spansMeet(
             a.imageOffset.z,
             a.imageExtent.depth,
             b.imageOffset.z,
             b.imageExtent.depth);
}

void ContextVulkan::vkQueuePendingTextureUpload(VkPendingTextureUpload pending)
{
  // No dedupe: uploads target sub-regions (offset, mipLevel, layer),
  // so multiple calls to the same texture are all meaningful.
  m_vkPendingTextureUploads.push_back(std::move(pending));
}

void ContextVulkan::vkFlushPendingTextureUploads()
{
  if (m_vkPendingTextureUploads.empty() && m_vkPendingTextureCopies.empty())
    return;
  // Caller contract: only invoked with a host-owned recording CB.
  assert(m_vkCmdBufRecording && m_vkCommandBuffer != VK_NULL_HANDLE);
  // Unless the uploads below write all of it. The layout changes queued
  // stay for after them, as a pass's attachment has to end in its own.
  vkZeroNewImages();
  size_t first = 0;
  for (const VkPendingTextureCopy& copy : m_vkPendingTextureCopies)
  {
    vkEncodeTextureUploads(first, copy.uploadsBefore);
    first = copy.uploadsBefore;
    vkEncodeTextureCopy(copy);
  }
  vkEncodeTextureUploads(first, m_vkPendingTextureUploads.size());
  // Dropping the rcps releases the staging buffers; GPUResource
  // purgatory keeps them alive until safeFrameNumber.
  m_vkPendingTextureUploads.clear();
  m_vkPendingTextureCopies.clear();
}

void ContextVulkan::vkEncodeTextureUploads(size_t first, size_t end)
{
  // Resolve the valid uploads and collect the distinct destination images.
  // Barriers batch per image (one to-transfer + one to-shader for the whole
  // flush) instead of two per upload, so an N-layer array texture costs 2
  // barriers, not 2N.
  struct DistinctTex
  {
    TextureVulkan* tex;
    VkImageLayout oldLayout;
    VkImageAspectFlags aspectMask;
  };
  std::vector<DistinctTex> distinct;
  struct ValidUpload
  {
    VkBuffer srcBuffer;
    VkImage dstImage;
    const VkBufferImageCopy* region;
  };
  std::vector<ValidUpload> uploads;
  uploads.reserve(end - first);
  for (size_t i = first; i < end; ++i)
  {
    auto& pu = m_vkPendingTextureUploads[i];
    auto* vkTex = lite_rtti_cast<TextureVulkan*>(pu.texture.get());
    auto* vkBuf = lite_rtti_cast<BufferVulkan*>(pu.stagingBuffer.get());
    // Texture or staging buffer torn down before flush. Skip silently.
    if (vkTex == nullptr || vkBuf == nullptr ||
        vkTex->m_vkImage == VK_NULL_HANDLE)
      continue;
    uploads.push_back({vkBuf->m_vkBuffer, vkTex->m_vkImage, &pu.region});
    bool found = false;
    for (auto& d : distinct)
    {
      if (d.tex == vkTex)
      {
        d.aspectMask |= pu.aspectMask;
        found = true;
        break;
      }
    }
    if (!found)
      distinct.push_back({vkTex, vkTex->m_vkLayout, pu.aspectMask});
  }
  if (uploads.empty())
    return;

  // 1) Transition every distinct image to TRANSFER_DST in one barrier. The
  // src scope comes from each image's tracked layout so the upload waits on
  // any prior use (attachment write, shader read) instead of racing it.
  std::vector<VkImageMemoryBarrier> toTransfer;
  toTransfer.reserve(distinct.size());
  VkPipelineStageFlags srcStageAcc = 0;
  for (auto& d : distinct)
  {
    VkPipelineStageFlags srcStage;
    VkAccessFlags srcAccess;
    pipelineStageAndAccessForLayout(d.oldLayout, &srcStage, &srcAccess);
    srcStageAcc |= srcStage;
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = d.oldLayout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = d.tex->m_vkImage;
    b.subresourceRange.aspectMask = d.aspectMask;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    toTransfer.push_back(b);
  }
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      srcStageAcc,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      static_cast<uint32_t>(toTransfer.size()),
      toTransfer.data());

  // 2) Copy each staged region. Only a barrier orders two that overlap.
  size_t unordered = 0;
  for (size_t i = 0; i < uploads.size(); ++i)
  {
    const ValidUpload& u = uploads[i];
    for (size_t j = unordered; j < i; ++j)
    {
      if (uploads[j].dstImage == u.dstImage &&
          regionsOverlap(*uploads[j].region, *u.region))
      {
        vkBarrierAfter(
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        unordered = i;
        break;
      }
    }
    m_vk->CmdCopyBufferToImage(
        m_vkCommandBuffer,
        u.srcBuffer,
        u.dstImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        u.region);
  }

  // 3) Transition every distinct image back to where it rests in one
  // barrier.
  VkPipelineStageFlags dstStage = 0;
  std::vector<VkImageMemoryBarrier> toShader = toTransfer;
  for (size_t i = 0; i < toShader.size(); ++i)
  {
    VkPipelineStageFlags stage;
    VkAccessFlags access;
    pipelineStageAndAccessForLayout(distinct[i].tex->vkRest(), &stage, &access);
    dstStage |= stage;
    VkImageMemoryBarrier& b = toShader[i];
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = access;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = distinct[i].tex->vkRest();
  }
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      dstStage,
      0,
      0,
      nullptr,
      0,
      nullptr,
      static_cast<uint32_t>(toShader.size()),
      toShader.data());
  for (auto& d : distinct)
    d.tex->m_vkLayout = d.tex->vkRest();
}

void ContextVulkan::vkEncodeTextureCopy(const VkPendingTextureCopy& copy)
{
  // A copy to a buffer has the one image.
  const bool toBuffer = copy.buffer != nullptr;
  const uint32_t imageCount = toBuffer ? 1 : 2;
  TextureVulkan* textures[] = {
      static_cast<TextureVulkan*>(copy.source.get()),
      static_cast<TextureVulkan*>(copy.destination.get())};
  const VkImageSubresourceLayers* sides[] = {
      toBuffer ? &copy.toBuffer.imageSubresource : &copy.region.srcSubresource,
      &copy.region.dstSubresource};
  const VkImageLayout copyLayouts[] = {
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
  // One never used has no layout to come back to.
  for (uint32_t i = 0; i < imageCount; ++i)
  {
    vkQueueTransitionToLayout(
        textures[i],
        {sides[0]->aspectMask,
         0,
         VK_REMAINING_MIP_LEVELS,
         0,
         VK_REMAINING_ARRAY_LAYERS},
        textures[i]->vkRest());
  }
  vkFlushPendingInitialTransitions();

  // Only the copied ranges move, since one texture may be both sides.
  VkImageMemoryBarrier barriers[2] = {};
  VkPipelineStageFlags restStages = 0;
  for (uint32_t i = 0; i < imageCount; ++i)
  {
    VkPipelineStageFlags stages;
    VkImageMemoryBarrier& b = barriers[i];
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pipelineStageAndAccessForLayout(
        textures[i]->m_vkLayout,
        &stages,
        &b.srcAccessMask);
    restStages |= stages;
    pipelineStageAndAccessForLayout(copyLayouts[i], &stages, &b.dstAccessMask);
    b.oldLayout = textures[i]->m_vkLayout;
    b.newLayout = copyLayouts[i];
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = textures[i]->m_vkImage;
    b.subresourceRange = {
        sides[i]->aspectMask,
        sides[i]->mipLevel,
        1,
        sides[i]->baseArrayLayer,
        textures[i]->type() == TextureType::texture3D
            ? VK_REMAINING_ARRAY_LAYERS
            : sides[i]->layerCount};
  }
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      restStages,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      imageCount,
      barriers);
  if (toBuffer)
  {
    // The buffer copies written before this one may fill the same bytes.
    vkEncodeStorageCopies(copy.storageCopiesBefore);
    m_vk->CmdCopyImageToBuffer(
        m_vkCommandBuffer,
        textures[0]->m_vkImage,
        copyLayouts[0],
        static_cast<BufferVulkan*>(copy.buffer.get())->current(),
        1,
        &copy.toBuffer);
    vkBarrierAfter(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT);
  }
  else
  {
    m_vk->CmdCopyImage(
        m_vkCommandBuffer,
        textures[0]->m_vkImage,
        copyLayouts[0],
        textures[1]->m_vkImage,
        copyLayouts[1],
        1,
        &copy.region);
  }
  for (VkImageMemoryBarrier& b : barriers)
  {
    std::swap(b.srcAccessMask, b.dstAccessMask);
    std::swap(b.oldLayout, b.newLayout);
  }
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      restStages,
      0,
      0,
      nullptr,
      0,
      nullptr,
      imageCount,
      barriers);
}

// z is a layer of an array or cube and an offset into a volume.
static void placeCopySide(
    const TextureCopySide& side,
    VkImageAspectFlags aspect,
    bool volume,
    uint32_t layers,
    VkImageSubresourceLayers* subresource,
    VkOffset3D* offset)
{
  *subresource =
      {aspect, side.mipLevel, volume ? 0 : side.z, volume ? 1 : layers};
  *offset = {
      static_cast<int32_t>(side.x),
      static_cast<int32_t>(side.y),
      static_cast<int32_t>(volume ? side.z : 0)};
}

bool ContextVulkan::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* from = static_cast<TextureVulkan*>(source.texture);
  auto* to = static_cast<TextureVulkan*>(destination.texture);
  // A borrowed image may lack the transfer usages, and its owner tracks its
  // layout.
  if (from->m_vkOreContext != this || to->m_vkOreContext != this ||
      from->m_vmaAllocation == VK_NULL_HANDLE ||
      to->m_vmaAllocation == VK_NULL_HANDLE)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  if (m_vkPassOpen)
  {
    *outError = "GPUTexture.copyTo: a texture cannot be copied while a pass "
                "is open";
    return false;
  }
  const bool fromVolume = from->type() == TextureType::texture3D;
  const bool toVolume = to->type() == TextureType::texture3D;
  const uint32_t layers = size.depthOrArrayLayers;
  const VkImageAspectFlags aspect = aspectsOf(from->format());
  VkImageCopy region{};
  placeCopySide(
      source,
      aspect,
      fromVolume,
      layers,
      &region.srcSubresource,
      &region.srcOffset);
  placeCopySide(
      destination,
      aspect,
      toVolume,
      layers,
      &region.dstSubresource,
      &region.dstOffset);
  // A compressed level's last block reaches past its texels, and the extent
  // is counted in the source's.
  region.extent = {
      std::min(
          size.width,
          std::max(1u, from->width() >> source.mipLevel) - source.x),
      std::min(
          size.height,
          std::max(1u, from->height() >> source.mipLevel) - source.y),
      fromVolume || toVolume ? layers : 1};
  for (uint32_t i = 0; i < region.dstSubresource.layerCount; ++i)
  {
    to->vkMarkWritten(
        destination.mipLevel,
        region.dstSubresource.baseArrayLayer + i);
  }
  VkPendingTextureCopy copy{};
  copy.source = ref_rcp(source.texture);
  copy.destination = ref_rcp(destination.texture);
  copy.region = region;
  copy.uploadsBefore = m_vkPendingTextureUploads.size();
  m_vkPendingTextureCopies.push_back(std::move(copy));
  if (m_vkCmdBufRecording)
    vkFlushPendingTextureUploads();
  return true;
}

bool ContextVulkan::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* from = static_cast<TextureVulkan*>(source.texture);
  // A borrowed image may lack the transfer usage, and its owner tracks its
  // layout.
  if (from->m_vkOreContext != this || from->m_vmaAllocation == VK_NULL_HANDLE ||
      static_cast<BufferVulkan*>(destination)->m_context != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  if (m_vkPassOpen)
  {
    *outError = "GPUTexture.copyToBuffer: a texture cannot be copied while a "
                "pass is open";
    return false;
  }
  const bool volume = from->type() == TextureType::texture3D;
  VkPendingTextureCopy copy{};
  copy.source = ref_rcp(source.texture);
  copy.buffer = ref_rcp(destination);
  copy.uploadsBefore = m_vkPendingTextureUploads.size();
  copy.storageCopiesBefore = m_vkPendingStorageCopies.size();
  // Vulkan counts a row in texels, and zeros are tight as in WebGPU.
  copy.toBuffer.bufferOffset = layout.offset;
  copy.toBuffer.bufferRowLength = layout.bytesPerRow /
                                  textureFormatBytesPerTexel(from->format());
  copy.toBuffer.bufferImageHeight = layout.rowsPerImage;
  placeCopySide(
      source,
      VK_IMAGE_ASPECT_COLOR_BIT,
      volume,
      size.depthOrArrayLayers,
      &copy.toBuffer.imageSubresource,
      &copy.toBuffer.imageOffset);
  copy.toBuffer.imageExtent = {
      size.width,
      size.height,
      volume ? size.depthOrArrayLayers : 1};
  m_vkPendingTextureCopies.push_back(std::move(copy));
  if (m_vkCmdBufRecording)
    vkFlushPendingTextureUploads();
  return true;
}

bool ContextVulkan::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  if (static_cast<BufferVulkan*>(source)->m_context != this ||
      static_cast<BufferVulkan*>(destination)->m_context != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  // A copy here would land inside the open pass, or ahead of one still
  // recording.
  if (m_vkPassOpen || hasOpenPasses())
  {
    *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
                "open";
    return false;
  }
  m_vkPendingStorageCopies.push_back(
      {ref_rcp(source),
       ref_rcp(destination),
       sourceOffset,
       destinationOffset,
       size});
  if (m_vkCmdBufRecording)
    vkFlushPendingStorageCopies();
  return true;
}

bool ContextVulkan::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  if (static_cast<BufferVulkan*>(buffer)->m_context != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  // With nothing queued, the last frame begun holds every copy before this.
  const bool framed = m_vkCmdBufRecording ||
                      (m_vkPendingStorageCopies.empty() &&
                       m_vkPendingTextureCopies.empty());
  m_vkWaitingReads.push_back(
      {ref_rcp(buffer),
       offset,
       size,
       read,
       framed ? m_manager->currentFrameNumber() : kVkNoFrame});
  return true;
}

void ContextVulkan::vkSettleReads()
{
  const uint64_t safe = m_manager->safeFrameNumber();
  size_t kept = 0;
  for (VkWaitingRead& waiting : m_vkWaitingReads)
  {
    if (waiting.frame == kVkNoFrame || waiting.frame > safe)
    {
      // Moved onto itself when nothing ahead of it has settled.
      if (&m_vkWaitingReads[kept] != &waiting)
        m_vkWaitingReads[kept] = std::move(waiting);
      ++kept;
      continue;
    }
    auto* from = static_cast<BufferVulkan*>(waiting.buffer.get());
    vmaInvalidateAllocation(
        m_vk->allocator(),
        from->m_vmaAllocation,
        waiting.offset,
        waiting.size);
    waiting.read->finish(
        static_cast<const uint8_t*>(from->m_vkMappedPtr) + waiting.offset,
        waiting.size);
  }
  m_vkWaitingReads.resize(kept);
}

void ContextVulkan::earlierFramesSubmitted() { vkSettleReads(); }

void ContextVulkan::beginFrame(const FrameDescriptor& desc)
{
  assert(desc.externalCommandBuffer != VK_NULL_HANDLE);

  m_manager->advanceFrameNumber(desc.currentFrameNumber, desc.safeFrameNumber);
  vkSettleReads();
  // This frame takes the copies queued with none open.
  for (VkWaitingRead& waiting : m_vkWaitingReads)
  {
    if (waiting.frame == kVkNoFrame)
      waiting.frame = desc.currentFrameNumber;
  }

  m_vk->ResetDescriptorPool(m_vk->device, m_vkDescriptorPool, 0);

  m_vkCommandBuffer = static_cast<VkCommandBuffer>(desc.externalCommandBuffer);
  m_vkCmdBufRecording = true;
  m_vkPassOpen = false;

  m_vkProfileSlot = kVkProfileSlots;
  if (gpuProfiling())
  {
    vkBeginProfileFrame(desc);
  }
  else
  {
    // Frames left pending or totals left unreported when profiling stops
    // would publish stale rows once it resumes.
    for (VkProfileSlot& slot : m_vkProfileSlots)
    {
      slot.pending = false;
    }
    m_gpuProfileTotals.clear();
    m_gpuProfileFrames = 0;
  }

  // Drain pre-frame deferred work onto the host's CB.
  vkFlushPendingTextureUploads();
  vkFlushPendingInitialTransitions();
  vkFlushPendingStorageCopies();
  vkSyncRiveTextures();
}

bool ContextVulkan::vkCreateProfilePool()
{
  if (!m_vk->physicalDeviceProperties.limits.timestampComputeAndGraphics)
  {
    return false;
  }
  uint32_t familyCount = 0;
  m_vk->GetPhysicalDeviceQueueFamilyProperties(
      m_vk->physicalDevice,
      &familyCount,
      nullptr);
  std::vector<VkQueueFamilyProperties> families(familyCount);
  m_vk->GetPhysicalDeviceQueueFamilyProperties(
      m_vk->physicalDevice,
      &familyCount,
      families.data());
  if (m_vkQueueFamily >= familyCount)
  {
    return false;
  }
  const uint32_t validBits = families[m_vkQueueFamily].timestampValidBits;
  if (validBits == 0)
  {
    return false;
  }
  m_vkTimestampMask = validBits >= 64 ? UINT64_MAX
                                      : (uint64_t(1) << validBits) - 1;
  VkQueryPoolCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = kVkProfileSlots * kVkProfilePassesPerSlot * 2;
  if (m_vk->CreateQueryPool(m_vk->device, &info, nullptr, &m_vkProfilePool) !=
      VK_SUCCESS)
  {
    m_vkProfilePool = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

void ContextVulkan::vkBeginProfileFrame(const FrameDescriptor& desc)
{
  if (m_vkProfilePool == VK_NULL_HANDLE)
  {
    if (m_vkProfileUnavailable)
    {
      return;
    }
    if (!vkCreateProfilePool())
    {
      m_vkProfileUnavailable = true;
      fprintf(
          stderr,
          "[ore gpu] this device cannot time passes, so no profile "
          "will print\n");
      return;
    }
  }
  for (uint32_t i = 0; i < kVkProfileSlots; ++i)
  {
    if (m_vkProfileSlots[i].pending &&
        m_vkProfileSlots[i].frameNumber <= desc.safeFrameNumber)
    {
      vkResolveProfileSlot(i);
    }
  }
  const uint32_t index = static_cast<uint32_t>(
      desc.currentFrameNumber % kVkProfileSlots);
  VkProfileSlot& slot = m_vkProfileSlots[index];
  if (slot.pending)
  {
    // A host frame can open more than one of ours, which share its slot.
    if (slot.frameNumber == desc.currentFrameNumber)
    {
      m_vkProfileSlot = index;
    }
    return;
  }
  slot.frameNumber = desc.currentFrameNumber;
  slot.tag = gpuProfileTag();
  slot.pending = true;
  slot.labels.clear();
  m_vkProfileSlot = index;
  m_vk->CmdResetQueryPool(
      m_vkCommandBuffer,
      m_vkProfilePool,
      index * kVkProfilePassesPerSlot * 2,
      kVkProfilePassesPerSlot * 2);
}

void ContextVulkan::flushGpuPassTimings()
{
  // Long enough for frames in flight, short enough if one never ran.
  const auto until = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(250);
  for (uint32_t i = 0; i < kVkProfileSlots; ++i)
  {
    if (m_vkProfileSlots[i].pending)
    {
      vkResolveProfileSlot(i, &until);
    }
  }
}

void ContextVulkan::vkResolveProfileSlot(
    uint32_t index,
    const std::chrono::steady_clock::time_point* until)
{
  VkProfileSlot& slot = m_vkProfileSlots[index];
  slot.pending = false;
  const double period = m_vk->physicalDeviceProperties.limits.timestampPeriod *
                        1e-6;
  std::vector<GpuPassTiming> rows;
  rows.reserve(slot.labels.size());
  for (uint32_t i = 0; i < slot.labels.size(); ++i)
  {
    uint64_t stamps[2] = {};
    auto read = [&] {
      return m_vk->GetQueryPoolResults(
          m_vk->device,
          m_vkProfilePool,
          (index * kVkProfilePassesPerSlot + i) * 2,
          2,
          sizeof(stamps),
          stamps,
          sizeof(stamps[0]),
          VK_QUERY_RESULT_64_BIT);
    };
    VkResult result = read();
    while (result == VK_NOT_READY && until != nullptr &&
           std::chrono::steady_clock::now() < *until)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      result = read();
    }
    if (result != VK_SUCCESS)
    {
      continue;
    }
    // Masked so a counter that wrapped between the stamps stays small.
    const uint64_t ticks = (stamps[1] - stamps[0]) & m_vkTimestampMask;
    rows.push_back(
        {std::move(slot.labels[i]), static_cast<double>(ticks) * period});
  }
  publishGpuPassTimings(rows, slot.tag);
}

void ContextVulkan::vkEndProfilePass(uint32_t query)
{
  if (query != UINT32_MAX)
  {
    m_vk->CmdWriteTimestamp(
        m_vkCommandBuffer,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        m_vkProfilePool,
        query + 1);
  }
}

uint32_t ContextVulkan::vkBeginProfilePass(std::string label)
{
  if (m_vkProfileSlot == kVkProfileSlots)
  {
    return UINT32_MAX;
  }
  VkProfileSlot& slot = m_vkProfileSlots[m_vkProfileSlot];
  if (slot.labels.size() >= kVkProfilePassesPerSlot)
  {
    if (!m_vkProfileOverflowWarned)
    {
      m_vkProfileOverflowWarned = true;
      fprintf(
          stderr,
          "[ore gpu] passes past %u in a frame go unmeasured\n",
          kVkProfilePassesPerSlot);
    }
    return UINT32_MAX;
  }
  const uint32_t query = (m_vkProfileSlot * kVkProfilePassesPerSlot +
                          static_cast<uint32_t>(slot.labels.size())) *
                         2;
  slot.labels.push_back(std::move(label));
  m_vk->CmdWriteTimestamp(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      m_vkProfilePool,
      query);
  return query;
}

constexpr VkPipelineStageFlags
    kVkOreReadStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

static void prepareForOreRead(
    gpu::vkutil::Texture2D* texture,
    VkCommandBuffer commandBuffer)
{
  texture->prepareForShaderRead(commandBuffer, kVkOreReadStages);
}

// Rive's own barrier helper no-ops once its tracker already says shader read.
void ContextVulkan::vkSyncRiveTextures()
{
  constexpr gpu::vkutil::ImageAccess kRead = {
      kVkOreReadStages,
      VK_ACCESS_SHADER_READ_BIT,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
  };
  for (TextureVulkan* tex : m_vkRiveWrapped)
  {
    if (tex->m_vkRiveTexture != nullptr)
    {
      prepareForOreRead(tex->m_vkRiveTexture.get(), m_vkCommandBuffer);
      continue;
    }
    if (tex->m_vkRiveTarget->targetLastAccess() != kRead)
    {
      tex->m_vkRiveTarget->accessTargetImage(m_vkCommandBuffer, kRead);
    }
    tex->m_vkLayout = kRead.layout;
  }
}

void ContextVulkan::waitForGPU() {}

// The host ends its command buffer after this, so what comes before the next
// frame waits for that one.
void ContextVulkan::endFrame() { m_vkCmdBufRecording = false; }

// ============================================================================
// getOrCreateRenderPass
// ============================================================================

VkRenderPass ContextVulkan::getOrCreateRenderPass(const VKRenderPassKey& key)
{
  // Linear scan — cache is typically <10 entries.
  for (auto& [k, rp] : m_vkRenderPassCache)
  {
    if (k == key)
      return rp;
  }

  // Build attachment descriptions. Layout: [color × N][resolve × N_resolve]
  // [depth?]. Resolve attachments are interleaved after the colors so the
  // subpass's `pResolveAttachments` array indexes into a contiguous range.
  // 4 color, 4 resolve, 1 depth and 1 density map.
  constexpr uint32_t kMaxAttachments = 10;
  VkAttachmentDescription attachments[kMaxAttachments]{};
  VkAttachmentReference colorRefs[4]{};
  VkAttachmentReference resolveRefs[4]{};
  VkAttachmentReference depthRef{};
  uint32_t attachIdx = 0;
  bool anyResolve = false;

  for (uint32_t i = 0; i < key.colorCount; ++i)
  {
    VkAttachmentDescription& a = attachments[attachIdx];
    a.format = vkFormatFor(key.colorFormats[i]);
    a.samples = static_cast<VkSampleCountFlagBits>(key.sampleCount);
    a.loadOp = oreLoadOpToVk(key.colorLoadOps[i]);
    a.storeOp = oreStoreOpToVk(key.colorStoreOps[i]);
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    // For loadOp=load, beginRenderPass queues a transition to
    // COLOR_ATTACHMENT_OPTIMAL (see vkQueueTransitionToLayout call near
    // m_vkColorTextures assignment), so the renderpass must declare the
    // matching initialLayout. finalLayout is the same, so subsequent
    // loadOp=load passes don't need re-transition (lazy / Dawn-style).
    a.initialLayout = (key.colorLoadOps[i] == LoadOp::load ||
                       key.colorKeepsLayout[i])
                          ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                          : VK_IMAGE_LAYOUT_UNDEFINED;
    a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    colorRefs[i].attachment = attachIdx;
    colorRefs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ++attachIdx;
    anyResolve = anyResolve || key.colorHasResolve[i];
  }

  // Resolve attachments (single-sample). Must be in the same order as
  // colorRefs; an `attachment = VK_ATTACHMENT_UNUSED` entry signals
  // "this color attachment has no resolve target." Vulkan requires the
  // resolve and color attachment to share format and aspect.
  if (anyResolve)
  {
    for (uint32_t i = 0; i < key.colorCount; ++i)
    {
      if (!key.colorHasResolve[i])
      {
        resolveRefs[i].attachment = VK_ATTACHMENT_UNUSED;
        resolveRefs[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
        continue;
      }
      VkAttachmentDescription& a = attachments[attachIdx];
      a.format = vkFormatFor(key.colorFormats[i]);
      a.samples = VK_SAMPLE_COUNT_1_BIT;
      a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      // Stay in COLOR_ATTACHMENT_OPTIMAL like the color attachments.
      // finish() transitions to SHADER_READ_ONLY with an explicit
      // barrier and hands the layout off to Rive's tracker.
      a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

      resolveRefs[i].attachment = attachIdx;
      resolveRefs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      ++attachIdx;
    }
  }

  bool hasDepthAttach = false;
  if (key.hasDepth)
  {
    VkAttachmentDescription& a = attachments[attachIdx];
    a.format = vkFormatFor(key.depthFormat);
    a.samples = static_cast<VkSampleCountFlagBits>(key.sampleCount);
    a.loadOp = oreLoadOpToVk(key.depthLoadOp);
    a.storeOp = oreStoreOpToVk(key.depthStoreOp);
    a.stencilLoadOp = oreLoadOpToVk(key.stencilLoadOp);
    a.stencilStoreOp = oreStoreOpToVk(key.stencilStoreOp);
    a.initialLayout = (key.depthLoadOp == LoadOp::load ||
                       key.stencilLoadOp == LoadOp::load)
                          ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                          : VK_IMAGE_LAYOUT_UNDEFINED;
    a.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    depthRef.attachment = attachIdx;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    ++attachIdx;
    hasDepthAttach = true;
  }

  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = key.colorCount;
  subpass.pColorAttachments = colorRefs;
  subpass.pResolveAttachments = anyResolve ? resolveRefs : nullptr;
  subpass.pDepthStencilAttachment = hasDepthAttach ? &depthRef : nullptr;

  // Subpass dependency: ensure the render pass waits for prior renders before
  // writing to attachments, and makes writes visible before subsequent reads.
  VkSubpassDependency deps[2]{};
  deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
  deps[0].dstSubpass = 0;
  // A prior frame may still be sampling or copying these attachments when
  // this pass clears them.
  deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT;
  deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  deps[0].srcAccessMask = 0;
  deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

  deps[1].srcSubpass = 0;
  deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
  deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  // Include VERTEX_SHADER so a subsequent pass that samples this
  // attachment from a vertex shader (legal in WGSL) sees the writes
  // with proper visibility. Fragment is the common case; vertex is
  // near-free insurance. Not covered: compute, transfer — those
  // consumers must emit their own barrier.
  deps[1].dstStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

  VkRenderPassCreateInfo rpCI{};
  rpCI.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  VkRenderPassFragmentDensityMapCreateInfoEXT densityMapCI{};
  densityMapCI.sType =
      VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_CREATE_INFO_EXT;
  if (key.densityMap)
  {
    // The host's, which it leaves ready to be read.
    VkAttachmentDescription& a = attachments[attachIdx];
    a.format = VK_FORMAT_R8G8_UNORM;
    a.samples = VK_SAMPLE_COUNT_1_BIT;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.initialLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
    a.finalLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
    densityMapCI.fragmentDensityMapAttachment = {
        attachIdx,
        VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT};
    ++attachIdx;
    rpCI.pNext = &densityMapCI;
  }
  const uint32_t viewMask = (1u << std::min(key.multiview, kMultiviewViews)) -
                            1;
  VkRenderPassMultiviewCreateInfo multiviewCI{};
  multiviewCI.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO;
  multiviewCI.subpassCount = 1;
  multiviewCI.pViewMasks = &viewMask;
  multiviewCI.correlationMaskCount = 1;
  multiviewCI.pCorrelationMasks = &viewMask;
  if (key.multiview != 0)
  {
    multiviewCI.pNext = rpCI.pNext;
    rpCI.pNext = &multiviewCI;
  }
  rpCI.attachmentCount = attachIdx;
  rpCI.pAttachments = attachments;
  rpCI.subpassCount = 1;
  rpCI.pSubpasses = &subpass;
  rpCI.dependencyCount = 2;
  rpCI.pDependencies = deps;

  VkRenderPass rp = VK_NULL_HANDLE;
  m_vk->CreateRenderPass(m_vk->device, &rpCI, nullptr, &rp);

  m_vkRenderPassCache.emplace_back(key, rp);
  return rp;
}

// ============================================================================
// makeBuffer
// ============================================================================

rcp<Buffer> ContextVulkan::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  return vkMakeBuffer(desc);
}

rcp<Buffer> ContextVulkan::vkMakeBuffer(const BufferDesc& desc)
{
  auto buffer = rcp<BufferVulkan>(
      new BufferVulkan(m_manager, desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;
  buffer->m_vkDevice = m_vk->device;
  buffer->m_vk = m_vk;
  buffer->m_context = this;

  VkBufferUsageFlags usage = 0;
  switch (desc.usage)
  {
    case BufferUsage::vertex:
      usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
      break;
    case BufferUsage::index:
      usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
      break;
    case BufferUsage::uniform:
      usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
      break;
    case BufferUsage::upload:
      usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      break;
    case BufferUsage::storage:
    case BufferUsage::indirect:
    case BufferUsage::readback:
      usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      break;
  }
  // From the whole set, whichever usage the desc names first.
  if (buffer->hasUsage(BufferUsage::storage))
    usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  if (buffer->hasUsage(BufferUsage::indirect))
    usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
  if (buffer->hasUsage(BufferUsage::vertex))
    usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  if (buffer->hasUsage(BufferUsage::index))
    usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  // copyBufferToBuffer reads either, and an indirect dispatch copies its
  // counts out to bound them.
  if (buffer->gpuOwned())
    usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

  // Remembered so the buffer can allocate matching backings when it orphans
  // on an update after bind. See BufferVulkan::acquireFreshBacking.
  buffer->m_vkUsage = usage;

  VkBufferCreateInfo bufCI{};
  bufCI.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufCI.size = desc.size;
  bufCI.usage = usage;

  // Host visible and persistently mapped so CPU writes go direct, no staging.
  VmaAllocationCreateInfo allocCI{};
  allocCI.usage = desc.usage == BufferUsage::readback
                      ? VMA_MEMORY_USAGE_GPU_TO_CPU
                      : VMA_MEMORY_USAGE_CPU_TO_GPU;
  allocCI.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

  VmaAllocationInfo allocInfo{};
  if (vmaCreateBuffer(
          m_vk->allocator(),
          &bufCI,
          &allocCI,
          &buffer->m_vkBuffer,
          &buffer->m_vmaAllocation,
          &allocInfo) != VK_SUCCESS)
    return nullptr; // Allocation failed.
  buffer->m_vkMappedPtr = allocInfo.pMappedData;

  if (desc.data != nullptr)
  {
    memcpy(buffer->m_vkMappedPtr, desc.data, desc.size);
    buffer->noteWritten(desc.size);
  }
  else
  {
    // A shader may read it before anything writes it, and Metal's is zeroed.
    memset(buffer->m_vkMappedPtr, 0, desc.size);
  }
  // The memory may not be coherent.
  vmaFlushAllocation(
      m_vk->allocator(),
      buffer->m_vmaAllocation,
      0,
      VK_WHOLE_SIZE);

  // Seed the backing pool with this first allocation, mirrored above. The
  // pool stays at one backing unless the buffer is updated after being bound.
  buffer->m_pool.push_back(
      {buffer->m_vkBuffer, buffer->m_vmaAllocation, buffer->m_vkMappedPtr, 0});

  return buffer;
}

void ContextVulkan::writeStorageBuffer(
    BufferVulkan* buffer,
    const void* data,
    uint32_t size,
    uint32_t offset)
{
  if (size == 0)
    return;
  // A copy here would land inside the open pass, or ahead of one still
  // recording.
  if (m_vkPassOpen || hasOpenPasses())
  {
    setLastError("GPUBuffer.update: a storage buffer cannot be updated while a "
                 "pass is open");
    return;
  }
  BufferDesc stagingDesc;
  stagingDesc.usage = BufferUsage::upload;
  stagingDesc.size = size;
  stagingDesc.data = data;
  rcp<Buffer> staging = makeBuffer(stagingDesc);
  if (staging == nullptr)
  {
    setLastError("GPUBuffer.update: Vulkan could not allocate %u bytes", size);
    return;
  }
  m_vkPendingStorageCopies.push_back(
      {std::move(staging), ref_rcp(buffer), 0, offset, size});
  if (m_vkCmdBufRecording)
    vkFlushPendingStorageCopies();
}

void ContextVulkan::vkEncodeStorageCopies(size_t end)
{
  for (; m_vkStorageCopiesEncoded < end; ++m_vkStorageCopiesEncoded)
  {
    const VkPendingStorageCopy&
        copy = m_vkPendingStorageCopies[m_vkStorageCopiesEncoded];
    VkBufferCopy region{};
    region.srcOffset = copy.sourceOffset;
    region.dstOffset = copy.offset;
    region.size = copy.size;
    m_vk->CmdCopyBuffer(
        m_vkCommandBuffer,
        static_cast<BufferVulkan*>(copy.source.get())->current(),
        static_cast<BufferVulkan*>(copy.buffer.get())->current(),
        1,
        &region);
    // After each, since two may write the same bytes.
    vkBarrierAfter(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT);
  }
}

void ContextVulkan::vkFlushPendingStorageCopies()
{
  vkEncodeStorageCopies(m_vkPendingStorageCopies.size());
  // Dropping the staging buffers leaves them to the purgatory, which keeps
  // them until the frame that copies from them is done.
  m_vkPendingStorageCopies.clear();
  m_vkStorageCopiesEncoded = 0;
}

void ContextVulkan::vkBarrierAfter(
    VkPipelineStageFlags stages,
    VkAccessFlags access)
{
  VkMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  barrier.srcAccessMask = access;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT |
                          VK_ACCESS_SHADER_WRITE_BIT |
                          VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT |
                          VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                          VK_ACCESS_INDEX_READ_BIT;
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      stages,
      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
          VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
          VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
      0,
      1,
      &barrier,
      0,
      nullptr,
      0,
      nullptr);
}

// ============================================================================
// makeTexture
// ============================================================================

rcp<Texture> ContextVulkan::makeTexture(const TextureDesc& desc)
{
  auto texture = rcp<TextureVulkan>(new TextureVulkan(m_manager, desc));
  texture->m_vkDevice = m_vk->device;
  texture->m_vk = m_vk;
  texture->m_vkOreContext = this;

  VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (desc.renderTarget)
  {
    bool isDS = isDepthStencilFormatLocal(desc.format);
    usage |= isDS ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                  : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  }
  if (desc.storageBinding)
    usage |= VK_IMAGE_USAGE_STORAGE_BIT;

  VkImageType imageType = VK_IMAGE_TYPE_2D;
  VkImageCreateFlags createFlags = 0;
  uint32_t arrayLayers = desc.depthOrArrayLayers;
  uint32_t depth = 1;

  switch (desc.type)
  {
    case TextureType::texture2D:
      imageType = VK_IMAGE_TYPE_2D;
      arrayLayers = 1;
      break;
    case TextureType::cube:
      imageType = VK_IMAGE_TYPE_2D;
      createFlags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
      arrayLayers = 6;
      break;
    case TextureType::texture3D:
      imageType = VK_IMAGE_TYPE_3D;
      arrayLayers = 1;
      depth = desc.depthOrArrayLayers;
      // A pass renders into a slice through a 2D view.
      if (desc.renderTarget && m_features.depthSlice)
        createFlags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
      break;
    case TextureType::array2D:
      imageType = VK_IMAGE_TYPE_2D;
      break;
  }

  VkImageCreateInfo imgCI{};
  imgCI.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  imgCI.flags = createFlags;
  imgCI.imageType = imageType;
  imgCI.format = vkFormatFor(desc.format);
  imgCI.extent = {desc.width, desc.height, depth};
  imgCI.mipLevels = desc.numMipmaps > 0 ? desc.numMipmaps : 1;
  imgCI.arrayLayers = arrayLayers;
  imgCI.samples = static_cast<VkSampleCountFlagBits>(desc.sampleCount);
  imgCI.tiling = VK_IMAGE_TILING_OPTIMAL;
  imgCI.usage = usage;
  imgCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  VmaAllocationCreateInfo allocCI{};
  allocCI.usage = VMA_MEMORY_USAGE_GPU_ONLY;

  if (vmaCreateImage(
          m_vk->allocator(),
          &imgCI,
          &allocCI,
          &texture->m_vkImage,
          &texture->m_vmaAllocation,
          nullptr) != VK_SUCCESS)
  {
    setLastError("GPUTexture.new: the device could not create the image");
    return nullptr;
  }
  texture->m_vkLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // Whole, and before any pass sees it: the one tracked layout cannot say
  // which mips and layers a later use has reached.
  vkQueueTransitionToLayout(
      texture.get(),
      {aspectsOf(desc.format),
       0,
       VK_REMAINING_MIP_LEVELS,
       0,
       VK_REMAINING_ARRAY_LAYERS},
      texture->vkRest());

  return texture;
}

// ============================================================================
// makeTextureView
// ============================================================================

rcp<TextureView> ContextVulkan::makeTextureViewImpl(const TextureViewDesc& desc)
{
  TextureVulkan* tex = lite_rtti_cast<TextureVulkan*>(desc.texture);
  if (!tex)
    return nullptr;
  auto view = rcp<TextureViewVulkan>(
      new TextureViewVulkan(m_manager, ref_rcp(tex), desc));
  view->m_vkDevice = m_vk->device;

  VkImageAspectFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  switch (desc.aspect)
  {
    case TextureAspect::all:
      aspectMask = isDepthStencilFormatLocal(tex->format())
                       ? (VK_IMAGE_ASPECT_DEPTH_BIT |
                          (hasStencilLocal(tex->format())
                               ? VK_IMAGE_ASPECT_STENCIL_BIT
                               : 0u))
                       : VK_IMAGE_ASPECT_COLOR_BIT;
      break;
    case TextureAspect::depthOnly:
      aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      break;
    case TextureAspect::stencilOnly:
      aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      break;
  }

  VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
  switch (desc.dimension)
  {
    case TextureViewDimension::texture2D:
      viewType = VK_IMAGE_VIEW_TYPE_2D;
      break;
    case TextureViewDimension::cube:
      viewType = VK_IMAGE_VIEW_TYPE_CUBE;
      break;
    case TextureViewDimension::texture3D:
      viewType = VK_IMAGE_VIEW_TYPE_3D;
      break;
    case TextureViewDimension::array2D:
      viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      break;
    case TextureViewDimension::cubeArray:
      viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
      break;
  }

  VkImageViewCreateInfo viewCI{};
  viewCI.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewCI.image = tex->m_vkImage;
  viewCI.viewType = viewType;
  viewCI.format = vkFormatFor(tex->format());
  viewCI.subresourceRange.aspectMask = aspectMask;
  viewCI.subresourceRange.baseMipLevel = desc.baseMipLevel;
  viewCI.subresourceRange.levelCount = desc.mipCount;
  viewCI.subresourceRange.baseArrayLayer = desc.baseLayer;
  viewCI.subresourceRange.layerCount = desc.layerCount;

  if (m_vk->CreateImageView(
          m_vk->device,
          &viewCI,
          nullptr,
          &view->m_vkImageView) != VK_SUCCESS)
  {
    setLastError("GPUTexture.view: vkCreateImageView failed");
    return nullptr;
  }
  view->m_vkDestroyImageView = m_vk->DestroyImageView;

  return view;
}

VkImageView ContextVulkan::vkSliceView(TextureViewVulkan* view, uint32_t slice)
{
  auto& sliceViews = view->m_vkSliceViews;
  if (sliceViews.size() <= slice)
    sliceViews.resize(slice + 1, VK_NULL_HANDLE);
  if (sliceViews[slice] == VK_NULL_HANDLE)
  {
    auto* tex = static_cast<TextureVulkan*>(view->texture());
    VkImageViewCreateInfo viewCI{};
    viewCI.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewCI.image = tex->m_vkImage;
    viewCI.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewCI.format = vkFormatFor(tex->format());
    viewCI.subresourceRange =
        {VK_IMAGE_ASPECT_COLOR_BIT, view->baseMipLevel(), 1, slice, 1};
    // A 2D view of a 3D image can only be attached, whatever else the image
    // is used for.
    VkImageViewUsageCreateInfo usage{};
    usage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
    usage.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    viewCI.pNext = &usage;
    if (m_vk->CreateImageView(
            m_vk->device,
            &viewCI,
            nullptr,
            &sliceViews[slice]) != VK_SUCCESS)
    {
      sliceViews[slice] = VK_NULL_HANDLE;
    }
  }
  return sliceViews[slice];
}

// ============================================================================
// makeSampler
// ============================================================================

rcp<Sampler> ContextVulkan::makeSampler(const SamplerDesc& desc)
{
  auto sampler = rcp<SamplerVulkan>(new SamplerVulkan(m_manager));
  sampler->m_vkDevice = m_vk->device;

  auto filterToVk = [](Filter f) {
    return f == Filter::linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  };
  auto mipmapToVk = [](Filter f) {
    return f == Filter::linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                               : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  };
  auto wrapToVk = [](WrapMode w) -> VkSamplerAddressMode {
    switch (w)
    {
      case WrapMode::repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
      case WrapMode::mirrorRepeat:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
      case WrapMode::clampToEdge:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  };
  auto compareToVk = [](CompareFunction c) -> VkCompareOp {
    switch (c)
    {
      case CompareFunction::none:
      case CompareFunction::always:
        return VK_COMPARE_OP_ALWAYS;
      case CompareFunction::never:
        return VK_COMPARE_OP_NEVER;
      case CompareFunction::less:
        return VK_COMPARE_OP_LESS;
      case CompareFunction::equal:
        return VK_COMPARE_OP_EQUAL;
      case CompareFunction::lessEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
      case CompareFunction::greater:
        return VK_COMPARE_OP_GREATER;
      case CompareFunction::notEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
      case CompareFunction::greaterEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    }
    return VK_COMPARE_OP_ALWAYS;
  };

  VkSamplerCreateInfo sCI{};
  sCI.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  sCI.magFilter = filterToVk(desc.magFilter);
  sCI.minFilter = filterToVk(desc.minFilter);
  sCI.mipmapMode = mipmapToVk(desc.mipmapFilter);
  sCI.addressModeU = wrapToVk(desc.wrapU);
  sCI.addressModeV = wrapToVk(desc.wrapV);
  sCI.addressModeW = wrapToVk(desc.wrapW);
  sCI.mipLodBias = 0.0f;
  sCI.anisotropyEnable = (desc.maxAnisotropy > 1 &&
                          m_features.anisotropicFiltering)
                             ? VK_TRUE
                             : VK_FALSE;
  sCI.maxAnisotropy = static_cast<float>(desc.maxAnisotropy);
  sCI.compareEnable = (desc.compare != CompareFunction::none) ? VK_TRUE
                                                              : VK_FALSE;
  sCI.compareOp = compareToVk(desc.compare);
  sCI.minLod = desc.minLod;
  sCI.maxLod = desc.maxLod;
  sCI.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

  m_vk->CreateSampler(m_vk->device, &sCI, nullptr, &sampler->m_vkSampler);
  sampler->m_vkDestroySampler = m_vk->DestroySampler;
  sampler->recordDesc(desc);

  return sampler;
}

// ============================================================================
// makeShaderModule
// ============================================================================

rcp<ShaderModule> ContextVulkan::makeShaderModule(const ShaderModuleDesc& desc)
{
  auto module = rcp<ShaderModuleVulkan>(new ShaderModuleVulkan(m_manager));
  module->m_vkDevice = m_vk->device;

  const size_t wordCount = desc.codeSize / sizeof(uint32_t);
  if (desc.code == nullptr || wordCount == 0)
  {
    setLastError("Ore Vulkan: shader module has no code");
    return nullptr;
  }
  const bool multiEntry = spirvEntryPointCount(desc.code, wordCount) > 1;
  // The blob sits at any alignment inside its shader asset.
  const bool aligned = reinterpret_cast<uintptr_t>(desc.code) %
                           alignof(uint32_t) ==
                       0;
  std::vector<uint32_t> copy;
  if (multiEntry || !aligned)
  {
    copy.resize(wordCount);
    memcpy(copy.data(), desc.code, wordCount * sizeof(uint32_t));
  }
  const uint32_t* code = copy.empty() ? static_cast<const uint32_t*>(desc.code)
                                      : copy.data();

  // A module with a storage image names capabilities this device was not
  // asked for.
  BindingMap declared;
  if (!m_features.storageTextures &&
      BindingMap::fromBlob(
          desc.bindingMapBytes,
          desc.bindingMapSize,
          &declared) &&
      declared.declares(ResourceKind::StorageTexture))
  {
    setLastError("GPUShaderModule: storage textures are not supported here");
    return nullptr;
  }

  VkResult result = createVkShaderModule(
      *m_vk,
      code,
      wordCount,
      &module->m_vkShaderModule);
  if (result != VK_SUCCESS || module->m_vkShaderModule == VK_NULL_HANDLE)
  {
    setLastError(
        "Ore Vulkan: vkCreateShaderModule failed (VkResult=%d)",
        static_cast<int>(result));
    return nullptr;
  }
  module->m_vkDestroyShaderModule = m_vk->DestroyShaderModule;
  if (multiEntry)
  {
    module->m_multiEntryCode = std::move(copy);
  }

  module->applyBindingMapFromDesc(desc);
  return module;
}

// ============================================================================
// makeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextVulkan::makeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
  if (desc.groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroupLayout: groupIndex %u out of range [0, %u)",
        desc.groupIndex,
        kMaxBindGroups);
    return nullptr;
  }
  auto layout = rcp<BindGroupLayoutVulkan>(
      new BindGroupLayoutVulkan(m_manager));
  layout->m_context = this;
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.reserve(desc.entryCount);
  for (uint32_t i = 0; i < desc.entryCount; ++i)
    layout->m_entries.push_back(desc.entries[i]);

  layout->m_vkDevice = m_vk->device;
  layout->m_vkDestroyDescriptorSetLayout = m_vk->DestroyDescriptorSetLayout;
  layout->m_vkDSL = createDSLFromLayoutDesc(
      m_vk->CreateDescriptorSetLayout,
      m_vk->device,
      desc);
  if (layout->m_vkDSL == VK_NULL_HANDLE)
  {
    setLastError(
        "GPUBindGroupLayout: vkCreateDescriptorSetLayout failed "
        "(group=%u)",
        desc.groupIndex);
    return nullptr;
  }
  return layout;
}

// ============================================================================
// makeBindGroup
// ============================================================================

rcp<BindGroup> ContextVulkan::makeBindGroup(const BindGroupDesc& desc)
{
  if (desc.layout == nullptr)
  {
    setLastError("GPUBindGroup.new: BindGroupDesc::layout is null");
    return nullptr;
  }
  if (std::string err; !validateBindGroupDesc(
          desc,
          &err,
          m_features.storageBuffers ? StorageBinding::bound
                                    : StorageBinding::refused,
          m_features.storageTextures ? StorageBinding::bound
                                     : StorageBinding::refused,
          m_features.float32Filterable,
          m_features.maxUniformBufferSize))
  {
    setLastError("GPUBindGroup.new: %s", err.c_str());
    return nullptr;
  }
  BindGroupLayoutVulkan* layout = lite_rtti_cast<BindGroupLayoutVulkan*>(
      desc.layout);
  assert(layout != nullptr);
  const uint32_t groupIndex = layout->groupIndex();
  if (groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroup.new: layout->groupIndex %u out of range [0, %u)",
        groupIndex,
        kMaxBindGroups);
    return nullptr;
  }

  auto bg = rcp<BindGroupVulkan>(new BindGroupVulkan(m_manager));
  bg->m_context = this;
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  // Count dynamic-offset UBOs declared by the layout — authoritative.
  uint32_t dynamicCount = 0;
  for (const auto& e : layout->entries())
  {
    if (e.kind == BindingKind::uniformBuffer && e.hasDynamicOffset)
      ++dynamicCount;
  }
  bg->m_dynamicOffsetCount = dynamicCount;
  bg->m_vkDSL = layout->m_vkDSL;

  // Validate and capture a replayable write recipe. Descriptor sets are
  // resolved lazily at bind time in BindGroupVulkan::resolveDescriptorSet, so
  // a UBO that orphans onto a fresh backing gets a set written against it.
  // Vulkan binding numbers equal WGSL `@binding` directly since they are
  // per set namespaced.

  // Resolves the layout's native descriptor binding for a WGSL @binding.
  // The SPIR-V emitter compacts sparse @binding's into per-group
  // sequential indices; the VkDescriptorSet was built using those
  // compacted indices (via createDSLFromLayoutDesc), so dstBinding has
  // to match. Falls back to the raw @binding for entries without a
  // pre-resolved native slot (forward-compat / non-shader-resolved
  // layouts) — matches Dawn's `BindGroupVk.cpp` `dstBinding =
  // uint32_t(bindingIndex)` pattern.
  auto resolveLayout = [&](uint32_t binding,
                           BindingKind expected,
                           uint32_t* outNativeBinding) -> bool {
    const BindGroupLayoutEntry* le = layout->findEntry(binding);
    if (le == nullptr)
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) not declared "
          "in BindGroupLayout",
          groupIndex,
          binding);
      return false;
    }
    if (le->kind != expected &&
        !((le->kind == BindingKind::sampler ||
           le->kind == BindingKind::comparisonSampler) &&
          (expected == BindingKind::sampler ||
           expected == BindingKind::comparisonSampler)))
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) layout kind "
          "mismatch",
          groupIndex,
          binding);
      return false;
    }
    *outNativeBinding = nativeBindingOf(*le);
    return true;
  };

  // UBO entries.
  for (uint32_t i = 0; i < desc.uboCount; ++i)
  {
    const auto& ubo = desc.ubos[i];
    uint32_t dstBinding = 0;
    if (!resolveLayout(ubo.slot, BindingKind::uniformBuffer, &dstBinding))
      continue;

    auto buffer = lite_rtti_cast<BufferVulkan*>(ubo.buffer);
    BindGroupVulkan::UBOWrite w;
    w.buffer = buffer;
    w.dstBinding = dstBinding;
    w.offset = ubo.offset;
    w.range = (ubo.size > 0) ? ubo.size : buffer->size() - ubo.offset;
    w.type = layout->hasDynamicOffset(ubo.slot)
                 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                 : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bg->m_uboWrites.push_back(w);

    bg->m_retainedBuffers.push_back(ref_rcp(ubo.buffer));
  }

  // Storage entries, which validateBindGroupDesc matched to the layout.
  bg->m_hasStorage = desc.storageBufferCount > 0;
  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const auto& entry = desc.storageBuffers[i];
    auto buffer = lite_rtti_cast<BufferVulkan*>(entry.buffer);
    BindGroupVulkan::UBOWrite w;
    w.buffer = buffer;
    w.dstBinding = nativeBindingOf(*layout->findEntry(entry.slot));
    w.offset = entry.offset;
    w.range = (entry.size > 0) ? entry.size : buffer->size() - entry.offset;
    w.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bg->m_uboWrites.push_back(w);
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  // Texture entries (combined image sampler — imageView only, sampler set
  // separately via the sampler bind group).
  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const auto& tex = desc.textures[i];
    const BindGroupLayoutEntry* declared = layout->findEntry(tex.slot);
    const bool stored = declared != nullptr &&
                        declared->kind == BindingKind::storageTexture;
    uint32_t dstBinding = 0;
    if (!resolveLayout(
            tex.slot,
            stored ? BindingKind::storageTexture : BindingKind::sampledTexture,
            &dstBinding))
      continue;

    Texture* baseTex = tex.view->texture();
    auto* vkTex = static_cast<TextureVulkan*>(baseTex);
    const VkImageLayout rest = vkTex->vkRest();
    auto view = lite_rtti_cast<TextureViewVulkan*>(tex.view);
    assert(view != nullptr);
    // Rive's tracker, not Ore's, knows the layout of a wrapped target, so it
    // is synced with the wrapped textures from here on.
    if (view->m_vkRenderTarget != nullptr && vkTex->m_vkSampleable)
    {
      if (vkTex->m_vkRiveTarget == nullptr)
      {
        vkTex->m_vkRiveTarget = ref_rcp(view->m_vkRenderTarget);
        vkTex->m_vkOreContext = this;
        m_vkRiveWrapped.push_back(vkTex);
      }
    }
    else
    {
      // Queue the move from any layout to where the texture rests; flushed
      // before the next draw. Mirrors Dawn's PrepareResourcesForSyncScope.
      VkImageAspectFlags aspect = isDepthStencilFormatLocal(baseTex->format())
                                      ? (VK_IMAGE_ASPECT_DEPTH_BIT |
                                         (hasStencilLocal(baseTex->format())
                                              ? VK_IMAGE_ASPECT_STENCIL_BIT
                                              : 0))
                                      : VK_IMAGE_ASPECT_COLOR_BIT;
      vkQueueTransitionToLayout(
          baseTex,
          {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS},
          rest);
    }

    BindGroupVulkan::ImageWrite w;
    w.dstBinding = dstBinding;
    w.type = stored ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                    : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bg->m_hasStorage = bg->m_hasStorage || stored;
    w.imageView = view->m_vkImageView;
    w.imageLayout = rest;
    w.sampler = VK_NULL_HANDLE; // Sampler bound separately.
    bg->m_imageWrites.push_back(w);

    bg->m_retainedViews.push_back(ref_rcp(tex.view));
  }

  // Sampler entries.
  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const auto& samp = desc.samplers[i];
    uint32_t dstBinding = 0;
    if (!resolveLayout(samp.slot, BindingKind::sampler, &dstBinding))
      continue;

    auto sampler = lite_rtti_cast<SamplerVulkan*>(samp.sampler);
    BindGroupVulkan::ImageWrite w;
    w.dstBinding = dstBinding;
    w.type = VK_DESCRIPTOR_TYPE_SAMPLER;
    w.imageView = VK_NULL_HANDLE;
    w.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    w.sampler = sampler->m_vkSampler;
    bg->m_imageWrites.push_back(w);

    bg->m_retainedSamplers.push_back(ref_rcp(samp.sampler));
  }

  // Resolve once now to preserve fail-fast on device OOM (matching the WGPU
  // path); later orphans allocate additional sets as their UBOs need them.
  if (bg->resolveDescriptorSet() == VK_NULL_HANDLE)
    return nullptr;

  return bg;
}

// ============================================================================
// Compute
// ============================================================================

VkPipelineLayout ContextVulkan::vkCreatePipelineLayout(
    BindGroupLayout* const* layouts,
    uint32_t count)
{
  // Every pSetLayouts entry has to be a valid handle
  // (VUID-VkPipelineLayoutCreateInfo-graphicsPipelineLibrary-06753).
  VkDescriptorSetLayout dsls[kVkMaxGroups] = {};
  count = std::min(count, kVkMaxGroups);
  for (uint32_t g = 0; g < count; ++g)
  {
    auto* layout = lite_rtti_cast<BindGroupLayoutVulkan*>(layouts[g]);
    dsls[g] = layout != nullptr ? layout->m_vkDSL : vkGetOrCreateEmptyDSL();
  }
  VkPipelineLayoutCreateInfo layoutCI{};
  layoutCI.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layoutCI.setLayoutCount = count;
  layoutCI.pSetLayouts = count > 0 ? dsls : nullptr;
  VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
  const VkResult result = m_vk->CreatePipelineLayout(
      m_vk->device,
      &layoutCI,
      nullptr,
      &pipelineLayout);
  return result == VK_SUCCESS ? pipelineLayout : VK_NULL_HANDLE;
}

rcp<ComputePipeline> ContextVulkan::makeComputePipelineImpl(
    const ComputePipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<ComputePipelineVulkan>(
      new ComputePipelineVulkan(m_manager, desc));
  pipeline->m_vkDevice = m_vk->device;
  pipeline->m_vkDestroyPipeline = m_vk->DestroyPipeline;
  pipeline->m_vkDestroyPipelineLayout = m_vk->DestroyPipelineLayout;
  pipeline->m_vkPipelineLayout = vkCreatePipelineLayout(
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount);
  if (pipeline->m_vkPipelineLayout == VK_NULL_HANDLE)
  {
    refuse("GPUComputePipeline.new", "vkCreatePipelineLayout failed", outError);
    return nullptr;
  }

  auto* module = lite_rtti_cast<ShaderModuleVulkan*>(desc.module);
  assert(module != nullptr);
  VkShaderModule entryModule = VK_NULL_HANDLE;
  VkComputePipelineCreateInfo pipelineCI{};
  pipelineCI.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  pipelineCI.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  pipelineCI.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  pipelineCI.stage.module = module->stageModule(
      *m_vk,
      kSpirvComputeModel,
      desc.entryPoint,
      *m_spirvScratch,
      &entryModule);
  pipelineCI.stage.pName = desc.entryPoint;
  pipelineCI.layout = pipeline->m_vkPipelineLayout;
  const VkResult result = m_vk->CreateComputePipelines(
      m_vk->device,
      VK_NULL_HANDLE,
      1,
      &pipelineCI,
      nullptr,
      &pipeline->m_vkPipeline);
  if (entryModule != VK_NULL_HANDLE)
    m_vk->DestroyShaderModule(m_vk->device, entryModule, nullptr);
  if (result != VK_SUCCESS)
  {
    const std::string why = "vkCreateComputePipelines failed (VkResult=" +
                            std::to_string(result) + ")";
    refuse("GPUComputePipeline.new", why.c_str(), outError);
    return nullptr;
  }
  return pipeline;
}

std::unique_ptr<ComputePass> ContextVulkan::beginComputePass(
    const ComputePassDesc& desc,
    std::string* outError)
{
  if (!m_features.computeShaders)
    return Context::beginComputePass(desc, outError);
  if (refusesPass(
          "beginComputePass",
          m_vkCmdBufRecording,
          m_vkPassOpen,
          outError))
    return nullptr;
  // Uploads and layout changes queued so far run ahead of the dispatches.
  vkFlushPendingTextureUploads();
  vkFlushPendingInitialTransitions();
  // Its shaders may sample what any earlier command drew or uploaded.
  vkBarrierAfter(
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
          VK_ACCESS_TRANSFER_WRITE_BIT);
  m_vkPassOpen = true;
  auto pass = std::make_unique<ComputePassVulkan>(this, m_vkCommandBuffer);
  if (gpuProfiling())
  {
    pass->m_vkProfileQuery = vkBeginProfilePass(gpuPassLabel(desc));
  }
  return pass;
}

// ============================================================================
// beginRenderPass
// ============================================================================

bool ContextVulkan::vkResolvesAfterPass(
    TextureVulkan* source,
    const TextureViewVulkan* into)
{
  const uint64_t frame = m_manager->currentFrameNumber();
  const bool again = std::exchange(source->m_vkResolvedFrame, frame) == frame;
  if (!m_vkResolvesAfterPass || !(again || into->baseLayer() != 0))
  {
    return false;
  }
  // A host's target need not take transfers.
  const gpu::RenderTargetVulkan* target = into->m_vkRenderTarget;
  return target == nullptr ||
         (target->targetUsageFlags() & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
}

std::unique_ptr<RenderPass> ContextVulkan::beginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  if (refusesPass(
          "beginRenderPass",
          m_vkCmdBufRecording,
          m_vkPassOpen,
          outError) ||
      refusesDepthSlice(desc, outError))
    return nullptr;
  VkImageView sliceViews[kMaxColorAttachments]{};
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorAttachment& ca = desc.colorAttachments[i];
    if (ca.depthSlice == kDepthSliceUndefined)
      continue;
    // A new volume takes its zeros and first layout now, in a batch of their
    // own: its level's move into the pass covers the same range.
    vkFlushPendingTextureUploads();
    vkFlushPendingInitialTransitions();
    sliceViews[i] = vkSliceView(
        lite_rtti_cast<TextureViewVulkan*>(ca.view),
        ca.depthSlice);
    if (sliceViews[i] == VK_NULL_HANDLE)
    {
      refuse("beginRenderPass", "vkCreateImageView failed", outError);
      return nullptr;
    }
  }
  // A pass of this frame may have drawn a canvas this one samples.
  vkSyncRiveTextures();
  // Rive may have drawn into a wrapped target since Ore last saw it, so
  // Rive's tracker, not Ore's, knows what the barrier into the pass waits on.
  auto acquireRiveTarget = [this](
                               gpu::RenderTargetVulkan* renderTarget,
                               TextureVulkan* texture,
                               bool preserveContents) {
    if (renderTarget == nullptr || texture == nullptr)
    {
      return;
    }
    renderTarget->accessTargetImage(
        m_vkCommandBuffer,
        {
            .pipelineStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .accessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        },
        preserveContents ? gpu::vkutil::ImageAccessAction::preserveContents
                         : gpu::vkutil::ImageAccessAction::invalidateContents);
    texture->m_vkLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // A sampled transition a bind group queued would undo this barrier
    // before the pass, and finish() leaves sampled targets readable.
    auto& pending = m_vkPendingInitialTransitions;
    pending.erase(
        std::remove_if(
            pending.begin(),
            pending.end(),
            [texture](const auto& transition) {
              return transition.texture.get() == texture;
            }),
        pending.end());
  };

  std::unique_ptr<RenderPassVulkan> pass = std::make_unique<RenderPassVulkan>();
  pass->m_context = this;
  pass->m_vkContext = this;
  pass->m_vkCmdBuf = m_vkCommandBuffer;
  pass->populateAttachmentMetadata(desc);

  // Build render pass key from the actual load/store ops + formats.
  // Attachment layout in `attachViews`: [color × N][resolve × N_resolve]
  // [depth?]. Order must match `getOrCreateRenderPass`'s attachment
  // layout exactly — the framebuffer's pAttachments and the render
  // pass's attachment indices share the same numbering space.
  VKRenderPassKey key{};
  key.colorCount = desc.colorCount;
  key.sampleCount = 1;
  key.multiview = desc.multiview;
  uint32_t passWidth = 0, passHeight = 0;

  // 4 color, 4 resolve, 1 depth and 1 density map.
  VkImageView attachViews[10]{};
  VkImageView densityMap = VK_NULL_HANDLE;
  uint32_t attachCount = 0;
  VkImageView resolveViews[4]{};
  bool anyResolve = false;

  pass->m_vkColorCount = desc.colorCount;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorAttachment& ca = desc.colorAttachments[i];
    assert(ca.view != nullptr);
    auto tex = lite_rtti_cast<TextureVulkan*>(ca.view->texture());
    key.colorFormats[i] = tex->format();
    // The slices of a mip level share its layout, which the first attachment
    // to name it moves here and back at finish.
    uint32_t first = i;
    for (uint32_t j = 0; j < i && first == i; ++j)
    {
      const TextureView* earlier = desc.colorAttachments[j].view;
      if (earlier->texture() == tex &&
          earlier->baseMipLevel() == ca.view->baseMipLevel() &&
          earlier->baseLayer() == ca.view->baseLayer())
      {
        first = j;
      }
    }
    const bool sliced = sliceViews[i] != VK_NULL_HANDLE;
    const bool firstUse = first == i && vkFirstUse(ca.view, desc.multiview);
    // A slice no pass rendered loads the zeros its level was made with.
    key.colorLoadOps[i] = firstUse && !sliced ? LoadOp::clear : ca.loadOp;
    key.colorStoreOps[i] = ca.storeOp;
    key.colorKeepsLayout[i] = sliced && ca.loadOp != LoadOp::load;
    if (ca.resolveTarget != nullptr)
    {
      auto resolveView = lite_rtti_cast<TextureViewVulkan*>(ca.resolveTarget);
      // Record the resolve target so finish() can transition it to
      // SHADER_READ_ONLY and update Rive's layout tracking, same as
      // the color attachments.
      auto& resolve = pass->m_vkResolveTargets[i];
      resolve.afterPass = vkResolvesAfterPass(tex, resolveView);
      if (resolve.afterPass)
      {
        key.colorStoreOps[i] = StoreOp::store;
        // The pass is the multisampled view's size, which a target may exceed.
        resolve.extent = {
            std::min(resolveView->width(), ca.view->width()),
            std::min(resolveView->height(), ca.view->height()),
            1};
      }
      else
      {
        key.colorHasResolve[i] = true;
        anyResolve = true;
        resolveViews[i] = resolveView->m_vkImageView;
      }
      if (auto* resolveTex = lite_rtti_cast<TextureVulkan*>(
              ca.resolveTarget->texture()))
      {
        resolve.image = resolveTex->m_vkImage;
        resolve.texture = ref_rcp(resolveTex);
        vkFirstUse(resolveView, desc.multiview);
        acquireRiveTarget(
            resolveView->m_vkRenderTarget,
            resolveTex,
            /*preserveContents=*/false);
      }
      resolve.range = resolveView->vkAttachmentRange(VK_IMAGE_ASPECT_COLOR_BIT);
      resolve.renderTarget = resolveView->m_vkRenderTarget;
    }
    // A host's image is foveated whether drawn or resolved into.
    for (TextureView* target : {ca.view, ca.resolveTarget})
    {
      auto* hosted = target != nullptr
                         ? lite_rtti_cast<TextureVulkan*>(target->texture())
                         : nullptr;
      // The map has a layer for each view, which an ordinary pass cannot
      // take.
      if (hosted != nullptr && hosted->m_vkDensityMap != VK_NULL_HANDLE &&
          desc.multiview != 0)
      {
        densityMap = hosted->m_vkDensityMap;
      }
    }
    if (key.sampleCount == 1)
      key.sampleCount = tex->sampleCount();
    auto view = lite_rtti_cast<TextureViewVulkan*>(ca.view);
    if (i == 0)
    {
      passWidth = view->width();
      passHeight = view->height();
    }
    attachViews[attachCount++] = sliceViews[i] != VK_NULL_HANDLE
                                     ? sliceViews[i]
                                     : view->m_vkImageView;
    // Store image handle, layer range, and render target back-ref for
    // finish().
    if (first == i)
      pass->m_vkColorImages[i] = tex->m_vkImage;
    pass->m_vkColorRanges[i] = view->vkAttachmentRange(
        VK_IMAGE_ASPECT_COLOR_BIT);
    pass->m_vkColorRenderTargets[i] = view->m_vkRenderTarget;
    pass->m_vkColorTextures[i] = ref_rcp(tex);
    acquireRiveTarget(
        view->m_vkRenderTarget,
        tex,
        key.colorLoadOps[i] == LoadOp::load);
    // loadOp=load requires COLOR_ATTACHMENT_OPTIMAL before the pass;
    // other loadOps accept UNDEFINED so no pre-transition needed.
    if (key.colorLoadOps[i] == LoadOp::load || key.colorKeepsLayout[i])
    {
      vkQueueTransitionToLayout(
          tex,
          pass->m_vkColorRanges[i],
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
  }

  // Resolve image views must be appended in the same order as the
  // resolveRefs[] array in `getOrCreateRenderPass`. A color attachment
  // without a resolve target gets no entry here (the render pass uses
  // VK_ATTACHMENT_UNUSED in its place).
  if (anyResolve)
  {
    for (uint32_t i = 0; i < desc.colorCount; ++i)
    {
      if (key.colorHasResolve[i])
        attachViews[attachCount++] = resolveViews[i];
    }
  }

  if (desc.depthStencil.view != nullptr)
  {
    auto dsTex = lite_rtti_cast<TextureVulkan*>(
        desc.depthStencil.view->texture());
    key.hasDepth = true;
    key.depthFormat = dsTex->format();
    const bool first = vkFirstUse(desc.depthStencil.view, desc.multiview);
    key.depthLoadOp = first ? LoadOp::clear : desc.depthStencil.depthLoadOp;
    key.depthStoreOp = desc.depthStencil.depthStoreOp;
    if (hasStencilLocal(dsTex->format()))
    {
      key.stencilLoadOp = first ? LoadOp::clear
                                : desc.depthStencil.stencilLoadOp;
      key.stencilStoreOp = desc.depthStencil.stencilStoreOp;
    }
    auto view = lite_rtti_cast<TextureViewVulkan*>(desc.depthStencil.view);
    attachViews[attachCount++] = view->m_vkImageView;
    // Store depth image handle and layer range for finish() barrier.
    pass->m_vkDepthImage = dsTex->m_vkImage;
    // Strict drivers fault on a barrier that omits a present stencil.
    pass->m_vkDepthRange = view->vkAttachmentRange(
        VK_IMAGE_ASPECT_DEPTH_BIT |
        (hasStencilLocal(dsTex->format()) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0));
    pass->m_vkDepthTexture = ref_rcp(dsTex);
    // Same loadOp=load pre-transition as colors.
    if (key.depthLoadOp == LoadOp::load || key.stencilLoadOp == LoadOp::load)
    {
      vkQueueTransitionToLayout(
          dsTex,
          pass->m_vkDepthRange,
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    }
    // Depth-only pass: no color attachments contributed dimensions.
    if (passWidth == 0)
    {
      passWidth = view->width();
      passHeight = view->height();
    }
  }

  if (densityMap != VK_NULL_HANDLE)
  {
    key.densityMap = true;
    pass->m_vkFoveated = true;
    attachViews[attachCount++] = densityMap;
  }
  VkRenderPass renderPass = getOrCreateRenderPass(key);

  // Framebuffer.
  pass->m_framebuffer = m_vk->makeFramebuffer({
      .renderPass = renderPass,
      .attachmentCount = attachCount,
      .pAttachments = attachViews,
      .width = passWidth,
      .height = passHeight,
      .layers = 1,
  });

  // Clear values — must match the attachment ordering that
  // `getOrCreateRenderPass` builds: [color × N][resolve × R][depth?].
  // Resolve attachments use loadOp=DONT_CARE so their slots can hold
  // any value, but Vulkan still requires `clearValueCount ==
  // attachmentCount`.
  VkClearValue clearValues[10]{};
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    // A first use that does not clear does so anyway, to the zeros a new
    // texture holds.
    if (desc.colorAttachments[i].loadOp != LoadOp::clear)
      continue;
    const ClearColor& c = desc.colorAttachments[i].clearColor;
    std::array<uint32_t, 4> whole;
    if (integerClearColor(desc.colorAttachments[i], whole))
    {
      std::copy(whole.begin(), whole.end(), clearValues[i].color.uint32);
    }
    else
    {
      clearValues[i].color = {{c.r, c.g, c.b, c.a}};
    }
  }
  if (key.hasDepth)
  {
    // Depth comes after the colors AND the resolve attachments.
    uint32_t resolveCount = 0;
    if (anyResolve)
    {
      for (uint32_t i = 0; i < desc.colorCount; ++i)
        if (key.colorHasResolve[i])
          ++resolveCount;
    }
    // As a color, an aspect that does not clear holds zeros on a first use.
    VkClearDepthStencilValue&
        value = clearValues[desc.colorCount + resolveCount].depthStencil;
    if (desc.depthStencil.depthLoadOp == LoadOp::clear)
      value.depth = desc.depthStencil.depthClearValue;
    if (desc.depthStencil.stencilLoadOp == LoadOp::clear)
      value.stencil = desc.depthStencil.stencilClearValue;
  }

  VkRenderPassBeginInfo rpBI{};
  rpBI.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rpBI.renderPass = renderPass;
  rpBI.framebuffer = *pass->m_framebuffer;
  rpBI.renderArea.offset = {0, 0};
  rpBI.renderArea.extent = {passWidth, passHeight};
  rpBI.clearValueCount = attachCount;
  rpBI.pClearValues = clearValues;

  // Drain barriers and uploads outside the pass; transfers and
  // unrestricted barriers are not allowed inside one.
  vkFlushPendingTextureUploads();
  vkFlushPendingInitialTransitions();

  if (gpuProfiling())
  {
    pass->m_vkProfileQuery = vkBeginProfilePass(gpuPassLabel(desc));
  }
  m_vk->CmdBeginRenderPass(
      m_vkCommandBuffer,
      &rpBI,
      VK_SUBPASS_CONTENTS_INLINE);
  m_vkPassOpen = true;

  // CmdBeginRenderPass auto-transitions each attachment from its
  // initialLayout to the subpass-ref layout. Mirror that in our own
  // per-Texture layout tracker so subsequent makeBindGroup calls (which
  // queue ANY→SRO transitions) see the up-to-date layout.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    if (auto* tex = lite_rtti_cast<TextureVulkan*>(
            pass->m_vkColorTextures[i].get()))
    {
      tex->m_vkLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
  }
  if (auto* tex = lite_rtti_cast<TextureVulkan*>(pass->m_vkDepthTexture.get()))
  {
    tex->m_vkLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  }

  // Default viewport + scissor: pipelines declare both as dynamic state,
  // so a draw before the script calls setViewport/setScissorRect would
  // trip VUID-vkCmdDraw*-None-07831/07832.
  {
    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(passWidth);
    vp.height = static_cast<float>(passHeight);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    m_vk->CmdSetViewport(m_vkCommandBuffer, 0, 1, &vp);

    VkRect2D sc{};
    sc.offset = {0, 0};
    sc.extent = {passWidth, passHeight};
    m_vk->CmdSetScissor(m_vkCommandBuffer, 0, 1, &sc);
  }

  return pass;
}

// ============================================================================
// wrapCanvasTexture
// ============================================================================

static TextureFormat oreFormatFor(VkFormat vkFmt)
{
  switch (vkFmt)
  {
    case VK_FORMAT_B8G8R8A8_UNORM:
      return TextureFormat::bgra8unorm;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
      return TextureFormat::rgba16float;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      return TextureFormat::rgb10a2unorm;
    default:
      return TextureFormat::rgba8unorm;
  }
}

rcp<TextureView> ContextVulkan::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return wrapTargetImage(
      canvas->renderTarget(),
      canvas->width(),
      canvas->height(),
      VK_IMAGE_LAYOUT_UNDEFINED);
}

bool ContextVulkan::copyLayerToCanvas(
    Texture* source,
    uint32_t layer,
    gpu::RenderCanvas* canvas)
{
  if (!layerFitsCanvas(source, layer, canvas))
  {
    return false;
  }
  auto* from = lite_rtti_cast<TextureVulkan*>(source);
  auto* to = static_cast<gpu::RenderTargetVulkan*>(canvas->renderTarget());
  if (from == nullptr || !m_vkCmdBufRecording || m_vkPassOpen ||
      from->m_vkLayout == VK_IMAGE_LAYOUT_UNDEFINED ||
      (to->targetUsageFlags() & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0)
  {
    return false;
  }
  constexpr VkAccessFlags kAnyAccess = VK_ACCESS_MEMORY_READ_BIT |
                                       VK_ACCESS_MEMORY_WRITE_BIT;
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = from->m_vkImage;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
  barrier.oldLayout = from->m_vkLayout;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.srcAccessMask = kAnyAccess;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      1,
      &barrier);
  const VkImage image = to->accessTargetImage(
      m_vkCommandBuffer,
      {
          .pipelineStages = VK_PIPELINE_STAGE_TRANSFER_BIT,
          .accessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
          .layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      },
      gpu::vkutil::ImageAccessAction::invalidateContents);
  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {from->width(), from->height(), 1};
  m_vk->CmdCopyImage(
      m_vkCommandBuffer,
      from->m_vkImage,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      image,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      1,
      &region);
  std::swap(barrier.oldLayout, barrier.newLayout);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barrier.dstAccessMask = kAnyAccess;
  m_vk->CmdPipelineBarrier(
      m_vkCommandBuffer,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      1,
      &barrier);
  return true;
}

// A host target may change image every frame, so its view starts in the
// layout Rive's tracker left it in and a load keeps what is there.
rcp<TextureView> ContextVulkan::wrapRenderTarget(gpu::RenderTarget* target)
{
  auto* vkTarget = static_cast<gpu::RenderTargetVulkan*>(target);
  if (vkTarget == nullptr)
  {
    return nullptr;
  }
  rcp<TextureView> view = wrapTargetImage(
      target,
      target->width(),
      target->height(),
      vkTarget->targetLastAccess().layout);
  if (view != nullptr)
  {
    static_cast<TextureVulkan*>(view->texture())->m_vkSampleable = false;
  }
  return view;
}

rcp<Texture> ContextVulkan::wrapAttachmentImage(
    VkImage image,
    const TextureDesc& desc,
    VkImageView densityMap)
{
  auto texture = rcp<TextureVulkan>(new TextureVulkan(m_manager, desc));
  texture->m_vkImage = image;
  texture->m_vk = m_vk;
  texture->m_vkDevice = m_vk->device;
  texture->m_vkOreContext = this;
  texture->m_vmaAllocation = VK_NULL_HANDLE;
  texture->m_vkLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  texture->m_vkSampleable = false;
  texture->m_vkDensityMap = m_vk->features.fragmentDensityMap ? densityMap
                                                              : VK_NULL_HANDLE;
  return texture;
}

rcp<TextureView> ContextVulkan::wrapTargetImage(
    gpu::RenderTarget* target,
    uint32_t width,
    uint32_t height,
    VkImageLayout layout)
{
  auto* vkTarget = static_cast<gpu::RenderTargetVulkan*>(target);

  VkImage image = vkTarget->targetImage();
  VkImageView imageView = vkTarget->targetImageView();
  if (image == VK_NULL_HANDLE || imageView == VK_NULL_HANDLE)
    return nullptr;

  // Derive the ore format from the actual Vulkan surface format so any MSAA
  // texture created from this descriptor matches the resolve target exactly
  // (Vulkan requires identical formats for MSAA resolve).
  TextureDesc texDesc{};
  texDesc.width = width;
  texDesc.height = height;
  texDesc.format = oreFormatFor(vkTarget->framebufferFormat());
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = true;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  // Borrow the VkImage — the RenderCanvas owns it.
  auto texture = rcp<TextureVulkan>(new TextureVulkan(m_manager, texDesc));
  texture->m_vkImage = image;
  texture->m_vk = m_vk;
  // Mark as not VMA-owned so the destructor skips the VMA free.
  texture->m_vmaAllocation = VK_NULL_HANDLE;
  texture->m_vkLayout = layout;
  // Rive's tracker still says undefined until something draws the canvas
  if (vkTarget->targetLastAccess().layout != VK_IMAGE_LAYOUT_UNDEFINED)
  {
    texture->vkMarkWritten(0, 0);
  }
  // No destroy pointers needed — caller (canvas) owns the image lifetime.

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewVulkan>(
      new TextureViewVulkan(m_manager, std::move(texture), viewDesc));
  view->m_vkImageView = imageView;
  // No destroy pointer — caller owns the image view lifetime.
  // Store the back-ref so RenderPass::finish() can update Rive's layout
  // tracking after the Ore render pass transitions the image.
  view->m_vkRenderTarget = vkTarget;

  return view;
}

rcp<TextureView> ContextVulkan::wrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  if (!gpuTex)
    return nullptr;

  // On Vulkan, gpu::Texture is vkutil::Texture2D.
  auto* vkTex = static_cast<gpu::vkutil::Texture2D*>(gpuTex);
  VkImage image = vkTex->vkImage();
  VkImageView imageView = vkTex->vkImageView();
  if (image == VK_NULL_HANDLE || imageView == VK_NULL_HANDLE)
    return nullptr;

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = TextureFormat::rgba8unorm; // Images are decoded to RGBA8.
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = false;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  // Transition the Rive-owned image to SHADER_READ_ONLY_OPTIMAL in the
  // current command buffer so Ore can sample it. Requires an open frame
  // CB — in external-CB mode this lands in the host's CB (same submission
  // as Rive's writes), which is the only way this works correctly for the
  // Rive-writes → Ore-reads direction. Rive's lastAccess tracker is
  // updated by barrier() so Rive's subsequent uses stay consistent.
  assert(
      m_vkCommandBuffer != VK_NULL_HANDLE &&
      "wrapRiveTexture requires an open frame: call beginFrame() first");
  prepareForOreRead(vkTex, m_vkCommandBuffer);

  auto texture = rcp<TextureVulkan>(new TextureVulkan(m_manager, texDesc));
  texture->m_vkImage = image;
  texture->m_vk = m_vk;
  texture->m_vmaAllocation = VK_NULL_HANDLE; // Borrowed, not VMA-owned.
  texture->m_vkLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  texture->vkMarkWritten(0, 0);
  texture->m_vkOreContext = this;
  texture->m_vkRiveTexture = ref_rcp(vkTex);
  m_vkRiveWrapped.push_back(texture.get());

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewVulkan>(
      new TextureViewVulkan(m_manager, std::move(texture), viewDesc));
  view->m_vkImageView = imageView;
  return view;
}

} // namespace rive::ore
