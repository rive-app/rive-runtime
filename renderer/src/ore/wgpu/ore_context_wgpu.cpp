/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_wgpu.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "ore_buffer_wgpu.hpp"
#include "ore_texture_wgpu.hpp"
#include "ore_bind_group_wgpu.hpp"
#include "ore_bind_group_layout_wgpu.hpp"
#include "ore_sampler_wgpu.hpp"
#include "ore_shader_module_wgpu.hpp"
#include "ore_pipeline_wgpu.hpp"
#include "ore_sample_count_wgpu.hpp"
#include "ore_compute_wgpu.hpp"
#include "ore_render_pass_wgpu.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/webgpu/render_context_webgpu_impl.hpp"
#include "rive/rive_types.hpp"
#include "ore_wgpu_layout.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace rive::ore
{

// ============================================================================
// Enum → WebGPU conversion helpers
// ============================================================================

// Ends the error scope a pipeline was made in, setting `failed` when the
// device reports the pipeline invalid.
static void flagPipelineFailure(
    wgpu::Device& device,
    std::shared_ptr<std::atomic<bool>> failed,
    const char* kind,
    const char* label)
{
  device.PopErrorScope(
      wgpu::CallbackMode::AllowSpontaneous,
      [failed = std::move(failed),
       kind,
       label = std::string(label ? label : "")](
          wgpu::PopErrorScopeStatus status,
          wgpu::ErrorType type,
          wgpu::StringView message) {
        if (status == wgpu::PopErrorScopeStatus::Success &&
            type != wgpu::ErrorType::NoError)
        {
          failed->store(true, std::memory_order_relaxed);
          fprintf(
              stderr,
              "Rive: %s pipeline '%s' failed and is skipped: %.*s\n",
              kind,
              label.c_str(),
              static_cast<int>(message.length),
              message.data);
        }
      });
}

// Names the feature a compressed format needs when the device lacks it.
static const char* lackedCompression(const Features& has, TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
    case TextureFormat::bc7unorm:
      return has.bc ? nullptr : "bc";
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
      return has.etc2 ? nullptr : "etc2";
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      return has.astc ? nullptr : "astc";
    default:
      return nullptr;
  }
}

static wgpu::TextureDimension oreTypeToWGPUDimension(TextureType type)
{
  switch (type)
  {
    case TextureType::texture2D:
    case TextureType::cube:
    case TextureType::array2D:
      return wgpu::TextureDimension::e2D;
    case TextureType::texture3D:
      return wgpu::TextureDimension::e3D;
  }
  RIVE_UNREACHABLE();
}

static wgpu::TextureViewDimension oreViewDimToWGPU(TextureViewDimension dim)
{
  switch (dim)
  {
    case TextureViewDimension::texture2D:
      return wgpu::TextureViewDimension::e2D;
    case TextureViewDimension::cube:
      return wgpu::TextureViewDimension::Cube;
    case TextureViewDimension::texture3D:
      return wgpu::TextureViewDimension::e3D;
    case TextureViewDimension::array2D:
      return wgpu::TextureViewDimension::e2DArray;
    case TextureViewDimension::cubeArray:
      return wgpu::TextureViewDimension::CubeArray;
  }
  RIVE_UNREACHABLE();
}

static wgpu::TextureAspect oreAspectToWGPU(TextureAspect aspect)
{
  switch (aspect)
  {
    case TextureAspect::all:
      return wgpu::TextureAspect::All;
    case TextureAspect::depthOnly:
      return wgpu::TextureAspect::DepthOnly;
    case TextureAspect::stencilOnly:
      return wgpu::TextureAspect::StencilOnly;
  }
  RIVE_UNREACHABLE();
}

// Aspect-restricted views of combined depth/stencil textures: leave
// view.format Undefined so the impl auto-derives the per-aspect format
// (spec §6.2.1, "resolving GPUTextureViewDescriptor defaults"). Matches
// Dawn's e2e tests (DepthStencilSamplingTests,
// ReadOnlyDepthStencilAttachmentTests), which only set `aspect`. The
// explicit form (e.g. Depth24Plus view of D24S8) is also spec-valid and
// Dawn accepts it — Undefined is purely for following the most-exercised
// upstream call shape.
static wgpu::TextureFormat oreViewFormatForAspect(
    TextureFormat texFormat,
    TextureAspect aspect)
{
  if (aspect == TextureAspect::depthOnly)
  {
    if (texFormat == TextureFormat::depth24plusStencil8 ||
        texFormat == TextureFormat::depth32floatStencil8)
      return wgpu::TextureFormat::Undefined;
  }
  else if (aspect == TextureAspect::stencilOnly)
  {
    return wgpu::TextureFormat::Undefined;
  }
  return oreFormatToWGPU(texFormat);
}

static wgpu::FilterMode oreFilterToWGPU(Filter f)
{
  return (f == Filter::linear) ? wgpu::FilterMode::Linear
                               : wgpu::FilterMode::Nearest;
}

static wgpu::MipmapFilterMode oreMipmapFilterToWGPU(Filter f)
{
  return (f == Filter::linear) ? wgpu::MipmapFilterMode::Linear
                               : wgpu::MipmapFilterMode::Nearest;
}

static wgpu::AddressMode oreWrapToWGPU(WrapMode mode)
{
  switch (mode)
  {
    case WrapMode::repeat:
      return wgpu::AddressMode::Repeat;
    case WrapMode::mirrorRepeat:
      return wgpu::AddressMode::MirrorRepeat;
    case WrapMode::clampToEdge:
      return wgpu::AddressMode::ClampToEdge;
  }
  RIVE_UNREACHABLE();
}

static wgpu::CompareFunction oreCompareFunctionToWGPU(CompareFunction fn)
{
  switch (fn)
  {
    case CompareFunction::none:
      return wgpu::CompareFunction::Undefined;
    case CompareFunction::never:
      return wgpu::CompareFunction::Never;
    case CompareFunction::less:
      return wgpu::CompareFunction::Less;
    case CompareFunction::equal:
      return wgpu::CompareFunction::Equal;
    case CompareFunction::lessEqual:
      return wgpu::CompareFunction::LessEqual;
    case CompareFunction::greater:
      return wgpu::CompareFunction::Greater;
    case CompareFunction::notEqual:
      return wgpu::CompareFunction::NotEqual;
    case CompareFunction::greaterEqual:
      return wgpu::CompareFunction::GreaterEqual;
    case CompareFunction::always:
      return wgpu::CompareFunction::Always;
  }
  RIVE_UNREACHABLE();
}

static wgpu::PrimitiveTopology oreTopologyToWGPU(PrimitiveTopology topo)
{
  switch (topo)
  {
    case PrimitiveTopology::pointList:
      return wgpu::PrimitiveTopology::PointList;
    case PrimitiveTopology::lineList:
      return wgpu::PrimitiveTopology::LineList;
    case PrimitiveTopology::lineStrip:
      return wgpu::PrimitiveTopology::LineStrip;
    case PrimitiveTopology::triangleList:
      return wgpu::PrimitiveTopology::TriangleList;
    case PrimitiveTopology::triangleStrip:
      return wgpu::PrimitiveTopology::TriangleStrip;
  }
  RIVE_UNREACHABLE();
}

static wgpu::IndexFormat oreIndexFormatToWGPU(IndexFormat fmt)
{
  switch (fmt)
  {
    case IndexFormat::none:
    case IndexFormat::uint16:
      return wgpu::IndexFormat::Uint16;
    case IndexFormat::uint32:
      return wgpu::IndexFormat::Uint32;
  }
  RIVE_UNREACHABLE();
}

static wgpu::CullMode oreCullModeToWGPU(CullMode mode)
{
  switch (mode)
  {
    case CullMode::none:
      return wgpu::CullMode::None;
    case CullMode::front:
      return wgpu::CullMode::Front;
    case CullMode::back:
      return wgpu::CullMode::Back;
  }
  RIVE_UNREACHABLE();
}

static wgpu::FrontFace oreWindingToWGPU(FaceWinding w)
{
  return (w == FaceWinding::counterClockwise) ? wgpu::FrontFace::CCW
                                              : wgpu::FrontFace::CW;
}

static wgpu::BlendFactor oreBlendFactorToWGPU(BlendFactor f)
{
  switch (f)
  {
    case BlendFactor::zero:
      return wgpu::BlendFactor::Zero;
    case BlendFactor::one:
      return wgpu::BlendFactor::One;
    case BlendFactor::srcColor:
      return wgpu::BlendFactor::Src;
    case BlendFactor::oneMinusSrcColor:
      return wgpu::BlendFactor::OneMinusSrc;
    case BlendFactor::srcAlpha:
      return wgpu::BlendFactor::SrcAlpha;
    case BlendFactor::oneMinusSrcAlpha:
      return wgpu::BlendFactor::OneMinusSrcAlpha;
    case BlendFactor::dstColor:
      return wgpu::BlendFactor::Dst;
    case BlendFactor::oneMinusDstColor:
      return wgpu::BlendFactor::OneMinusDst;
    case BlendFactor::dstAlpha:
      return wgpu::BlendFactor::DstAlpha;
    case BlendFactor::oneMinusDstAlpha:
      return wgpu::BlendFactor::OneMinusDstAlpha;
    case BlendFactor::srcAlphaSaturated:
      return wgpu::BlendFactor::SrcAlphaSaturated;
    case BlendFactor::blendColor:
      return wgpu::BlendFactor::Constant;
    case BlendFactor::oneMinusBlendColor:
      return wgpu::BlendFactor::OneMinusConstant;
  }
  RIVE_UNREACHABLE();
}

static wgpu::BlendOperation oreBlendOpToWGPU(BlendOp op)
{
  switch (op)
  {
    case BlendOp::add:
      return wgpu::BlendOperation::Add;
    case BlendOp::subtract:
      return wgpu::BlendOperation::Subtract;
    case BlendOp::reverseSubtract:
      return wgpu::BlendOperation::ReverseSubtract;
    case BlendOp::min:
      return wgpu::BlendOperation::Min;
    case BlendOp::max:
      return wgpu::BlendOperation::Max;
  }
  RIVE_UNREACHABLE();
}

static wgpu::StencilOperation oreStencilOpToWGPU(StencilOp op)
{
  switch (op)
  {
    case StencilOp::keep:
      return wgpu::StencilOperation::Keep;
    case StencilOp::zero:
      return wgpu::StencilOperation::Zero;
    case StencilOp::replace:
      return wgpu::StencilOperation::Replace;
    case StencilOp::incrementClamp:
      return wgpu::StencilOperation::IncrementClamp;
    case StencilOp::decrementClamp:
      return wgpu::StencilOperation::DecrementClamp;
    case StencilOp::invert:
      return wgpu::StencilOperation::Invert;
    case StencilOp::incrementWrap:
      return wgpu::StencilOperation::IncrementWrap;
    case StencilOp::decrementWrap:
      return wgpu::StencilOperation::DecrementWrap;
  }
  RIVE_UNREACHABLE();
}

static wgpu::ColorWriteMask oreColorWriteMaskToWGPU(ColorWriteMask mask)
{
  wgpu::ColorWriteMask result = wgpu::ColorWriteMask::None;
  if ((mask & ColorWriteMask::red) != ColorWriteMask::none)
    result |= wgpu::ColorWriteMask::Red;
  if ((mask & ColorWriteMask::green) != ColorWriteMask::none)
    result |= wgpu::ColorWriteMask::Green;
  if ((mask & ColorWriteMask::blue) != ColorWriteMask::none)
    result |= wgpu::ColorWriteMask::Blue;
  if ((mask & ColorWriteMask::alpha) != ColorWriteMask::none)
    result |= wgpu::ColorWriteMask::Alpha;
  return result;
}

static wgpu::VertexFormat oreVertexFormatToWGPU(VertexFormat fmt)
{
  switch (fmt)
  {
    case VertexFormat::float1:
      return wgpu::VertexFormat::Float32;
    case VertexFormat::float2:
      return wgpu::VertexFormat::Float32x2;
    case VertexFormat::float3:
      return wgpu::VertexFormat::Float32x3;
    case VertexFormat::float4:
      return wgpu::VertexFormat::Float32x4;
    case VertexFormat::uint8x4:
      return wgpu::VertexFormat::Uint8x4;
    case VertexFormat::sint8x4:
      return wgpu::VertexFormat::Sint8x4;
    case VertexFormat::unorm8x4:
      return wgpu::VertexFormat::Unorm8x4;
    case VertexFormat::snorm8x4:
      return wgpu::VertexFormat::Snorm8x4;
    case VertexFormat::uint16x2:
      return wgpu::VertexFormat::Uint16x2;
    case VertexFormat::sint16x2:
      return wgpu::VertexFormat::Sint16x2;
    case VertexFormat::unorm16x2:
      return wgpu::VertexFormat::Unorm16x2;
    case VertexFormat::snorm16x2:
      return wgpu::VertexFormat::Snorm16x2;
    case VertexFormat::uint16x4:
      return wgpu::VertexFormat::Uint16x4;
    case VertexFormat::sint16x4:
      return wgpu::VertexFormat::Sint16x4;
    case VertexFormat::float16x2:
      return wgpu::VertexFormat::Float16x2;
    case VertexFormat::float16x4:
      return wgpu::VertexFormat::Float16x4;
    case VertexFormat::uint32:
      return wgpu::VertexFormat::Uint32;
  }
  RIVE_UNREACHABLE();
}

static wgpu::VertexStepMode oreStepModeToWGPU(VertexStepMode mode)
{
  return (mode == VertexStepMode::instance) ? wgpu::VertexStepMode::Instance
                                            : wgpu::VertexStepMode::Vertex;
}

// ============================================================================
// Shader compilation helpers
// ============================================================================
#ifdef RIVE_WAGYU
static wgpu::ShaderModule compileWagyuShader(
    wgpu::Device device,
    const char* source,
    uint32_t codeSize,
    WGPUWagyuShaderLanguage language)
{
  WGPUWagyuShaderModuleDescriptor
      wagyuDesc = WGPU_WAGYU_SHADER_MODULE_DESCRIPTOR_INIT;
  wagyuDesc.code = source;
  wagyuDesc.codeSize = codeSize > 0 ? codeSize : strlen(source);
  wagyuDesc.language = language;

  WGPUShaderModuleDescriptor descriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
  descriptor.nextInChain = reinterpret_cast<WGPUChainedStruct*>(&wagyuDesc);

  return wgpu::ShaderModule::Acquire(
      wgpuDeviceCreateShaderModule(device.Get(), &descriptor));
}
#else
static wgpu::ShaderModule compileWGSLShader(
    wgpu::Device device,
    const char* source,
    uint32_t codeSize)
{
  WGPUShaderSourceWGSL wgslDesc = WGPU_SHADER_SOURCE_WGSL_INIT;
  wgslDesc.code.data = source;
  wgslDesc.code.length = codeSize > 0 ? codeSize : WGPU_STRLEN;

  WGPUShaderModuleDescriptor descriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
  descriptor.nextInChain = reinterpret_cast<WGPUChainedStruct*>(&wgslDesc);

  return wgpu::ShaderModule::Acquire(
      wgpuDeviceCreateShaderModule(device.Get(), &descriptor));
}
#endif

// ============================================================================
// Context lifecycle
// ============================================================================

ContextWGPU::~ContextWGPU()
{
  for (const WaitingRead& waiting : m_wgpuWaitingReads)
    waiting.read->failOnDevice();
}

std::unique_ptr<ContextWGPU> ContextWGPU::Make(
    wgpu::Device device,
    wgpu::Queue queue,
    wgpu::BackendType backendType,
    bool compatibilityMode,
    bool viewportMustFitTarget,
    bool isPowerVR)
{
  auto ctx = std::unique_ptr<ContextWGPU>(new ContextWGPU());
  ctx->m_wgpuDevice = std::move(device);
  ctx->m_wgpuQueue = std::move(queue);
  ctx->m_viewportMustFitTarget = viewportMustFitTarget;
  ctx->m_wgpuBackend = (backendType == wgpu::BackendType::OpenGLES)
                           ? WGPUBackend::OpenGLES
                           : WGPUBackend::Vulkan;
  wgpu::Limits limits = {};
  const bool hasLimits = static_cast<bool>(
      ctx->m_wgpuDevice.GetLimits(&limits));
  if (hasLimits && limits.maxBufferSize != wgpu::kLimitU64Undefined)
  {
    ctx->m_maxBufferSize = limits.maxBufferSize;
  }

  // Populate features with WebGPU-level capabilities.
  Features& f = ctx->m_features;
  f.colorBufferFloat = true;
  f.colorBufferHalfFloat = true;
  f.colorBufferPackedFloat = ctx->m_wgpuDevice.HasFeature(
      wgpu::FeatureName::RG11B10UfloatRenderable);
  f.integerTextures = true;
  f.perTargetBlend = true;
  f.perTargetWriteMask = true;
  f.textureViewSampling = true;
  f.drawBaseInstance = true;
  f.depthBiasClamp = true;
  f.depthClipControl = ctx->m_wgpuDevice.HasFeature(
      wgpu::FeatureName::DepthClipControl);
  f.float32Filterable = ctx->m_wgpuDevice.HasFeature(
      wgpu::FeatureName::Float32Filterable);
  f.anisotropicFiltering = true;
  f.texture3D = true;
  // PowerVR loads a slice's pixels from other slices.
  f.depthSlice = !isPowerVR;
  f.textureArrays = true;
  // Compatibility mode copies neither multisampled nor compressed textures.
  f.textureCopy = !compatibilityMode &&
                  backendType != wgpu::BackendType::OpenGLES;
  f.textureCopyPastLevelEdge = f.textureCopy;
  f.bufferReadback = true;
  // Compatibility mode reads back only the formats its device renders to.
  f.textureReadback = f.textureCopy;
  f.multisampledTextureRead = true;
#if defined(__EMSCRIPTEN__) && !defined(RIVE_WAGYU)
  // A browser's WebGPU validates each draw's ranges and bounds what it
  // fetches. A native device may have that turned off, and Wagyu is not
  // known to.
  f.boundsDraws = true;
#endif
  // Both or neither, so both need eight storage buffers in every stage.
  // Compatibility mode may give the vertex and fragment stages none.
  if (hasLimits && !compatibilityMode &&
      backendType != wgpu::BackendType::OpenGLES &&
      limits.maxStorageBuffersPerShaderStage != wgpu::kLimitU32Undefined &&
      limits.maxStorageBuffersPerShaderStage >= 8)
  {
    f.computeShaders = true;
    f.storageBuffers = true;
    // Compatibility mode stores to fewer formats.
    f.storageTextures = true;
#if defined(RIVE_WAGYU)
    f.storageTextureRead = false;
#elif defined(__EMSCRIPTEN__)
    // A language feature a browser may lack.
    f.storageTextureRead =
        EM_ASM_INT({
          const gpu = typeof navigator == "undefined" ? undefined
                                                      : navigator.gpu;
          return gpu && gpu.wgslLanguageFeatures &&
                         gpu.wgslLanguageFeatures.has(
                             "readonly_and_readwrite_storage_textures")
                     ? 1
                     : 0;
        }) != 0;
#else
    f.storageTextureRead = true;
#endif
    // Without the feature WebGPU runs nothing for a first instance other
    // than 0, and nothing can check one the GPU wrote.
    f.indirectDraw = ctx->m_wgpuDevice.HasFeature(
        wgpu::FeatureName::IndirectFirstInstance);
#ifndef RIVE_WAGYU
    // Dawn runs nothing for a count past the limit. Wagyu is not known to.
    f.indirectDispatch = true;
#endif
    f.maxComputeWorkgroupSizeX = limits.maxComputeWorkgroupSizeX;
    f.maxComputeWorkgroupSizeY = limits.maxComputeWorkgroupSizeY;
    f.maxComputeWorkgroupSizeZ = limits.maxComputeWorkgroupSizeZ;
    f.maxComputeInvocationsPerWorkgroup =
        limits.maxComputeInvocationsPerWorkgroup;
    f.maxComputeWorkgroupStorageSize = limits.maxComputeWorkgroupStorageSize;
    f.maxComputeWorkgroupsPerDimension = limits
                                             .maxComputeWorkgroupsPerDimension;
    clampComputeLimits(f);
  }
  f.bc = ctx->m_wgpuDevice.HasFeature(wgpu::FeatureName::TextureCompressionBC);
  f.etc2 = ctx->m_wgpuDevice.HasFeature(
      wgpu::FeatureName::TextureCompressionETC2);
  f.astc = ctx->m_wgpuDevice.HasFeature(
      wgpu::FeatureName::TextureCompressionASTC);
  f.maxColorAttachments = kMaxColorAttachments;
  f.maxTextureSize2D = 8192;
  f.maxTextureSizeCube = 8192;
  f.maxTextureSize3D = 2048;
  f.maxUniformBufferSize = 65536;
  // A device in compatibility mode holds less.
  if (hasLimits && limits.maxUniformBufferBindingSize < f.maxUniformBufferSize)
  {
    f.maxUniformBufferSize = static_cast<uint32_t>(
        limits.maxUniformBufferBindingSize);
  }
  f.maxVertexAttributes = 16;
  f.maxSamplers = 16;
  f.maxSamples = 4;

  return ctx;
}

void ContextWGPU::beginFrame(const FrameDescriptor& desc)
{
  if (desc.externalCommandBuffer != nullptr)
  {
    // External-encoder mode: record into the host's encoder; the host
    // owns Finish()/Submit().
    m_wgpuCommandEncoder = std::move(
        *static_cast<wgpu::CommandEncoder*>(desc.externalCommandBuffer));
    m_ownsCommandEncoder = false;
  }
  else
  {
    // Owned-encoder mode (matches the Metal/GL/D3D11 self-managed frame
    // model): create our own encoder; endFrame() finishes and submits it,
    // preserving the one-submit-per-frame-serial contract that
    // BufferWGPU::acquireFreshBacking() relies on.
    m_wgpuCommandEncoder = m_wgpuDevice.CreateCommandEncoder();
    m_ownsCommandEncoder = true;
  }
  ++m_frameSerial;
  m_wgpuPassOpen = false;
  m_wgpuFrameHasPass = false;
  // A host submits one Ore frame before it opens the next.
  earlierFramesSubmitted();
}

void ContextWGPU::earlierFramesSubmitted()
{
  for (const WaitingRead& waiting : m_wgpuWaitingReads)
    wgpuMapForRead(waiting);
  m_wgpuWaitingReads.clear();
}

void ContextWGPU::waitForGPU() {} // WGPU submit is synchronous for Dawn.

void ContextWGPU::endFrame()
{
  assert(m_wgpuCommandEncoder != nullptr);

  if (m_ownsCommandEncoder)
  {
    wgpu::CommandBuffer commands = m_wgpuCommandEncoder.Finish();
    m_wgpuQueue.Submit(1, &commands);
    m_ownsCommandEncoder = false;
  }

  // In external-encoder mode the host owns Finish()/Submit() and the frame
  // fence; in both modes just drop our reference to the encoder.
  m_wgpuCommandEncoder = nullptr;
}

// ============================================================================
// makeBuffer
// ============================================================================

rcp<Buffer> ContextWGPU::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  auto buffer = rcp<BufferWGPU>(new BufferWGPU(desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;
  buffer->m_wgpuQueue = m_wgpuQueue; // addref'd copy for WriteBuffer
  buffer->m_wgpuDevice = m_wgpuDevice;
  buffer->m_ctx = this;

  wgpu::BufferUsage usage = wgpu::BufferUsage::CopyDst;
  switch (desc.usage)
  {
    case BufferUsage::vertex:
      usage |= wgpu::BufferUsage::Vertex;
      break;
    case BufferUsage::index:
      usage |= wgpu::BufferUsage::Index;
      break;
    case BufferUsage::uniform:
      usage |= wgpu::BufferUsage::Uniform;
      break;
    case BufferUsage::upload:
      usage |= wgpu::BufferUsage::MapWrite | wgpu::BufferUsage::CopySrc;
      break;
    case BufferUsage::storage:
    case BufferUsage::indirect:
      usage |= wgpu::BufferUsage::CopySrc;
      break;
    case BufferUsage::readback:
      usage |= wgpu::BufferUsage::MapRead;
      break;
  }
  // From the whole set, whichever usage the desc names first.
  if (buffer->hasUsage(BufferUsage::storage))
    usage |= wgpu::BufferUsage::Storage;
  if (buffer->hasUsage(BufferUsage::indirect))
    usage |= wgpu::BufferUsage::Indirect;
  if (buffer->hasUsage(BufferUsage::vertex))
    usage |= wgpu::BufferUsage::Vertex;
  if (buffer->hasUsage(BufferUsage::index))
    usage |= wgpu::BufferUsage::Index;
  buffer->m_wgpuUsage = usage;

  // Past the device's limit WebGPU hands back an invalid buffer, and a size
  // within 3 bytes of 4 GB has no whole word backing.
  if (buffer->backingSize() > m_maxBufferSize ||
      buffer->backingSize() < desc.size)
  {
    setLastError("GPUBuffer.new: size %u is too large", desc.size);
    return nullptr;
  }

  wgpu::BufferDescriptor wDesc{};
  wDesc.label = desc.label;
  wDesc.size = buffer->backingSize();
  wDesc.usage = usage;
  wDesc.mappedAtCreation = false;

  wgpu::Buffer wbuf = m_wgpuDevice.CreateBuffer(&wDesc);
  if (wbuf == nullptr)
    return nullptr; // Allocation failed.
  buffer->m_pool.push_back({std::move(wbuf), 0});

  // A mutable buffer keeps its initial data in the shadow, since updates
  // write whole words from it and an orphan rewrites every byte written.
  if (desc.data != nullptr)
  {
    const auto* bytes = static_cast<const uint8_t*>(desc.data);
    uint32_t whole = desc.size & ~3u;
    if (whole != 0)
    {
      m_wgpuQueue.WriteBuffer(buffer->current(), 0, bytes, whole);
    }
    if (whole != desc.size)
    {
      uint8_t tail[4] = {};
      memcpy(tail, bytes + whole, desc.size - whole);
      m_wgpuQueue.WriteBuffer(buffer->current(), whole, tail, 4);
    }
    // The GPU writes a storage buffer, so no mirror of it stays true.
    if (!desc.immutable && !buffer->gpuOwned())
    {
      buffer->m_shadow.assign(bytes, bytes + desc.size);
      buffer->m_shadow.resize(buffer->backingSize(), 0);
      buffer->noteWritten(desc.size);
    }
  }

  return buffer;
}

void ContextWGPU::writeStorageBuffer(
    BufferWGPU* buffer,
    const void* data,
    uint32_t size,
    uint32_t offset)
{
  if (size == 0)
    return;
  if ((offset | size) % 4 != 0)
  {
    setLastError(
        "GPUBuffer.update: a storage buffer is updated in whole 4 byte "
        "words");
    return;
  }
  // The encoder takes no copy beside an open pass, and one here would run
  // ahead of a pass still recording.
  if (m_wgpuPassOpen || hasOpenPasses())
  {
    setLastError("GPUBuffer.update: a storage buffer cannot be updated while a "
                 "pass is open");
    return;
  }
  // With no frame open the host has submitted the last one, so a queue
  // write lands after it.
  if (m_wgpuCommandEncoder == nullptr)
  {
    m_wgpuQueue.WriteBuffer(buffer->current(), offset, data, size);
    return;
  }
  wgpu::BufferDescriptor stagingDesc{};
  stagingDesc.size = size;
  stagingDesc.usage = wgpu::BufferUsage::CopySrc;
  stagingDesc.mappedAtCreation = true;
  wgpu::Buffer staging = m_wgpuDevice.CreateBuffer(&stagingDesc);
  void* mapped = staging != nullptr ? staging.GetMappedRange(0, size) : nullptr;
  if (mapped == nullptr)
  {
    setLastError("GPUBuffer.update: WebGPU could not allocate %u bytes", size);
    return;
  }
  memcpy(mapped, data, size);
  staging.Unmap();
  m_wgpuCommandEncoder
      .CopyBufferToBuffer(staging, 0, buffer->current(), offset, size);
}

// The encoder wants a buffer's rows a multiple of 256 bytes apart.
static uint32_t encoderRowStride(uint32_t rowBytes)
{
  return (rowBytes + 255u) & ~255u;
}

// WebKit and Wagyu lose a copy between a 3D texture and any other kind unless
// it lands in the first slice or layer alone. See webkit_3d_copy.md.
static bool hostMayLoseCopy(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size)
{
#ifdef __EMSCRIPTEN__
  return (source.texture->type() == TextureType::texture3D) !=
             (destination.texture->type() == TextureType::texture3D) &&
         (destination.z != 0 || size.depthOrArrayLayers != 1);
#else
  return false;
#endif
}

bool ContextWGPU::copyThroughBuffer(
    const wgpu::CommandEncoder& encoder,
    wgpu::TexelCopyTextureInfo from,
    wgpu::TexelCopyTextureInfo to,
    wgpu::Extent3D extent,
    TextureFormat format,
    std::string* outError)
{
  // A larger slice goes in bands of rows, so the buffer kept stays small.
  constexpr uint32_t kMaxBytes = 4 << 20;
  wgpu::TexelCopyBufferInfo through{};
  through.layout.bytesPerRow = encoderRowStride(
      extent.width * textureFormatBytesPerTexel(format));
  const uint32_t height = extent.height;
  const uint32_t bandRows = std::clamp(
      kMaxBytes / through.layout.bytesPerRow,
      1u,
      height);
  const uint64_t bytes = uint64_t(through.layout.bytesPerRow) * bandRows;
  if (m_wgpuCopyBufferSize < bytes)
  {
    wgpu::BufferDescriptor desc{};
    // Doubled, so copies that each need a little more do not each make one.
    desc.size = std::max(
        bytes,
        std::min<uint64_t>(m_wgpuCopyBufferSize * 2, kMaxBytes));
    desc.usage = wgpu::BufferUsage::CopySrc | wgpu::BufferUsage::CopyDst;
    // Mapped, so the page running out of memory shows here, not as a lost
    // frame.
    desc.mappedAtCreation = true;
    wgpu::Buffer buffer = m_wgpuDevice.CreateBuffer(&desc);
    if (buffer == nullptr)
    {
      *outError = "GPUTexture.copyTo: WebGPU could not allocate the copy "
                  "buffer";
      return false;
    }
    buffer.Unmap();
    m_wgpuCopyBuffer = std::move(buffer);
    m_wgpuCopyBufferSize = desc.size;
  }
  through.buffer = m_wgpuCopyBuffer;
  const uint32_t slices = extent.depthOrArrayLayers;
  const uint32_t fromTop = from.origin.y;
  const uint32_t toTop = to.origin.y;
  extent.depthOrArrayLayers = 1;
  for (uint32_t i = 0; i < slices; ++i, ++from.origin.z, ++to.origin.z)
  {
    for (uint32_t row = 0; row < height; row += bandRows)
    {
      extent.height = std::min(bandRows, height - row);
      from.origin.y = fromTop + row;
      to.origin.y = toTop + row;
      encoder.CopyTextureToBuffer(&from, &through, &extent);
      encoder.CopyBufferToTexture(&through, &to, &extent);
    }
  }
  return true;
}

bool ContextWGPU::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* fromTexture = static_cast<TextureWGPU*>(source.texture);
  auto* toTexture = static_cast<TextureWGPU*>(destination.texture);
  // A wrapped canvas or target may lack the usage a copy needs.
  if (fromTexture->m_wgpuOreContext != this ||
      toTexture->m_wgpuOreContext != this)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  if (m_wgpuPassOpen)
  {
    *outError = "GPUTexture.copyTo: a texture cannot be copied while a pass "
                "is open";
    return false;
  }
  wgpu::TexelCopyTextureInfo from{};
  from.texture = fromTexture->m_wgpuTexture;
  from.mipLevel = source.mipLevel;
  from.origin = {source.x, source.y, source.z};
  wgpu::TexelCopyTextureInfo to{};
  to.texture = toTexture->m_wgpuTexture;
  to.mipLevel = destination.mipLevel;
  to.origin = {destination.x, destination.y, destination.z};
  const wgpu::Extent3D extent{size.width, size.height, size.depthOrArrayLayers};
  // With no frame open the host has submitted the last one, so an encoder of
  // our own lands after it.
  const bool inFrame = m_wgpuCommandEncoder != nullptr;
  wgpu::CommandEncoder encoder = inFrame ? m_wgpuCommandEncoder
                                         : m_wgpuDevice.CreateCommandEncoder();
  if (!hostMayLoseCopy(source, destination, size))
  {
    encoder.CopyTextureToTexture(&from, &to, &extent);
  }
  else if (!copyThroughBuffer(
               encoder,
               from,
               to,
               extent,
               fromTexture->format(),
               outError))
  {
    return false;
  }
  if (!inFrame)
  {
    wgpu::CommandBuffer commands = encoder.Finish();
    m_wgpuQueue.Submit(1, &commands);
    return true;
  }
  // Their later uploads of the frame have to queue behind this.
  fromTexture->m_wgpuCopyFrame = m_frameSerial;
  toTexture->m_wgpuCopyFrame = m_frameSerial;
  return true;
}

bool ContextWGPU::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* fromTexture = static_cast<TextureWGPU*>(source.texture);
  auto* toBuffer = static_cast<BufferWGPU*>(destination);
  // A wrapped canvas or target may lack the usage a copy needs.
  if (fromTexture->m_wgpuOreContext != this || toBuffer->m_ctx != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  if (m_wgpuPassOpen)
  {
    *outError = "GPUTexture.copyToBuffer: a texture cannot be copied while a "
                "pass is open";
    return false;
  }
  wgpu::TexelCopyTextureInfo from{};
  from.texture = fromTexture->m_wgpuTexture;
  from.mipLevel = source.mipLevel;
  from.origin = {source.x, source.y, source.z};
  wgpu::TexelCopyBufferInfo to{};
  to.buffer = toBuffer->current();
  to.layout.offset = layout.offset;
  to.layout.bytesPerRow = layout.bytesPerRow != 0 ? layout.bytesPerRow
                                                  : wgpu::kCopyStrideUndefined;
  to.layout.rowsPerImage = layout.rowsPerImage != 0
                               ? layout.rowsPerImage
                               : wgpu::kCopyStrideUndefined;
  const wgpu::Extent3D extent{size.width, size.height, size.depthOrArrayLayers};
  // With no frame open the host has submitted the last one, so an encoder of
  // our own lands after it.
  const bool inFrame = m_wgpuCommandEncoder != nullptr;
  wgpu::CommandEncoder encoder = inFrame ? m_wgpuCommandEncoder
                                         : m_wgpuDevice.CreateCommandEncoder();
  encoder.CopyTextureToBuffer(&from, &to, &extent);
  if (!inFrame)
  {
    wgpu::CommandBuffer commands = encoder.Finish();
    m_wgpuQueue.Submit(1, &commands);
    return true;
  }
  // Its later uploads of the frame have to queue behind this.
  fromTexture->m_wgpuCopyFrame = m_frameSerial;
  return true;
}

bool ContextWGPU::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  auto* from = static_cast<BufferWGPU*>(source);
  auto* to = static_cast<BufferWGPU*>(destination);
  if (from->m_ctx != this || to->m_ctx != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  // The encoder takes no copy beside an open pass, and one here would run
  // ahead of a pass still recording.
  if (m_wgpuPassOpen || hasOpenPasses())
  {
    *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
                "open";
    return false;
  }
  // With no frame open the host has submitted the last one, so an encoder of
  // our own lands after it.
  const bool inFrame = m_wgpuCommandEncoder != nullptr;
  wgpu::CommandEncoder encoder = inFrame ? m_wgpuCommandEncoder
                                         : m_wgpuDevice.CreateCommandEncoder();
  encoder.CopyBufferToBuffer(
      from->current(),
      sourceOffset,
      to->current(),
      destinationOffset,
      size);
  if (!inFrame)
  {
    wgpu::CommandBuffer commands = encoder.Finish();
    m_wgpuQueue.Submit(1, &commands);
  }
  return true;
}

void ContextWGPU::wgpuMapForRead(const WaitingRead& waiting)
{
  waiting.buffer.MapAsync(
      wgpu::MapMode::Read,
      waiting.offset,
      waiting.size,
      wgpu::CallbackMode::AllowSpontaneous,
      [waiting](wgpu::MapAsyncStatus status, wgpu::StringView) {
        if (status != wgpu::MapAsyncStatus::Success)
        {
          waiting.read->failOnDevice();
          return;
        }
        const uint8_t* bytes = static_cast<const uint8_t*>(
            waiting.buffer.GetConstMappedRange(waiting.offset, waiting.size));
        std::vector<uint8_t> copy;
        if (bytes != nullptr)
          copy.assign(bytes, bytes + waiting.size);
        // Unmapped before the read settles, as whoever takes it may copy
        // into the buffer at once.
        waiting.buffer.Unmap();
        if (bytes != nullptr)
          waiting.read->finish(std::move(copy));
        else
          waiting.read->failOnDevice();
      });
}

bool ContextWGPU::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  auto* from = static_cast<BufferWGPU*>(buffer);
  if (from->m_ctx != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  WaitingRead waiting{from->current(), offset, size, read};
  if (m_wgpuCommandEncoder != nullptr)
    m_wgpuWaitingReads.push_back(std::move(waiting));
  else
    wgpuMapForRead(waiting);
  return true;
}

bool ContextWGPU::uploadFollowsFrame(const TextureWGPU* texture) const
{
  return m_wgpuCommandEncoder != nullptr &&
         (texture->m_wgpuCopyFrame == m_frameSerial || m_wgpuFrameHasPass);
}

void ContextWGPU::uploadInOrder(
    TextureWGPU* texture,
    const TextureDataDesc& data)
{
  if (m_wgpuPassOpen)
  {
    texture->failUpload(kUploadInsidePass);
    return;
  }
  // The encoder wants rows a multiple of 256 bytes apart, where a queue
  // write takes them as they come. A compressed format's are rows of blocks.
  const uint32_t rowBytes = textureDataRowBytes(data, texture->format());
  const uint32_t stride = encoderRowStride(rowBytes);
  const uint32_t rows = textureDataRows(data, texture->format());
  const size_t size = size_t(stride) * rows * data.depth;
  wgpu::BufferDescriptor stagingDesc{};
  stagingDesc.size = size;
  stagingDesc.usage = wgpu::BufferUsage::CopySrc;
  stagingDesc.mappedAtCreation = true;
  wgpu::Buffer staging = m_wgpuDevice.CreateBuffer(&stagingDesc);
  auto* mapped = staging != nullptr
                     ? static_cast<uint8_t*>(staging.GetMappedRange(0, size))
                     : nullptr;
  if (mapped == nullptr)
  {
    texture->failUpload("upload: WebGPU could not allocate the staging "
                        "buffer");
    return;
  }
  packTextureDataRows(data, texture->format(), mapped, stride);
  staging.Unmap();
  wgpu::TexelCopyBufferInfo from{};
  from.buffer = staging;
  from.layout.bytesPerRow = stride;
  from.layout.rowsPerImage = rows;
  wgpu::TexelCopyTextureInfo to{};
  to.texture = texture->m_wgpuTexture;
  to.mipLevel = data.mipLevel;
  // A 3D texture's third coordinate is its depth, and it has one layer.
  to.origin = {
      data.x,
      data.y,
      texture->type() == TextureType::texture3D ? data.z : data.layer};
  const wgpu::Extent3D extent{data.width, data.height, data.depth};
  m_wgpuCommandEncoder.CopyBufferToTexture(&from, &to, &extent);
}

// ============================================================================
// makeTexture
// ============================================================================

rcp<Texture> ContextWGPU::makeTexture(const TextureDesc& desc)
{
  // A script that recorded before the device was known gets here.
  if (desc.storageBinding && !m_features.storageTextures)
  {
    setLastError("GPUTexture.new: storage textures are not supported here");
    return nullptr;
  }
  // A browser throws for a format whose feature the device lacks.
  if (const char* family = lackedCompression(m_features, desc.format))
  {
    setLastError("makeTexture: %s formats need the %s feature", family, family);
    return nullptr;
  }
  auto texture = rcp<TextureWGPU>(new TextureWGPU(desc));
  texture->m_wgpuQueue = m_wgpuQueue;
  texture->m_wgpuOreContext = this;

  wgpu::TextureUsage usage = wgpu::TextureUsage::TextureBinding |
                             wgpu::TextureUsage::CopyDst |
                             wgpu::TextureUsage::CopySrc;
  if (desc.renderTarget)
    usage |= wgpu::TextureUsage::RenderAttachment;
  // Storage usage keeps Dawn's Metal backend from compressing a sampled
  // volume. Compatibility mode stores to fewer formats, so it gets none.
  const bool uncompressedVolume = !desc.renderTarget &&
                                  desc.type == TextureType::texture3D &&
                                  m_features.storageTextures &&
                                  textureFormatIsStorage(desc.format);
  if (desc.storageBinding || uncompressedVolume)
    usage |= wgpu::TextureUsage::StorageBinding;

  wgpu::TextureDescriptor wDesc{};
  wDesc.label = desc.label;
  wDesc.usage = usage;
  wDesc.dimension = oreTypeToWGPUDimension(desc.type);
  // The layers views are held to, so a 2D texture has one whatever its count.
  wDesc.size = {
      desc.width,
      desc.height,
      desc.type == TextureType::texture3D ? desc.depthOrArrayLayers
                                          : texture->arrayLayers()};
  wDesc.format = oreFormatToWGPU(desc.format);
  wDesc.mipLevelCount = desc.numMipmaps;
  wDesc.sampleCount = oreSampleCountToWGPU(desc.sampleCount);

  texture->m_wgpuTexture = m_wgpuDevice.CreateTexture(&wDesc);

  return texture;
}

// ============================================================================
// makeTextureView
// ============================================================================

rcp<TextureView> ContextWGPU::makeTextureViewImpl(const TextureViewDesc& desc)
{
  auto tex = lite_rtti_cast<TextureWGPU*>(desc.texture);
  if (!tex)
    return nullptr;

  auto view = rcp<TextureViewWGPU>(new TextureViewWGPU(ref_rcp(tex), desc));

  wgpu::TextureViewDescriptor wDesc{};
  wDesc.dimension = oreViewDimToWGPU(desc.dimension);
  wDesc.aspect = oreAspectToWGPU(desc.aspect);
  wDesc.baseMipLevel = desc.baseMipLevel;
  wDesc.mipLevelCount = desc.mipCount;
  wDesc.baseArrayLayer = desc.baseLayer;
  wDesc.arrayLayerCount = desc.layerCount;
  wDesc.format = oreViewFormatForAspect(tex->format(), desc.aspect);

  view->m_wgpuTextureView = tex->m_wgpuTexture.CreateView(&wDesc);

  return view;
}

// ============================================================================
// makeSampler
// ============================================================================

rcp<Sampler> ContextWGPU::makeSampler(const SamplerDesc& desc)
{
  auto sampler = rcp<SamplerWGPU>(new SamplerWGPU());

  wgpu::SamplerDescriptor wDesc{};
  wDesc.label = desc.label;
  wDesc.addressModeU = oreWrapToWGPU(desc.wrapU);
  wDesc.addressModeV = oreWrapToWGPU(desc.wrapV);
  wDesc.addressModeW = oreWrapToWGPU(desc.wrapW);
  wDesc.magFilter = oreFilterToWGPU(desc.magFilter);
  wDesc.minFilter = oreFilterToWGPU(desc.minFilter);
  wDesc.mipmapFilter = oreMipmapFilterToWGPU(desc.mipmapFilter);
  wDesc.lodMinClamp = desc.minLod;
  wDesc.lodMaxClamp = desc.maxLod;
  wDesc.compare = oreCompareFunctionToWGPU(desc.compare);
  // Dawn rejects `maxAnisotropy = 0`. The Lua surface defaults to 1
  // (Phase 2B) but a C++ caller could pass through any default-init'd
  // SamplerDesc, so floor-clamp here as defense-in-depth.
  wDesc.maxAnisotropy = static_cast<uint16_t>(
      desc.maxAnisotropy < 1 ? 1 : desc.maxAnisotropy);
  // WebGPU allows anisotropy only when every filter is linear.
  if (wDesc.magFilter != wgpu::FilterMode::Linear ||
      wDesc.minFilter != wgpu::FilterMode::Linear ||
      wDesc.mipmapFilter != wgpu::MipmapFilterMode::Linear)
  {
    wDesc.maxAnisotropy = 1;
  }
  wDesc.maxAnisotropy = std::min<uint16_t>(wDesc.maxAnisotropy, 16);

  sampler->m_wgpuSampler = m_wgpuDevice.CreateSampler(&wDesc);
  sampler->recordDesc(desc);

  return sampler;
}

// ============================================================================
// makeShaderModule
// ============================================================================

rcp<ShaderModule> ContextWGPU::makeShaderModule(const ShaderModuleDesc& desc)
{
  auto module = rcp<ShaderModuleWGPU>(new ShaderModuleWGPU());

  const char* source = static_cast<const char*>(desc.code);
  uint32_t codeSize = desc.codeSize > 0 ? desc.codeSize
                                        : static_cast<uint32_t>(strlen(source));

#ifdef RIVE_WAGYU
  WGPUWagyuShaderLanguage language;
  if (desc.language == ShaderLanguage::wgsl)
  {
    // WGSL works on all wagyu backends without any pragma injection.
    language = WGPUWagyuShaderLanguage_WGSL;
  }
  else
  {
    // GLSL: GLES uses GLSLRAW (no glslang), Vulkan uses GLSL (glslang).
    language = (m_wgpuBackend == WGPUBackend::OpenGLES)
                   ? WGPUWagyuShaderLanguage_GLSLRAW
                   : WGPUWagyuShaderLanguage_GLSL;
  }

  module->m_wgpuShaderModule = compileWagyuShader(
      m_wgpuDevice,
      source,
      codeSize,
      language);

  assert(
      module->m_wgpuShaderModule != nullptr &&
      "Ore WGPU wagyu shader compilation failed");
#else
  assert(
      desc.language == ShaderLanguage::wgsl &&
      "Dawn/emdawn ore backend only supports WGSL shaders");
  module->m_wgpuShaderModule = compileWGSLShader(
      m_wgpuDevice,
      source,
      codeSize);
  assert(
      module->m_wgpuShaderModule != nullptr &&
      "Ore Dawn WGSL shader compilation failed");
#endif

  module->applyBindingMapFromDesc(desc);
  return module;
}

// ============================================================================
// makePipeline
// ============================================================================

rcp<Pipeline> ContextWGPU::makePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<PipelineWGPU>(new PipelineWGPU(desc));

  // --- Vertex state ---
  // Flatten attribute arrays per buffer slot.
  constexpr uint32_t kMaxBuffers = 8;
  constexpr uint32_t kMaxAttribs = 32;
  wgpu::VertexAttribute wAttribs[kMaxAttribs];
  wgpu::VertexBufferLayout wBuffers[kMaxBuffers];
  uint32_t attrIdx = 0;

  for (uint32_t b = 0; b < desc.vertexBufferCount; ++b)
  {
    const auto& layout = desc.vertexBuffers[b];
    wgpu::VertexBufferLayout& wLayout = wBuffers[b];
    wLayout.arrayStride = layout.stride;
    wLayout.stepMode = oreStepModeToWGPU(layout.stepMode);
    wLayout.attributeCount = layout.attributeCount;
    wLayout.attributes = &wAttribs[attrIdx];

    for (uint32_t a = 0; a < layout.attributeCount; ++a)
    {
      const auto& attr = layout.attributes[a];
      // Use explicit field assignment — wgpu::VertexAttribute has
      // nextInChain as its first field, so positional aggregate init
      // would map format→nextInChain (bad pointer) and corrupt the
      // vertex layout.
      wgpu::VertexAttribute& wa = wAttribs[attrIdx++];
      wa = {};
      wa.format = oreVertexFormatToWGPU(attr.format);
      wa.offset = attr.offset;
      wa.shaderLocation = attr.shaderSlot;
    }
  }

  wgpu::VertexState vertexState{};
  auto vertexModule = lite_rtti_cast<ShaderModuleWGPU*>(desc.vertexModule);
  assert(vertexModule != nullptr);
  vertexState.module = vertexModule->m_wgpuShaderModule;
  vertexState.entryPoint = desc.vertexEntryPoint;
  vertexState.bufferCount = desc.vertexBufferCount;
  vertexState.buffers = wBuffers;

  // --- Primitive state ---
  wgpu::PrimitiveState primitiveState{};
  primitiveState.topology = oreTopologyToWGPU(desc.topology);
  primitiveState.stripIndexFormat = (desc.topology ==
                                         PrimitiveTopology::triangleStrip ||
                                     desc.topology ==
                                         PrimitiveTopology::lineStrip)
                                        ? oreIndexFormatToWGPU(desc.indexFormat)
                                        : wgpu::IndexFormat::Undefined;
  primitiveState.frontFace = oreWindingToWGPU(desc.winding);
  primitiveState.cullMode = oreCullModeToWGPU(desc.cullMode);
  primitiveState.unclippedDepth = desc.unclippedDepth;

  // --- Depth/stencil state ---
  //
  // The presence of a depth attachment is encoded purely by the
  // `depthStencil.format` sentinel: `rgba8unorm` means "no depth
  // attachment" (documented in `ore_types.hpp`), anything else means
  // there's a depth attachment to declare. Pre-fix this also gated on
  // `depthCompare != always || depthWriteEnabled`, which let a script
  // request a depth attachment for stencil-only operations and got
  // `pDepthStencil = nullptr` — Dawn then rejected the pipeline as
  // "depth-stencil format mismatch" against any pass with a depth
  // attachment. The format-only check is sufficient and matches Dawn's
  // own behavior: a pipeline with a depth-stencil-format declaration
  // must be paired with a pass that has the matching attachment, no
  // matter what compare / write the pipeline configures.
  wgpu::DepthStencilState depthStencilState{};
  const bool hasDepth = (desc.depthStencil.format != TextureFormat::rgba8unorm);

  wgpu::DepthStencilState* pDepthStencil = nullptr;
  if (hasDepth)
  {
    depthStencilState.format = oreFormatToWGPU(desc.depthStencil.format);
    depthStencilState.depthWriteEnabled = desc.depthStencil.depthWriteEnabled;
    depthStencilState.depthCompare = oreCompareFunctionToWGPU(
        desc.depthStencil.depthCompare);

    depthStencilState.stencilFront.compare = oreCompareFunctionToWGPU(
        desc.stencilFront.compare);
    depthStencilState.stencilFront.failOp = oreStencilOpToWGPU(
        desc.stencilFront.failOp);
    depthStencilState.stencilFront.depthFailOp = oreStencilOpToWGPU(
        desc.stencilFront.depthFailOp);
    depthStencilState.stencilFront.passOp = oreStencilOpToWGPU(
        desc.stencilFront.passOp);

    depthStencilState.stencilBack.compare = oreCompareFunctionToWGPU(
        desc.stencilBack.compare);
    depthStencilState.stencilBack.failOp = oreStencilOpToWGPU(
        desc.stencilBack.failOp);
    depthStencilState.stencilBack.depthFailOp = oreStencilOpToWGPU(
        desc.stencilBack.depthFailOp);
    depthStencilState.stencilBack.passOp = oreStencilOpToWGPU(
        desc.stencilBack.passOp);

    depthStencilState.stencilReadMask = desc.stencilReadMask;
    depthStencilState.stencilWriteMask = desc.stencilWriteMask;
    depthStencilState.depthBias = desc.depthStencil.depthBias;
    depthStencilState.depthBiasSlopeScale = desc.depthStencil
                                                .depthBiasSlopeScale;
    depthStencilState.depthBiasClamp = desc.depthStencil.depthBiasClamp;

    pDepthStencil = &depthStencilState;
  }

  // --- Multisample state ---
  wgpu::MultisampleState multisampleState{};
  multisampleState.count = oreSampleCountToWGPU(desc.sampleCount);
  multisampleState.mask = 0xFFFFFFFF;

  // --- Fragment state + blend ---
  wgpu::BlendState blendStates[4];
  wgpu::ColorTargetState colorTargets[4];

  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ct = desc.colorTargets[i];
    wgpu::ColorTargetState& wct = colorTargets[i];
    wct.format = oreFormatToWGPU(ct.format);
    wct.writeMask = oreColorWriteMaskToWGPU(ct.writeMask);

    if (ct.blendEnabled)
    {
      blendStates[i] = {
          {oreBlendOpToWGPU(ct.blend.colorOp),
           oreBlendFactorToWGPU(ct.blend.srcColor),
           oreBlendFactorToWGPU(ct.blend.dstColor)},
          {oreBlendOpToWGPU(ct.blend.alphaOp),
           oreBlendFactorToWGPU(ct.blend.srcAlpha),
           oreBlendFactorToWGPU(ct.blend.dstAlpha)},
      };
      wct.blend = &blendStates[i];
    }
    else
    {
      wct.blend = nullptr;
    }
  }

  // Fragment state is omitted for depth-only pipelines.
  wgpu::FragmentState fragmentState{};
  if (desc.fragmentModule != nullptr)
  {
    auto fragmentModule = lite_rtti_cast<ShaderModuleWGPU*>(
        desc.fragmentModule);
    assert(fragmentModule != nullptr);
    fragmentState.module = fragmentModule->m_wgpuShaderModule;
    fragmentState.entryPoint = desc.fragmentEntryPoint;
    fragmentState.targetCount = desc.colorCount;
    fragmentState.targets = colorTargets;
  }

  // --- Validate user-supplied layouts against shader binding map ---
  //
  // Phase E: explicit `bindGroupLayouts[]` is the source of truth. The
  // shader's reflected BindingMap drives the validation only — every
  // shader binding must be declared by the corresponding layout.
  {
    std::string err;
    if (!validatePipelineDesc(
            desc,
            pipeline->m_bindingMap,
            NativeSlotScope::perStage,
            LayoutSlots::ignored,
            &err) ||
        !validateUnclippedDepth(this, desc, &err))
    {
      if (outError)
        *outError = err;
      else
        setLastError("GPUPipeline.new: %s", err.c_str());
      return nullptr;
    }
  }

  pipeline->m_wgpuPipelineLayout = wgpuCreatePipelineLayout(
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount,
      desc.label);

  // --- Assemble the render pipeline ---
  wgpu::RenderPipelineDescriptor rpDesc{};
  rpDesc.label = desc.label;
  rpDesc.layout = pipeline->m_wgpuPipelineLayout;
  rpDesc.vertex = vertexState;
  rpDesc.primitive = primitiveState;
  rpDesc.depthStencil = pDepthStencil;
  rpDesc.multisample = multisampleState;
  rpDesc.fragment = (desc.fragmentModule != nullptr) ? &fragmentState : nullptr;

  pipeline->m_wgpuDevice = m_wgpuDevice;
  // A browser can reject a pipeline the spec allows (Safari: a depth-only
  // fragment shader with a masked color target). Drawing with it would
  // invalidate the whole frame's commands, so its error is caught here and
  // passes skip its draws once it is known.
  m_wgpuDevice.PushErrorScope(wgpu::ErrorFilter::Validation);
  pipeline->m_wgpuPipeline = m_wgpuDevice.CreateRenderPipeline(&rpDesc);
  flagPipelineFailure(m_wgpuDevice, pipeline->m_failed, "render", desc.label);
  if (!pipeline->m_wgpuPipeline)
  {
    if (outError)
      *outError = "CreateRenderPipeline returned null";
    return nullptr;
  }

  return pipeline;
}

// ============================================================================
// makeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextWGPU::makeBindGroupLayout(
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
  // The bytes may be a script's own, and a browser throws on no format.
  if (std::string err; !validateStorageTextureEntries(desc, &err))
  {
    setLastError("GPUBindGroupLayout: %s", err.c_str());
    return nullptr;
  }
  auto layout = rcp<BindGroupLayoutWGPU>(new BindGroupLayoutWGPU());
  layout->m_context = this;
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.assign(desc.entries, desc.entries + desc.entryCount);

  layout->m_wgpuBGL = buildWGPUBindGroupLayoutFromDesc(m_wgpuDevice, desc);
  if (!layout->m_wgpuBGL)
  {
    setLastError(
        "GPUBindGroupLayout: CreateBindGroupLayout returned "
        "null (group=%u)",
        desc.groupIndex);
    return nullptr;
  }
  return layout;
}

// ============================================================================
// makeBindGroup
// ============================================================================

rcp<BindGroup> ContextWGPU::makeBindGroup(const BindGroupDesc& desc)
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
  auto layout = lite_rtti_cast<BindGroupLayoutWGPU*>(desc.layout);
  assert(layout != nullptr);
  if (layout->groupIndex() >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroup.new: layout->groupIndex %u out of range [0, "
        "%u)",
        layout->groupIndex(),
        kMaxBindGroups);
    return nullptr;
  }

  auto bg = rcp<BindGroupWGPU>(new BindGroupWGPU());
  bg->m_context = this;
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  // Count dynamic-offset UBOs declared by the layout. Authoritative —
  // dynamic-ness is a layout property (WebGPU/Vulkan model).
  uint32_t dynamicCount = 0;
  for (const auto& e : layout->entries())
  {
    if (e.kind == BindingKind::uniformBuffer && e.hasDynamicOffset)
      ++dynamicCount;
  }
  bg->m_dynamicOffsetCount = dynamicCount;

  // WebGPU is natively per-group-namespaced — `wgpu::BindGroupEntry::binding`
  // is the WGSL `@binding` value directly. Validate against the layout's
  // declared entries; missing entries set lastError and skip.
  auto checkLayout = [&](uint32_t binding, BindingKind expected) -> bool {
    const BindGroupLayoutEntry* le = layout->findEntry(binding);
    if (le == nullptr)
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) not declared "
          "in BindGroupLayout",
          layout->groupIndex(),
          binding);
      return false;
    }
    // Sampler/comparison-sampler are interchangeable on the bind side, and a
    // storage texture rides the texture list.
    if (le->kind != expected &&
        !((le->kind == BindingKind::sampler ||
           le->kind == BindingKind::comparisonSampler) &&
          (expected == BindingKind::sampler ||
           expected == BindingKind::comparisonSampler)) &&
        !(le->kind == BindingKind::storageTexture &&
          expected == BindingKind::sampledTexture))
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) layout kind "
          "mismatch",
          layout->groupIndex(),
          binding);
      return false;
    }
    return true;
  };

  // Capture a replayable recipe instead of building the bind group inline,
  // so it can be rebuilt against a UBO's fresh backing after an orphan.
  bg->m_wgpuBGL = layout->m_wgpuBGL;
  bg->m_label = desc.label ? desc.label : "";

  for (uint32_t i = 0; i < desc.uboCount; ++i)
  {
    const auto& ubo = desc.ubos[i];
    if (!checkLayout(ubo.slot, BindingKind::uniformBuffer))
      continue;
    auto buffer = lite_rtti_cast<BufferWGPU*>(ubo.buffer);
    assert(buffer != nullptr);
    bg->m_uboEntries.push_back(
        {buffer,
         ubo.slot,
         ubo.offset,
         (ubo.size > 0) ? ubo.size : buffer->size() - ubo.offset});
    bg->m_retainedBuffers.push_back(ref_rcp(buffer));
  }

  // Storage entries, which validateBindGroupDesc matched to the layout.
  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const auto& entry = desc.storageBuffers[i];
    auto buffer = lite_rtti_cast<BufferWGPU*>(entry.buffer);
    assert(buffer != nullptr);
    bg->m_uboEntries.push_back(
        {buffer,
         entry.slot,
         entry.offset,
         (entry.size > 0) ? entry.size : buffer->size() - entry.offset});
    bg->m_retainedBuffers.push_back(ref_rcp(buffer));
  }

  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const auto& tex = desc.textures[i];
    if (!checkLayout(tex.slot, BindingKind::sampledTexture))
      continue;
    auto view = lite_rtti_cast<TextureViewWGPU*>(tex.view);
    assert(view != nullptr);
    bg->m_texEntries.push_back({tex.slot, view->m_wgpuTextureView});
    bg->m_retainedViews.push_back(ref_rcp(view));
  }

  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const auto& samp = desc.samplers[i];
    if (!checkLayout(samp.slot, BindingKind::sampler))
      continue;
    auto sampler = lite_rtti_cast<SamplerWGPU*>(samp.sampler);
    assert(sampler != nullptr);
    bg->m_sampEntries.push_back({samp.slot, sampler->m_wgpuSampler});
    bg->m_retainedSamplers.push_back(ref_rcp(sampler));
  }

  // Build the initial bind group against the current backings.
  if (bg->resolveBindGroup() == nullptr)
    return nullptr;

  return bg;
}

wgpu::PipelineLayout ContextWGPU::wgpuCreatePipelineLayout(
    BindGroupLayout* const* layouts,
    uint32_t count,
    const char* label)
{
  wgpu::BindGroupLayout rawBGLs[kWGPUMaxGroups];
  count = std::min(count, kWGPUMaxGroups);
  for (uint32_t g = 0; g < count; ++g)
  {
    if (auto* layout = lite_rtti_cast<BindGroupLayoutWGPU*>(layouts[g]))
      rawBGLs[g] = layout->m_wgpuBGL;
  }
  wgpu::PipelineLayoutDescriptor plDesc{};
  plDesc.label = label ? label : "";
  plDesc.bindGroupLayoutCount = count;
  plDesc.bindGroupLayouts = count > 0 ? rawBGLs : nullptr;
  return m_wgpuDevice.CreatePipelineLayout(&plDesc);
}

// ============================================================================
// Compute
// ============================================================================

rcp<ComputePipeline> ContextWGPU::makeComputePipelineImpl(
    const ComputePipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<ComputePipelineWGPU>(new ComputePipelineWGPU(desc));
  pipeline->m_wgpuPipelineLayout = wgpuCreatePipelineLayout(
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount,
      desc.label);

  auto* module = lite_rtti_cast<ShaderModuleWGPU*>(desc.module);
  assert(module != nullptr);
  wgpu::ComputePipelineDescriptor cpDesc{};
  cpDesc.label = desc.label;
  cpDesc.layout = pipeline->m_wgpuPipelineLayout;
  cpDesc.compute.module = module->m_wgpuShaderModule;
  cpDesc.compute.entryPoint = desc.entryPoint;
  // Rejected like a render pipeline, and its dispatches skipped the same way.
  m_wgpuDevice.PushErrorScope(wgpu::ErrorFilter::Validation);
  pipeline->m_wgpuPipeline = m_wgpuDevice.CreateComputePipeline(&cpDesc);
  flagPipelineFailure(m_wgpuDevice, pipeline->m_failed, "compute", desc.label);
  if (pipeline->m_wgpuPipeline == nullptr)
  {
    refuse(
        "GPUComputePipeline.new",
        "CreateComputePipeline returned null",
        outError);
    return nullptr;
  }
  return pipeline;
}

std::unique_ptr<ComputePass> ContextWGPU::beginComputePass(
    const ComputePassDesc& desc,
    std::string* outError)
{
  if (!m_features.computeShaders)
    return Context::beginComputePass(desc, outError);
  if (refusesPass(
          "beginComputePass",
          m_wgpuCommandEncoder != nullptr,
          m_wgpuPassOpen,
          outError))
    return nullptr;
  wgpu::ComputePassDescriptor passDesc{};
  passDesc.label = desc.label;
  m_wgpuPassOpen = true;
  m_wgpuFrameHasPass = true;
  return std::make_unique<ComputePassWGPU>(
      this,
      m_wgpuCommandEncoder.BeginComputePass(&passDesc));
}

// ============================================================================
// beginRenderPass
// ============================================================================

std::unique_ptr<RenderPass> ContextWGPU::beginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  if (refusesPass(
          "beginRenderPass",
          m_wgpuCommandEncoder != nullptr,
          m_wgpuPassOpen,
          outError) ||
      refusesDepthSlice(desc, outError))
    return nullptr;

  std::unique_ptr<RenderPassWGPU> pass = std::make_unique<RenderPassWGPU>();
  pass->m_context = this;
  pass->m_wgpuContext = this;
  pass->populateAttachmentMetadata(desc);

  // Color attachments.
  wgpu::RenderPassColorAttachment colorAttachments[4];
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    wgpu::RenderPassColorAttachment& wca = colorAttachments[i];
    if (auto view = lite_rtti_cast<TextureViewWGPU*>(ca.view))
    {
      wca.view = view->m_wgpuTextureView;
    }
    static_assert(kDepthSliceUndefined == wgpu::kDepthSliceUndefined);
    wca.depthSlice = ca.depthSlice;
    if (auto resolveTarget = lite_rtti_cast<TextureViewWGPU*>(ca.resolveTarget))
    {
      wca.resolveTarget = resolveTarget->m_wgpuTextureView;
    }
    wca.loadOp = (ca.loadOp == LoadOp::clear) ? wgpu::LoadOp::Clear
                                              : wgpu::LoadOp::Load;
    wca.storeOp = (ca.storeOp == StoreOp::store) ? wgpu::StoreOp::Store
                                                 : wgpu::StoreOp::Discard;
    std::array<uint32_t, 4> whole;
    // Dawn refuses a NaN, which the other backends clear to zero.
    if (integerClearColor(ca, whole))
    {
      wca.clearValue = {
          double(whole[0]),
          double(whole[1]),
          double(whole[2]),
          double(whole[3])};
    }
    else
    {
      wca.clearValue =
          {ca.clearColor.r, ca.clearColor.g, ca.clearColor.b, ca.clearColor.a};
    }
  }

  // Depth/stencil attachment.
  wgpu::RenderPassDepthStencilAttachment depthStencilAttachment{};
  wgpu::RenderPassDepthStencilAttachment* pDepthStencil = nullptr;
  if (desc.depthStencil.view)
  {
    const auto& ds = desc.depthStencil;
    auto view = lite_rtti_cast<TextureViewWGPU*>(ds.view);
    assert(view != nullptr);
    depthStencilAttachment.view = view->m_wgpuTextureView;
    depthStencilAttachment.depthLoadOp = (ds.depthLoadOp == LoadOp::clear)
                                             ? wgpu::LoadOp::Clear
                                             : wgpu::LoadOp::Load;
    depthStencilAttachment.depthStoreOp = (ds.depthStoreOp == StoreOp::store)
                                              ? wgpu::StoreOp::Store
                                              : wgpu::StoreOp::Discard;
    depthStencilAttachment.depthClearValue = ds.depthClearValue;
    // Only set stencil ops when the texture has a stencil aspect.
    // Dawn validates that stencil ops must not be set on depth-only
    // formats.
    TextureFormat fmt = ds.view->texture()->format();
    bool hasStencil =
        (fmt == TextureFormat::depth24plusStencil8 ||
         fmt == TextureFormat::depth32floatStencil8);
    if (hasStencil)
    {
      depthStencilAttachment.stencilLoadOp = (ds.stencilLoadOp == LoadOp::clear)
                                                 ? wgpu::LoadOp::Clear
                                                 : wgpu::LoadOp::Load;
      depthStencilAttachment.stencilStoreOp = (ds.stencilStoreOp ==
                                               StoreOp::store)
                                                  ? wgpu::StoreOp::Store
                                                  : wgpu::StoreOp::Discard;
      depthStencilAttachment.stencilClearValue = ds.stencilClearValue;
    }
    else
    {
      depthStencilAttachment.stencilReadOnly = true;
    }
    pDepthStencil = &depthStencilAttachment;
  }

  wgpu::RenderPassDescriptor passDesc{};
  passDesc.label = desc.label;
  passDesc.colorAttachmentCount = desc.colorCount;
  passDesc.colorAttachments = colorAttachments;
  passDesc.depthStencilAttachment = pDepthStencil;

  // Every attachment of a pass has the same size.
  for (uint32_t i = 0; i < desc.colorCount && pass->m_targetWidth == 0; ++i)
  {
    if (const TextureView* view = desc.colorAttachments[i].view)
    {
      pass->m_targetWidth = view->width();
      pass->m_targetHeight = view->height();
    }
  }
  if (pass->m_targetWidth == 0 && desc.depthStencil.view != nullptr)
  {
    pass->m_targetWidth = desc.depthStencil.view->width();
    pass->m_targetHeight = desc.depthStencil.view->height();
  }

  pass->m_wgpuPassEncoder = m_wgpuCommandEncoder.BeginRenderPass(&passDesc);
  m_wgpuPassOpen = true;
  m_wgpuFrameHasPass = true;

  return pass;
}

// ============================================================================
// wrapCanvasTexture
// ============================================================================

rcp<TextureView> ContextWGPU::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return wrapRenderTarget(canvas->renderTarget());
}

rcp<TextureView> ContextWGPU::wrapRenderTarget(gpu::RenderTarget* target)
{
  auto* wgpuTarget = static_cast<gpu::RenderTargetWebGPU*>(target);
  if (wgpuTarget == nullptr || !wgpuTarget->targetTextureView())
  {
    return nullptr;
  }

  // Derive the ore format from the actual WebGPU surface format so any MSAA
  // texture created from this descriptor matches the resolve target exactly.
  auto wgpuFmt = wgpuTarget->framebufferFormat();
  TextureFormat oreFormat;
  switch (wgpuFmt)
  {
    case wgpu::TextureFormat::BGRA8Unorm:
      oreFormat = TextureFormat::bgra8unorm;
      break;
    case wgpu::TextureFormat::RGBA16Float:
      oreFormat = TextureFormat::rgba16float;
      break;
    case wgpu::TextureFormat::RGB10A2Unorm:
      oreFormat = TextureFormat::rgb10a2unorm;
      break;
    default:
      oreFormat = TextureFormat::rgba8unorm;
      break;
  }

  TextureDesc texDesc{};
  texDesc.width = target->width();
  texDesc.height = target->height();
  texDesc.format = oreFormat;
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = true;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  // Borrow the WebGPU texture — the RenderCanvas owns it.
  auto texture = rcp<TextureWGPU>(new TextureWGPU(texDesc));
  texture->m_wgpuTexture = wgpuTarget->targetTexture();

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewWGPU>(
      new TextureViewWGPU(std::move(texture), viewDesc));
  view->m_wgpuTextureView = wgpuTarget->targetTextureView();

  return view;
}

rcp<TextureView> ContextWGPU::wrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  if (!gpuTex)
    return nullptr;

  // nativeHandle() returns the raw WGPUTexture handle.
  WGPUTexture rawTex = static_cast<WGPUTexture>(gpuTex->nativeHandle());
  if (!rawTex)
    return nullptr;

  // Acquire takes ownership (will release on destruction). Since we're
  // borrowing, AddRef/Reference first so the original owner's ref is
  // preserved. Use the same version guard as the rest of the codebase.
#if (defined(RIVE_WEBGPU) && RIVE_WEBGPU > 1) ||                               \
    (defined(RIVE_DAWN) && !defined(RIVE_WAGYU))
  wgpuTextureAddRef(rawTex);
#else
  wgpuTextureReference(rawTex);
#endif
  wgpu::Texture wgpuTex = wgpu::Texture::Acquire(rawTex);
  // Image textures carry a generated mip chain; sample all of it.
  uint32_t mipCount = wgpuTex.GetMipLevelCount();
  if (mipCount == 0)
  {
    mipCount = 1;
  }

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = TextureFormat::rgba8unorm; // Images decode to RGBA8.
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = false;
  texDesc.numMipmaps = mipCount;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureWGPU>(new TextureWGPU(texDesc));
  texture->m_wgpuTexture = wgpuTex; // Borrow.

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = mipCount;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewWGPU>(
      new TextureViewWGPU(std::move(texture), viewDesc));
  // Create a wgpu::TextureView for sampling.
  wgpu::TextureViewDescriptor tvd{};
  tvd.format = wgpu::TextureFormat::RGBA8Unorm;
  tvd.dimension = wgpu::TextureViewDimension::e2D;
  tvd.baseMipLevel = 0;
  tvd.mipLevelCount = mipCount;
  tvd.baseArrayLayer = 0;
  tvd.arrayLayerCount = 1;
  view->m_wgpuTextureView = wgpuTex.CreateView(&tvd);

  return view;
}

} // namespace rive::ore
