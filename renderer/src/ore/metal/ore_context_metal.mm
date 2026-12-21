/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_metal.hpp"
#include "ore_bind_group_metal.hpp"
#include "ore_compute_metal.hpp"
#include "ore_buffer_metal.hpp"
#include "ore_pipeline_metal.hpp"
#include "ore_render_pass_metal.hpp"
#include "ore_sampler_metal.hpp"
#include "ore_shader_module_metal.hpp"
#include "ore_texture_metal.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/metal/render_context_metal_impl.h"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "rive/rive_types.hpp"

#include <cstring>
#include <deque>
#include <string>

#import <Metal/Metal.h>

namespace rive::ore
{

// ============================================================================
// Enum → Metal conversion helpers
// ============================================================================

static MTLPixelFormat oreFormatToMTL(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::r8unorm:
      return MTLPixelFormatR8Unorm;
    case TextureFormat::rg8unorm:
      return MTLPixelFormatRG8Unorm;
    case TextureFormat::rgba8unorm:
      return MTLPixelFormatRGBA8Unorm;
    case TextureFormat::rgba8snorm:
      return MTLPixelFormatRGBA8Snorm;
    case TextureFormat::bgra8unorm:
      return MTLPixelFormatBGRA8Unorm;
    case TextureFormat::rgba16float:
      return MTLPixelFormatRGBA16Float;
    case TextureFormat::rg16float:
      return MTLPixelFormatRG16Float;
    case TextureFormat::r16float:
      return MTLPixelFormatR16Float;
    case TextureFormat::rgba32float:
      return MTLPixelFormatRGBA32Float;
    case TextureFormat::rg32float:
      return MTLPixelFormatRG32Float;
    case TextureFormat::r32float:
      return MTLPixelFormatR32Float;
    case TextureFormat::rgb10a2unorm:
      return MTLPixelFormatRGB10A2Unorm;
    case TextureFormat::r11g11b10float:
      return MTLPixelFormatRG11B10Float;
    case TextureFormat::depth16unorm:
      return MTLPixelFormatDepth16Unorm;
    case TextureFormat::depth24plusStencil8:
#if TARGET_OS_OSX && !TARGET_CPU_ARM64
      return MTLPixelFormatDepth24Unorm_Stencil8;
#else
      // Only Intel macs support Depth24Unorm.
      return MTLPixelFormatDepth32Float_Stencil8;
#endif
    case TextureFormat::depth32float:
      return MTLPixelFormatDepth32Float;
    case TextureFormat::depth32floatStencil8:
      return MTLPixelFormatDepth32Float_Stencil8;
    case TextureFormat::bc1unorm:
#if TARGET_OS_OSX || (__IPHONE_OS_VERSION_MAX_ALLOWED >= 160400)
      if (@available(iOS 16.4, tvOS 16.4, *))
        return MTLPixelFormatBC1_RGBA;
#endif
      return MTLPixelFormatInvalid;
    case TextureFormat::bc3unorm:
#if TARGET_OS_OSX || (__IPHONE_OS_VERSION_MAX_ALLOWED >= 160400)
      if (@available(iOS 16.4, tvOS 16.4, *))
        return MTLPixelFormatBC3_RGBA;
#endif
      return MTLPixelFormatInvalid;
    case TextureFormat::bc7unorm:
#if TARGET_OS_OSX || (__IPHONE_OS_VERSION_MAX_ALLOWED >= 160400)
      if (@available(iOS 16.4, tvOS 16.4, *))
        return MTLPixelFormatBC7_RGBAUnorm;
#endif
      return MTLPixelFormatInvalid;
    case TextureFormat::etc2rgb8:
      return MTLPixelFormatETC2_RGB8;
    case TextureFormat::etc2rgba8:
      return MTLPixelFormatEAC_RGBA8;
    case TextureFormat::astc4x4:
      return MTLPixelFormatASTC_4x4_LDR;
    case TextureFormat::astc6x6:
      return MTLPixelFormatASTC_6x6_LDR;
    case TextureFormat::astc8x8:
      return MTLPixelFormatASTC_8x8_LDR;
    case TextureFormat::r32uint:
      return MTLPixelFormatR32Uint;
    case TextureFormat::rg32uint:
      return MTLPixelFormatRG32Uint;
    case TextureFormat::rgba8uint:
      return MTLPixelFormatRGBA8Uint;
  }
  RIVE_UNREACHABLE();
}

static MTLTextureType oreTextureTypeToMTL(TextureType type)
{
  switch (type)
  {
    case TextureType::texture2D:
      return MTLTextureType2D;
    case TextureType::cube:
      return MTLTextureTypeCube;
    case TextureType::texture3D:
      return MTLTextureType3D;
    case TextureType::array2D:
      return MTLTextureType2DArray;
  }
  RIVE_UNREACHABLE();
}

static MTLSamplerMinMagFilter oreFilterToMTL(Filter filter)
{
  switch (filter)
  {
    case Filter::nearest:
      return MTLSamplerMinMagFilterNearest;
    case Filter::linear:
      return MTLSamplerMinMagFilterLinear;
  }
  RIVE_UNREACHABLE();
}

static MTLSamplerMipFilter oreMipFilterToMTL(Filter filter)
{
  switch (filter)
  {
    case Filter::nearest:
      return MTLSamplerMipFilterNearest;
    case Filter::linear:
      return MTLSamplerMipFilterLinear;
  }
  RIVE_UNREACHABLE();
}

static MTLSamplerAddressMode oreWrapToMTL(WrapMode mode)
{
  switch (mode)
  {
    case WrapMode::repeat:
      return MTLSamplerAddressModeRepeat;
    case WrapMode::mirrorRepeat:
      return MTLSamplerAddressModeMirrorRepeat;
    case WrapMode::clampToEdge:
      return MTLSamplerAddressModeClampToEdge;
  }
  RIVE_UNREACHABLE();
}

static MTLCompareFunction oreCompareFunctionToMTL(CompareFunction fn)
{
  switch (fn)
  {
    case CompareFunction::none:
      return MTLCompareFunctionNever; // Should not be called for none.
    case CompareFunction::never:
      return MTLCompareFunctionNever;
    case CompareFunction::less:
      return MTLCompareFunctionLess;
    case CompareFunction::equal:
      return MTLCompareFunctionEqual;
    case CompareFunction::lessEqual:
      return MTLCompareFunctionLessEqual;
    case CompareFunction::greater:
      return MTLCompareFunctionGreater;
    case CompareFunction::notEqual:
      return MTLCompareFunctionNotEqual;
    case CompareFunction::greaterEqual:
      return MTLCompareFunctionGreaterEqual;
    case CompareFunction::always:
      return MTLCompareFunctionAlways;
  }
  RIVE_UNREACHABLE();
}

static MTLLoadAction oreLoadOpToMTL(LoadOp op)
{
  switch (op)
  {
    case LoadOp::clear:
      return MTLLoadActionClear;
    case LoadOp::load:
      return MTLLoadActionLoad;
    case LoadOp::dontCare:
      return MTLLoadActionDontCare;
  }
  RIVE_UNREACHABLE();
}

static MTLStoreAction oreStoreOpToMTL(StoreOp op)
{
  switch (op)
  {
    case StoreOp::store:
      return MTLStoreActionStore;
    case StoreOp::discard:
      return MTLStoreActionDontCare;
  }
  RIVE_UNREACHABLE();
}

static MTLBlendFactor oreBlendFactorToMTL(BlendFactor f)
{
  switch (f)
  {
    case BlendFactor::zero:
      return MTLBlendFactorZero;
    case BlendFactor::one:
      return MTLBlendFactorOne;
    case BlendFactor::srcColor:
      return MTLBlendFactorSourceColor;
    case BlendFactor::oneMinusSrcColor:
      return MTLBlendFactorOneMinusSourceColor;
    case BlendFactor::srcAlpha:
      return MTLBlendFactorSourceAlpha;
    case BlendFactor::oneMinusSrcAlpha:
      return MTLBlendFactorOneMinusSourceAlpha;
    case BlendFactor::dstColor:
      return MTLBlendFactorDestinationColor;
    case BlendFactor::oneMinusDstColor:
      return MTLBlendFactorOneMinusDestinationColor;
    case BlendFactor::dstAlpha:
      return MTLBlendFactorDestinationAlpha;
    case BlendFactor::oneMinusDstAlpha:
      return MTLBlendFactorOneMinusDestinationAlpha;
    case BlendFactor::srcAlphaSaturated:
      return MTLBlendFactorSourceAlphaSaturated;
    case BlendFactor::blendColor:
      return MTLBlendFactorBlendColor;
    case BlendFactor::oneMinusBlendColor:
      return MTLBlendFactorOneMinusBlendColor;
  }
  RIVE_UNREACHABLE();
}

static MTLBlendOperation oreBlendOpToMTL(BlendOp op)
{
  switch (op)
  {
    case BlendOp::add:
      return MTLBlendOperationAdd;
    case BlendOp::subtract:
      return MTLBlendOperationSubtract;
    case BlendOp::reverseSubtract:
      return MTLBlendOperationReverseSubtract;
    case BlendOp::min:
      return MTLBlendOperationMin;
    case BlendOp::max:
      return MTLBlendOperationMax;
  }
  RIVE_UNREACHABLE();
}

static MTLStencilOperation oreStencilOpToMTL(StencilOp op)
{
  switch (op)
  {
    case StencilOp::keep:
      return MTLStencilOperationKeep;
    case StencilOp::zero:
      return MTLStencilOperationZero;
    case StencilOp::replace:
      return MTLStencilOperationReplace;
    case StencilOp::incrementClamp:
      return MTLStencilOperationIncrementClamp;
    case StencilOp::decrementClamp:
      return MTLStencilOperationDecrementClamp;
    case StencilOp::invert:
      return MTLStencilOperationInvert;
    case StencilOp::incrementWrap:
      return MTLStencilOperationIncrementWrap;
    case StencilOp::decrementWrap:
      return MTLStencilOperationDecrementWrap;
  }
  RIVE_UNREACHABLE();
}

static MTLVertexFormat oreVertexFormatToMTL(VertexFormat fmt)
{
  switch (fmt)
  {
    case VertexFormat::float1:
      return MTLVertexFormatFloat;
    case VertexFormat::float2:
      return MTLVertexFormatFloat2;
    case VertexFormat::float3:
      return MTLVertexFormatFloat3;
    case VertexFormat::float4:
      return MTLVertexFormatFloat4;
    case VertexFormat::uint8x4:
      return MTLVertexFormatUChar4;
    case VertexFormat::sint8x4:
      return MTLVertexFormatChar4;
    case VertexFormat::unorm8x4:
      return MTLVertexFormatUChar4Normalized;
    case VertexFormat::snorm8x4:
      return MTLVertexFormatChar4Normalized;
    case VertexFormat::uint16x2:
      return MTLVertexFormatUShort2;
    case VertexFormat::sint16x2:
      return MTLVertexFormatShort2;
    case VertexFormat::unorm16x2:
      return MTLVertexFormatUShort2Normalized;
    case VertexFormat::snorm16x2:
      return MTLVertexFormatShort2Normalized;
    case VertexFormat::uint16x4:
      return MTLVertexFormatUShort4;
    case VertexFormat::sint16x4:
      return MTLVertexFormatShort4;
    case VertexFormat::float16x2:
      return MTLVertexFormatHalf2;
    case VertexFormat::float16x4:
      return MTLVertexFormatHalf4;
    case VertexFormat::uint32:
      return MTLVertexFormatUInt;
  }
  RIVE_UNREACHABLE();
}

static MTLColorWriteMask oreColorWriteMaskToMTL(ColorWriteMask mask)
{
  MTLColorWriteMask mtl = MTLColorWriteMaskNone;
  if ((mask & ColorWriteMask::red) != ColorWriteMask::none)
    mtl |= MTLColorWriteMaskRed;
  if ((mask & ColorWriteMask::green) != ColorWriteMask::none)
    mtl |= MTLColorWriteMaskGreen;
  if ((mask & ColorWriteMask::blue) != ColorWriteMask::none)
    mtl |= MTLColorWriteMaskBlue;
  if ((mask & ColorWriteMask::alpha) != ColorWriteMask::none)
    mtl |= MTLColorWriteMaskAlpha;
  return mtl;
}

// A later buffer's attribute replaces an earlier one at the same slot.
static bool readsVertexBuffer(
    MTLVertexDescriptor* vd, const VertexBufferLayout& layout, uint32_t index)
{
  for (uint32_t i = 0; i < layout.attributeCount; ++i)
  {
    if (vd.attributes[layout.attributes[i].shaderSlot].bufferIndex == index)
      return true;
  }
  return false;
}

// From kMetalVertexBufferBase up and then below it, skipping the slots the
// pipeline binds a buffer at.
static bool placeVertexBuffers(
    const BindingMap& map, uint32_t count, uint8_t* indices)
{
  if (count > kMaxVertexBufferSlots)
    return false;
  uint32_t taken = 0;
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& e = map.at(i);
    const uint16_t
        slot = e.backendSlot[static_cast<size_t>(BindingMap::Stage::VS)];
    if (slotSpace(e.kind) == SlotSpace::buffer &&
        slot < kMetalReservedBufferSlot)
      taken |= 1u << slot;
  }
  uint32_t placed = 0;
  for (uint32_t i = 0; i < kMetalReservedBufferSlot && placed < count; ++i)
  {
    const uint32_t index = (kMetalVertexBufferBase + i) %
                           kMetalReservedBufferSlot;
    if ((taken & (1u << index)) == 0)
      indices[placed++] = static_cast<uint8_t>(index);
  }
  return placed == count;
}

static TextureFormat mtlFormatToOre(MTLPixelFormat fmt)
{
  switch (fmt)
  {
    case MTLPixelFormatRGBA8Unorm:
      return TextureFormat::rgba8unorm;
    case MTLPixelFormatBGRA8Unorm:
      return TextureFormat::bgra8unorm;
    case MTLPixelFormatRGBA16Float:
      return TextureFormat::rgba16float;
    case MTLPixelFormatRGB10A2Unorm:
      return TextureFormat::rgb10a2unorm;
    default:
      return TextureFormat::rgba8unorm;
  }
}

// ============================================================================
// Metal implementation helpers (inline)
// Shared between metal-only and metal+gl builds.
// ============================================================================

// WebGPU's default, or what an older device allows where that is less.
static uint32_t atMost(uint32_t webgpu, NSUInteger device)
{
  return static_cast<uint32_t>(std::min<NSUInteger>(webgpu, device));
}

inline void ContextMetal::mtlPopulateFeatures(id<MTLDevice> device)
{
  Features& f = m_features;
  f.colorBufferFloat = true;
  f.colorBufferHalfFloat = true;
  f.colorBufferPackedFloat = true;
  f.integerTextures = true;
  f.storageTextures = true;
  f.storageTextureRead = device.readWriteTextureSupport !=
                         MTLReadWriteTextureTierNone;
  f.textureCopy = true;
  f.textureCopyPastLevelEdge = true;
  f.bufferReadback = true;
  f.textureReadback = true;
  f.perTargetBlend = true;
  f.perTargetWriteMask = true;
  f.textureViewSampling = true;
  f.drawBaseInstance = true;
  f.depthBiasClamp = true;
  // The simulator's device aborts on setDepthClipMode.
  f.depthClipControl = !TARGET_OS_SIMULATOR;
  if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
  {
    f.float32Filterable = device.supports32BitFloatFiltering;
  }
  f.anisotropicFiltering = true;
  f.texture3D = true;
  f.depthSlice = true;
  f.textureArrays = true;
  if (@available(macOS 10.15.4, iOS 13.0, tvOS 13.0, *))
  {
    f.multiview = [device supportsVertexAmplificationCount:kMultiviewViews];
  }
  if (@available(macOS 10.14, iOS 14.0, tvOS 14.0, *))
  {
    f.multisampledArrays = true;
  }
  f.multisampledTextureRead = true;
  f.computeShaders = true;
  f.storageBuffers = true;
  // An A8 reads no arguments from a buffer, nor does the simulator.
  const bool indirect = [device supportsFamily:MTLGPUFamilyApple3] ||
                        [device supportsFamily:MTLGPUFamilyMac2];
  f.indirectDraw = indirect;
  f.indirectDispatch = indirect;
  const MTLSize threads = device.maxThreadsPerThreadgroup;
  f.maxComputeWorkgroupSizeX = atMost(256, threads.width);
  f.maxComputeWorkgroupSizeY = atMost(256, threads.height);
  f.maxComputeWorkgroupSizeZ = atMost(64, threads.depth);
  f.maxComputeInvocationsPerWorkgroup = 256;
  f.maxComputeWorkgroupStorageSize = atMost(
      16384, device.maxThreadgroupMemoryLength);
  f.maxComputeWorkgroupsPerDimension = 65535;

#if defined(RIVE_IOS) || defined(RIVE_IOS_SIMULATOR)
  f.bc = false;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 160400
  if (@available(iOS 16.4, tvOS 16.4, *))
  {
    f.bc = device.supportsBCTextureCompression;
  }
#endif
  f.etc2 = true;
  f.astc = true;
#else
  f.bc = true;
  f.etc2 = false;
  f.astc = false;
#endif

  f.maxColorAttachments = kMaxColorAttachments;
  f.maxTextureSize2D = 16384;
  f.maxTextureSizeCube = 16384;
  f.maxTextureSize3D = 2048;
  f.maxUniformBufferSize = 256 * 1024;
  f.maxVertexAttributes = 31;
  f.maxSamplers = 16;

  // Query the actual MSAA sample count limit from the device.
  f.maxSamples = 1;
  for (uint32_t sc : {8u, 4u, 2u})
  {
    if ([device supportsTextureSampleCount:sc])
    {
      f.maxSamples = sc;
      break;
    }
  }
}

inline rcp<Buffer> ContextMetal::mtlMakeBuffer(const BufferDesc& desc)
{
  auto buffer = rcp<BufferMetal>(new BufferMetal(desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;
  buffer->m_ctx = this;
  id<MTLBuffer> mtlBuffer;
  if (desc.data)
  {
    mtlBuffer = [m_mtlDevice newBufferWithBytes:desc.data
                                         length:desc.size
                                        options:MTLResourceStorageModeShared];
    buffer->noteWritten(desc.size);
  }
  else
  {
    mtlBuffer = [m_mtlDevice newBufferWithLength:desc.size
                                         options:MTLResourceStorageModeShared];
  }
  if (mtlBuffer == nil)
    return nullptr; // Allocation failed.
  if (desc.label)
  {
    mtlBuffer.label = @(desc.label);
    buffer->m_label = desc.label;
  }
  buffer->m_pool.push_back({mtlBuffer, 0});
  return buffer;
}

static bool isAppleGPU(id<MTLDevice> device)
{
#if defined(RIVE_MACOSX)
  return [device supportsFamily:MTLGPUFamilyApple1];
#else
  return true;
#endif
}

// Shared textures are only allowed on Apple family GPUs. Intel/discrete Macs
// need Managed, an enum that doesn't exist on iOS.
static MTLStorageMode uploadableTextureStorageMode(id<MTLDevice> device)
{
#if defined(RIVE_MACOSX)
  if (!isAppleGPU(device))
    return MTLStorageModeManaged;
#endif
  return MTLStorageModeShared;
}

inline rcp<Texture> ContextMetal::mtlMakeTexture(const TextureDesc& desc)
{
  // Metal has no BC formats before iOS 16.4, and some devices lack them
  // after it.
  if (!m_features.bc && textureFormatIsBC(desc.format))
  {
    setLastError("GPUTexture.new: BC formats need the bc feature");
    return nullptr;
  }
  MTLTextureDescriptor* td = [[MTLTextureDescriptor alloc] init];

  bool isMSAA = desc.sampleCount > 1 && desc.type == TextureType::texture2D;
  td.textureType = isMSAA ? MTLTextureType2DMultisample
                          : oreTextureTypeToMTL(desc.type);
  if (@available(macOS 10.14, iOS 14.0, tvOS 14.0, *))
  {
    if (desc.sampleCount > 1 && desc.type == TextureType::array2D)
    {
      td.textureType = MTLTextureType2DMultisampleArray;
    }
  }
  td.pixelFormat = oreFormatToMTL(desc.format);
  td.width = desc.width;
  td.height = desc.height;
  td.mipmapLevelCount = isMSAA ? 1 : desc.numMipmaps;
  td.sampleCount = desc.sampleCount;
  // Apple GPUs sample a volume slower from Shared storage or with lossless
  // compression on. Block compressed volumes are unmeasured and stay Shared.
  const bool private3D = !desc.renderTarget &&
                         desc.type == TextureType::texture3D &&
                         textureFormatBytesPerTexel(desc.format) != 0 &&
                         isAppleGPU(m_mtlDevice);
  // Private everywhere, as Metal asks of a depth texture off Apple GPUs.
  const bool privateDepth = textureFormatIsDepthStencil(desc.format);
  td.storageMode = (desc.renderTarget || private3D || privateDepth)
                       // Render targets use Private storage too; there,
                       // "replaceRegion" (CPU upload) is undefined.
                       ? MTLStorageModePrivate
                       : uploadableTextureStorageMode(m_mtlDevice);
  td.allowGPUOptimizedContents = !private3D;
  td.usage = MTLTextureUsageShaderRead;

  if (desc.type == TextureType::texture3D)
  {
    td.depth = desc.depthOrArrayLayers;
    td.arrayLength = 1;
  }
  else if (desc.type == TextureType::array2D)
  {
    td.depth = 1;
    td.arrayLength = desc.depthOrArrayLayers;
  }
  else if (desc.type == TextureType::cube)
  {
    td.depth = 1;
    td.arrayLength = 1;
  }
  else
  {
    td.depth = 1;
    td.arrayLength = 1;
  }

  // Zeros reach a depth or a multisampled texture only as a clear.
  if (desc.renderTarget || textureFormatIsDepthStencil(desc.format) ||
      desc.sampleCount > 1)
  {
    td.usage |= MTLTextureUsageRenderTarget;
  }
  if (desc.storageBinding)
  {
    td.usage |= MTLTextureUsageShaderWrite;
  }

  TextureFormat fmt = desc.format;
  if (fmt == TextureFormat::depth24plusStencil8 ||
      fmt == TextureFormat::depth32floatStencil8)
  {
    td.usage |= MTLTextureUsagePixelFormatView;
  }

  auto texture = rcp<TextureMetal>(new TextureMetal(desc));
  texture->m_mtlOreContext = this;
#if RIVE_OBJC_EXCEPTIONS
  @try
  {
    texture->m_mtlTexture = [m_mtlDevice newTextureWithDescriptor:td];
  }
  @catch (NSException* e)
  {
    NSLog(@"RIVE ORE: makeTexture exception: %@", e.reason ?: @"unknown");
    return nullptr;
  }
#else
  texture->m_mtlTexture = [m_mtlDevice newTextureWithDescriptor:td];
#endif
  if (texture->m_mtlTexture == nil)
  {
    NSLog(@"RIVE ORE: makeTexture: newTextureWithDescriptor returned nil");
    return nullptr;
  }
  if (desc.label)
  {
    texture->m_mtlTexture.label = @(desc.label);
  }
  texture->nothingFilled();
  // An open pass may read it at once.
  if (m_openEncoders != 0)
    texture->zeroUnfilled();
  else
    m_newTextures.push_back(texture);
  return texture;
}

// The most a mip's zeros are staged in at once. A row is never larger.
static constexpr NSUInteger kZeroBandBytes = 4 << 20;

static void clearToZero(
    MTLRenderPassAttachmentDescriptor* attachment,
    id<MTLTexture> texture,
    uint32_t mip,
    uint32_t layer,
    uint32_t plane)
{
  attachment.texture = texture;
  attachment.level = mip;
  attachment.slice = layer;
  attachment.depthPlane = plane;
  attachment.loadAction = MTLLoadActionClear;
  attachment.storeAction = MTLStoreActionStore;
}

void ContextMetal::mtlZero(TextureMetal* texture, uint32_t mip, uint32_t layer)
{
  id<MTLTexture> mtl = texture->mtlTexture();
  const TextureFormat format = texture->format();
  const uint32_t depth = texture->mipDepth(mip);
  // Nothing has used these texels, so the zeros may run ahead of an open
  // frame.
  id<MTLCommandBuffer> commands = [m_mtlQueue commandBuffer];
  if ((mtl.usage & MTLTextureUsageRenderTarget) != 0)
  {
    for (uint32_t plane = 0; plane < depth; ++plane)
    {
      MTLRenderPassDescriptor*
          pass = [MTLRenderPassDescriptor renderPassDescriptor];
      if (textureFormatIsDepthStencil(format))
      {
        clearToZero(pass.depthAttachment, mtl, mip, layer, plane);
        pass.depthAttachment.clearDepth = 0;
        if (textureFormatHasStencil(format))
          clearToZero(pass.stencilAttachment, mtl, mip, layer, plane);
      }
      else
      {
        clearToZero(pass.colorAttachments[0], mtl, mip, layer, plane);
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
      }
      [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
    }
  }
  else
  {
    const uint32_t side = textureFormatBlockSide(format);
    const uint32_t width = std::max(1u, texture->width() >> mip);
    const uint32_t height = std::max(1u, texture->height() >> mip);
    const NSUInteger rowBytes = NSUInteger(width + side - 1) / side *
                                textureFormatBlockBytes(format);
    const uint32_t blockRows = (height + side - 1) / side;
    // In bands, so a large mip needs no buffer of its own size.
    const uint32_t bandRows = static_cast<uint32_t>(std::min<NSUInteger>(
        blockRows, std::max<NSUInteger>(1, kZeroBandBytes / rowBytes)));
    // Metal makes a buffer zeroed.
    id<MTLBuffer> zeros = [m_mtlDevice
        newBufferWithLength:rowBytes * bandRows
                    options:MTLResourceStorageModeShared];
    if (zeros == nil)
    {
      setLastError("out of memory zeroing a new texture");
      return;
    }
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    for (uint32_t plane = 0; plane < depth; ++plane)
    {
      for (uint32_t row = 0; row < blockRows; row += bandRows)
      {
        const uint32_t rows = std::min(bandRows, blockRows - row);
        const uint32_t top = row * side;
        [blit copyFromBuffer:zeros
                   sourceOffset:0
              sourceBytesPerRow:rowBytes
            sourceBytesPerImage:rowBytes * rows
                     sourceSize:MTLSizeMake(
                                    width,
                                    std::min(rows * side, height - top),
                                    1)
                      toTexture:mtl
               destinationSlice:layer
               destinationLevel:mip
              destinationOrigin:MTLOriginMake(0, top, plane)];
      }
    }
    [blit endEncoding];
  }
  [commands commit];
}

inline rcp<TextureView> ContextMetal::mtlMakeTextureView(
    const TextureViewDesc& desc)
{
  auto tex = lite_rtti_cast<TextureMetal*>(desc.texture);
  assert(tex != nullptr);

  auto view = rcp<TextureViewMetal>(new TextureViewMetal(ref_rcp(tex), desc));

  // Multisampled textures are only ever viewed whole.
  if (tex->m_mtlTexture.sampleCount > 1)
    return view;

  MTLTextureType viewType;
  switch (desc.dimension)
  {
    case TextureViewDimension::texture2D:
      viewType = MTLTextureType2D;
      break;
    case TextureViewDimension::cube:
      viewType = MTLTextureTypeCube;
      break;
    case TextureViewDimension::texture3D:
      viewType = MTLTextureType3D;
      break;
    case TextureViewDimension::array2D:
      viewType = MTLTextureType2DArray;
      break;
    case TextureViewDimension::cubeArray:
      viewType = MTLTextureTypeCubeArray;
      break;
  }

  NSRange mipRange = NSMakeRange(desc.baseMipLevel, desc.mipCount);
  NSRange sliceRange = NSMakeRange(desc.baseLayer, desc.layerCount);

  view->m_mtlTextureView = [tex->m_mtlTexture
      newTextureViewWithPixelFormat:tex->m_mtlTexture.pixelFormat
                        textureType:viewType
                             levels:mipRange
                             slices:sliceRange];
  return view;
}

inline rcp<Sampler> ContextMetal::mtlMakeSampler(const SamplerDesc& desc)
{
  MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
  sd.minFilter = oreFilterToMTL(desc.minFilter);
  sd.magFilter = oreFilterToMTL(desc.magFilter);
  sd.mipFilter = oreMipFilterToMTL(desc.mipmapFilter);
  sd.sAddressMode = oreWrapToMTL(desc.wrapU);
  sd.tAddressMode = oreWrapToMTL(desc.wrapV);
  sd.rAddressMode = oreWrapToMTL(desc.wrapW);
  sd.lodMinClamp = desc.minLod;
  sd.lodMaxClamp = desc.maxLod;
  sd.maxAnisotropy = desc.maxAnisotropy;

  if (desc.compare != CompareFunction::none)
  {
    sd.compareFunction = oreCompareFunctionToMTL(desc.compare);
  }

  if (desc.label)
  {
    sd.label = @(desc.label);
  }

  auto sampler = rcp<SamplerMetal>(new SamplerMetal());
  sampler->m_mtlSampler = [m_mtlDevice newSamplerStateWithDescriptor:sd];
  return sampler;
}

inline rcp<ShaderModule> ContextMetal::mtlMakeShaderModule(
    const ShaderModuleDesc& desc)
{
  auto module = rcp<ShaderModuleMetal>(new ShaderModuleMetal());

  NSError* err = nil;
  NSString* source = [[NSString alloc] initWithBytes:desc.code
                                              length:desc.codeSize
                                            encoding:NSUTF8StringEncoding];
  MTLCompileOptions* options = [MTLCompileOptions new];
  // Metal only guarantees @invariant outputs with this, and depth prepasses
  // need their positions to match exactly.
  if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
  {
    options.preserveInvariance = YES;
  }
  module->m_mtlLibrary = [m_mtlDevice newLibraryWithSource:source
          options:options error: &err];
  if (err != nil || module->m_mtlLibrary == nil)
  {
    NSLog(
        @"RIVE ORE: makeShaderModule error: %@",
        err ? err.localizedDescription : @"<nil>");
    return nullptr;
  }

  module->applyBindingMapFromDesc(desc);
  return module;
}

inline rcp<Pipeline> ContextMetal::mtlMakePipeline(
    const PipelineDesc& desc, std::string* outError)
{
  auto pipeline = rcp<PipelineMetal>(new PipelineMetal(desc));

  // --- Validate user-supplied layouts against shader binding map ---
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

  // --- Render Pipeline State ---
  MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];

  auto vertexModule = lite_rtti_cast<ShaderModuleMetal*>(desc.vertexModule);
  assert(vertexModule != nullptr);
  // Vertex function.
  if (vertexModule->m_mtlLibrary == nil)
  {
    if (outError)
      *outError = "vertex shader library is nil";
    return nullptr;
  }
  rpd.vertexFunction = [vertexModule->m_mtlLibrary
      newFunctionWithName:@(desc.vertexEntryPoint)];
  if (rpd.vertexFunction == nil)
  {
    std::string msg = std::string("vertex entry point '") +
                      desc.vertexEntryPoint + "' not found in shader library";
    NSLog(@"RIVE ORE: makePipeline: %s", msg.c_str());
    if (outError)
      *outError = msg;
    return nullptr;
  }
  // Fragment function. Depth-only pipelines leave it nil — Metal allows
  // a vertex-only pipeline that writes only depth.
  if (auto fragmentModule = lite_rtti_cast<ShaderModuleMetal*>(
          desc.fragmentModule))
  {
    if (fragmentModule->m_mtlLibrary == nil)
    {
      if (outError)
        *outError = "fragment shader library is nil";
      return nullptr;
    }
    rpd.fragmentFunction = [fragmentModule->m_mtlLibrary
        newFunctionWithName:@(desc.fragmentEntryPoint)];
    if (rpd.fragmentFunction == nil)
    {
      std::string msg = std::string("fragment entry point '") +
                        desc.fragmentEntryPoint +
                        "' not found in shader library";
      NSLog(@"RIVE ORE: makePipeline: %s", msg.c_str());
      if (outError)
        *outError = msg;
      return nullptr;
    }
  }

  if (!placeVertexBuffers(
          pipeline->m_bindingMap,
          desc.vertexBufferCount,
          pipeline->m_vertexBufferIndex))
  {
    const char* msg = "more vertex buffers than Metal has buffer slots free";
    if (outError)
      *outError = msg;
    else
      setLastError("GPUPipeline.new: %s", msg);
    return nullptr;
  }

  // Vertex descriptor.
  if (desc.vertexBufferCount > 0)
  {
    MTLVertexDescriptor* vd = [[MTLVertexDescriptor alloc] init];
    for (uint32_t bufIdx = 0; bufIdx < desc.vertexBufferCount; ++bufIdx)
    {
      const auto& layout = desc.vertexBuffers[bufIdx];
      uint32_t mtlBufIdx = pipeline->m_vertexBufferIndex[bufIdx];
      for (uint32_t attrIdx = 0; attrIdx < layout.attributeCount; ++attrIdx)
      {
        const auto& attr = layout.attributes[attrIdx];
        vd.attributes[attr.shaderSlot].format = oreVertexFormatToMTL(
            attr.format);
        vd.attributes[attr.shaderSlot].offset = attr.offset;
        vd.attributes[attr.shaderSlot].bufferIndex = mtlBufIdx;
      }
    }
    for (uint32_t bufIdx = 0; bufIdx < desc.vertexBufferCount; ++bufIdx)
    {
      const auto& layout = desc.vertexBuffers[bufIdx];
      uint32_t mtlBufIdx = pipeline->m_vertexBufferIndex[bufIdx];
      // Metal aborts on a layout no attribute reads.
      if (!readsVertexBuffer(vd, layout, mtlBufIdx))
        continue;
      vd.layouts[mtlBufIdx].stride = layout.stride;
      vd.layouts[mtlBufIdx]
          .stepFunction = layout.stepMode == VertexStepMode::instance
                              ? MTLVertexStepFunctionPerInstance
                              : MTLVertexStepFunctionPerVertex;
      vd.layouts[mtlBufIdx].stepRate = 1;
    }
    rpd.vertexDescriptor = vd;
  }

  // Color attachments.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ct = desc.colorTargets[i];
    rpd.colorAttachments[i].pixelFormat = oreFormatToMTL(ct.format);
    rpd.colorAttachments[i].writeMask = oreColorWriteMaskToMTL(ct.writeMask);

    if (ct.blendEnabled)
    {
      rpd.colorAttachments[i].blendingEnabled = YES;
      rpd.colorAttachments[i].sourceRGBBlendFactor = oreBlendFactorToMTL(
          ct.blend.srcColor);
      rpd.colorAttachments[i].destinationRGBBlendFactor = oreBlendFactorToMTL(
          ct.blend.dstColor);
      rpd.colorAttachments[i].rgbBlendOperation = oreBlendOpToMTL(
          ct.blend.colorOp);
      rpd.colorAttachments[i].sourceAlphaBlendFactor = oreBlendFactorToMTL(
          ct.blend.srcAlpha);
      rpd.colorAttachments[i].destinationAlphaBlendFactor = oreBlendFactorToMTL(
          ct.blend.dstAlpha);
      rpd.colorAttachments[i].alphaBlendOperation = oreBlendOpToMTL(
          ct.blend.alphaOp);
    }
  }

  // Depth/stencil attachment format. The format sentinel
  // (`rgba8unorm` = "no depth-stencil", per `ore_types.hpp`) is the
  // single source of truth — the depthCompare/depthWrite/stencil flags
  // configure how the attachment is *used*, not whether it exists.
  // Pre-fix this gated on the ops, so a stencil prepass with
  // `compare=always passOp=replace` (writes stencil but doesn't depth-
  // test or stencil-test) was treated as "no depth-stencil" and the
  // pipeline got `MTLPixelFormatInvalid`, mismatching the framebuffer
  // attachment at draw time.
  const bool hasDepthStencil = desc.depthStencil.format !=
                               TextureFormat::rgba8unorm;
  if (hasDepthStencil)
  {
    rpd.depthAttachmentPixelFormat = oreFormatToMTL(desc.depthStencil.format);
    if (desc.depthStencil.format == TextureFormat::depth24plusStencil8 ||
        desc.depthStencil.format == TextureFormat::depth32floatStencil8)
    {
      rpd.stencilAttachmentPixelFormat = oreFormatToMTL(
          desc.depthStencil.format);
    }
  }

  rpd.rasterSampleCount = desc.sampleCount;
  if (desc.multiview != 0)
  {
    if (@available(macOS 10.15.4, iOS 13.0, tvOS 13.0, *))
    {
      rpd.maxVertexAmplificationCount = desc.multiview;
    }
    // Metal asks what is rasterized of a pipeline that draws into layers.
    switch (desc.topology)
    {
      case PrimitiveTopology::pointList:
        rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
        break;
      case PrimitiveTopology::lineList:
      case PrimitiveTopology::lineStrip:
        rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassLine;
        break;
      default:
        rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
        break;
    }
  }

  if (desc.label)
  {
    rpd.label = @(desc.label);
  }

  NSError* pipelineErr = nil;
#if RIVE_OBJC_EXCEPTIONS
  @try
  {
    pipeline->m_mtlPipeline = [m_mtlDevice
        newRenderPipelineStateWithDescriptor:rpd
                                       error:&pipelineErr];
  }
  @catch (NSException* e)
  {
    NSString* msg = e.reason ?: @"unknown Metal exception";
    NSLog(@"RIVE ORE: makePipeline exception: %@", msg);
    if (outError)
      *outError = msg.UTF8String;
    return nullptr;
  }
#else
  pipeline->m_mtlPipeline = [m_mtlDevice
      newRenderPipelineStateWithDescriptor:rpd
                                     error:&pipelineErr];
#endif
  if (pipelineErr != nil || pipeline->m_mtlPipeline == nil)
  {
    NSString* msg = pipelineErr ? pipelineErr.localizedDescription
                                : @"nil pipeline, no error details";
    NSLog(@"RIVE ORE: makePipeline error: %@", msg);
    if (outError)
      *outError = msg.UTF8String;
    return nullptr;
  }

  // --- Depth/Stencil State ---
  MTLDepthStencilDescriptor* dsd = [[MTLDepthStencilDescriptor alloc] init];
  dsd.depthCompareFunction = oreCompareFunctionToMTL(
      desc.depthStencil.depthCompare);
  dsd.depthWriteEnabled = desc.depthStencil.depthWriteEnabled;

  // Stencil front.
  MTLStencilDescriptor* frontStencil = [[MTLStencilDescriptor alloc] init];
  frontStencil.stencilCompareFunction = oreCompareFunctionToMTL(
      desc.stencilFront.compare);
  frontStencil.stencilFailureOperation = oreStencilOpToMTL(
      desc.stencilFront.failOp);
  frontStencil.depthFailureOperation = oreStencilOpToMTL(
      desc.stencilFront.depthFailOp);
  frontStencil.depthStencilPassOperation = oreStencilOpToMTL(
      desc.stencilFront.passOp);
  frontStencil.readMask = desc.stencilReadMask;
  frontStencil.writeMask = desc.stencilWriteMask;
  dsd.frontFaceStencil = frontStencil;

  // Stencil back.
  MTLStencilDescriptor* backStencil = [[MTLStencilDescriptor alloc] init];
  backStencil.stencilCompareFunction = oreCompareFunctionToMTL(
      desc.stencilBack.compare);
  backStencil.stencilFailureOperation = oreStencilOpToMTL(
      desc.stencilBack.failOp);
  backStencil.depthFailureOperation = oreStencilOpToMTL(
      desc.stencilBack.depthFailOp);
  backStencil.depthStencilPassOperation = oreStencilOpToMTL(
      desc.stencilBack.passOp);
  backStencil.readMask = desc.stencilReadMask;
  backStencil.writeMask = desc.stencilWriteMask;
  dsd.backFaceStencil = backStencil;

  pipeline->m_mtlDepthStencil = [m_mtlDevice
      newDepthStencilStateWithDescriptor:dsd];

  return pipeline;
}

inline rcp<BindGroup> ContextMetal::mtlMakeBindGroup(const BindGroupDesc& desc)
{
  if (desc.layout == nullptr)
  {
    setLastError("GPUBindGroup.new: BindGroupDesc::layout is null");
    return nullptr;
  }
  if (std::string err; !validateBindGroupDesc(
          desc,
          &err,
          StorageBinding::bound,
          StorageBinding::bound,
          m_features.float32Filterable,
          m_features.maxUniformBufferSize))
  {
    setLastError("GPUBindGroup.new: %s", err.c_str());
    return nullptr;
  }
  BindGroupLayout* layout = desc.layout;
  const uint32_t groupIndex = layout->groupIndex();
  if (groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroup.new: layout->groupIndex %u out of range", groupIndex);
    return nullptr;
  }

  auto bg = rcp<BindGroupMetal>(new BindGroupMetal());
  bg->m_context = this;
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  bg->m_mtlBuffers.reserve(desc.uboCount);
  for (uint32_t i = 0; i < desc.uboCount; i++)
  {
    const auto& u = desc.ubos[i];
    auto* buf = lite_rtti_cast<BufferMetal*>(u.buffer);
    assert(buf);
    BindGroupMetal::MTLBufferBinding binding;
    binding.src = buf;
    binding.offset = u.offset;
    binding.binding = u.slot;
    binding.hasDynamicOffset = layout->hasDynamicOffset(u.slot);
    if (binding.hasDynamicOffset)
      bg->m_dynamicOffsetCount++;
    bg->m_mtlBuffers.push_back(binding);
    bg->m_retainedBuffers.push_back(ref_rcp(u.buffer));
  }
  // Sort UBOs by WGSL @binding so dynamicOffsets[] is consumed in
  // BindGroupLayout-entry order (WebGPU contract).
  std::sort(
      bg->m_mtlBuffers.begin(),
      bg->m_mtlBuffers.end(),
      [](const BindGroupMetal::MTLBufferBinding& a,
         const BindGroupMetal::MTLBufferBinding& b) {
        return a.binding < b.binding;
      });

  bg->m_mtlStorageBuffers.reserve(desc.storageBufferCount);
  for (uint32_t i = 0; i < desc.storageBufferCount; i++)
  {
    const BindGroupDesc::StorageEntry& entry = desc.storageBuffers[i];
    BindGroupMetal::MTLBufferBinding binding;
    binding.src = lite_rtti_cast<BufferMetal*>(entry.buffer);
    assert(binding.src);
    binding.offset = entry.offset;
    binding.size = entry.size != 0 ? entry.size
                                   : entry.buffer->size() - entry.offset;
    binding.binding = entry.slot;
    bg->m_mtlStorageBuffers.push_back(binding);
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  bg->m_mtlTextures.reserve(desc.textureCount);
  for (uint32_t i = 0; i < desc.textureCount; i++)
  {
    const auto& t = desc.textures[i];
    auto* view = lite_rtti_cast<TextureViewMetal*>(t.view);
    assert(view);
    BindGroupMetal::MTLTextureBinding binding;
    binding.texture = view->mtlTexture();
    binding.binding = t.slot;
    bg->m_mtlTextures.push_back(binding);
    bg->m_retainedViews.push_back(ref_rcp(t.view));
  }

  bg->m_mtlSamplers.reserve(desc.samplerCount);
  for (uint32_t i = 0; i < desc.samplerCount; i++)
  {
    const auto& s = desc.samplers[i];
    auto* samp = lite_rtti_cast<SamplerMetal*>(s.sampler);
    assert(samp);
    BindGroupMetal::MTLSamplerBinding binding;
    binding.sampler = samp->m_mtlSampler;
    binding.binding = s.slot;
    bg->m_mtlSamplers.push_back(binding);
    bg->m_retainedSamplers.push_back(ref_rcp(s.sampler));
  }

  return bg;
}

inline std::unique_ptr<RenderPass> ContextMetal::mtlBeginRenderPass(
    const RenderPassDesc& desc, std::string* outError)
{
  if (refusesPass(
          "beginRenderPass",
          m_mtlCommandBuffer != nil,
          m_openEncoders != 0,
          outError))
  {
    return nullptr;
  }
  zeroNewTextures(desc);

  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];

  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    auto* view = lite_rtti_cast<TextureViewMetal*>(ca.view);
    assert(view);
    id<MTLTexture> mtlTex = view->mtlTexture();
    auto* baseTex = static_cast<TextureMetal*>(view->texture());
    rpd.colorAttachments[i].texture = mtlTex;
    bool hasView = (mtlTex != baseTex->mtlTexture());
    rpd.colorAttachments[i].level = hasView ? 0 : view->baseMipLevel();
    rpd.colorAttachments[i].slice = hasView ? 0 : view->baseLayer();
    if (ca.depthSlice != kDepthSliceUndefined)
      rpd.colorAttachments[i].depthPlane = ca.depthSlice;
    rpd.colorAttachments[i].loadAction = oreLoadOpToMTL(ca.loadOp);
    rpd.colorAttachments[i].storeAction = oreStoreOpToMTL(ca.storeOp);
    std::array<uint32_t, 4> whole;
    rpd.colorAttachments[i].clearColor = integerClearColor(ca, whole)
                                             ? MTLClearColorMake(
                                                   whole[0],
                                                   whole[1],
                                                   whole[2],
                                                   whole[3])
                                             : MTLClearColorMake(
                                                   ca.clearColor.r,
                                                   ca.clearColor.g,
                                                   ca.clearColor.b,
                                                   ca.clearColor.a);

    if (ca.resolveTarget)
    {
      auto* resolveView = lite_rtti_cast<TextureViewMetal*>(ca.resolveTarget);
      assert(resolveView);
      id<MTLTexture> resolveTex = resolveView->mtlTexture();
      rpd.colorAttachments[i].resolveTexture = resolveTex;
      auto* resolveBaseTex = static_cast<TextureMetal*>(resolveView->texture());
      bool resolveHasView = (resolveTex != resolveBaseTex->mtlTexture());
      rpd.colorAttachments[i].resolveLevel = resolveHasView
                                                 ? 0
                                                 : resolveView->baseMipLevel();
      rpd.colorAttachments[i].resolveSlice = resolveHasView
                                                 ? 0
                                                 : resolveView->baseLayer();
      // Honor the user's storeOp on the MSAA buffer: when they
      // ask for `Store` AND a resolve target, use Metal's
      // combined `StoreAndMultisampleResolve` so the MSAA
      // attachment survives for a subsequent load+resolve
      // pattern. Pre-fix this unconditionally collapsed to
      // `MultisampleResolve`, discarding the multisample buffer
      // even when the script asked to keep it.
      rpd.colorAttachments[i]
          .storeAction = (ca.storeOp == StoreOp::store)
                             ? MTLStoreActionStoreAndMultisampleResolve
                             : MTLStoreActionMultisampleResolve;
    }
  }

  if (desc.depthStencil.view)
  {
    auto* dsView = lite_rtti_cast<TextureViewMetal*>(desc.depthStencil.view);
    assert(dsView);
    id<MTLTexture> depthTex = dsView->mtlTexture();
    auto* dsTex = static_cast<TextureMetal*>(dsView->texture());
    bool depthHasView = (depthTex != dsTex->mtlTexture());
    rpd.depthAttachment.texture = depthTex;
    rpd.depthAttachment.level = depthHasView ? 0 : dsView->baseMipLevel();
    rpd.depthAttachment.slice = depthHasView ? 0 : dsView->baseLayer();
    rpd.depthAttachment.loadAction = oreLoadOpToMTL(
        desc.depthStencil.depthLoadOp);
    rpd.depthAttachment.storeAction = oreStoreOpToMTL(
        desc.depthStencil.depthStoreOp);
    rpd.depthAttachment.clearDepth = desc.depthStencil.depthClearValue;

    TextureFormat depthFmt = dsTex->format();
    if (depthFmt == TextureFormat::depth24plusStencil8 ||
        depthFmt == TextureFormat::depth32floatStencil8)
    {
      rpd.stencilAttachment.texture = depthTex;
      rpd.stencilAttachment.level = depthHasView ? 0 : dsView->baseMipLevel();
      rpd.stencilAttachment.slice = depthHasView ? 0 : dsView->baseLayer();
      rpd.stencilAttachment.loadAction = oreLoadOpToMTL(
          desc.depthStencil.stencilLoadOp);
      rpd.stencilAttachment.storeAction = oreStoreOpToMTL(
          desc.depthStencil.stencilStoreOp);
      rpd.stencilAttachment.clearStencil = desc.depthStencil.stencilClearValue;
    }
  }

  rpd.renderTargetArrayLength = desc.multiview;
  mtlProfilePass(rpd, desc);

  id<MTLRenderCommandEncoder> encoder = [m_mtlCommandBuffer
      renderCommandEncoderWithDescriptor:rpd];
  if (desc.multiview != 0)
  {
    if (@available(macOS 10.15.4, iOS 13.0, tvOS 13.0, *))
    {
      // Each view of a draw goes to the layer of its number.
      MTLVertexAmplificationViewMapping views[kMultiviewViews] = {};
      for (uint32_t i = 0; i < kMultiviewViews; ++i)
      {
        views[i].renderTargetArrayIndexOffset = i;
      }
      [encoder setVertexAmplificationCount:desc.multiview viewMappings:views];
    }
  }

  if (encoder == nil)
  {
    NSLog(
        @"RIVE ORE: beginRenderPass: renderCommandEncoderWithDescriptor "
        @"returned nil — render pass descriptor is invalid. "
        @"colorCount=%u, hasDepth=%s",
        desc.colorCount,
        desc.depthStencil.view ? "yes" : "no");
  }

  if (desc.label)
  {
    encoder.label = @(desc.label);
  }

  if (encoder != nil)
    m_openEncoders++;
  auto pass = std::make_unique<RenderPassMetal>(this);
  pass->m_mtlEncoder = encoder;
  pass->m_mtlCommandBuffer = m_mtlCommandBuffer;
  pass->populateAttachmentMetadata(desc);
  return pass;
}

inline rcp<TextureView> ContextMetal::mtlWrapTarget(gpu::RenderTarget* target)
{
  assert(target != nullptr);

  id<MTLTexture> mtlTexture = static_cast<gpu::RenderTargetMetal*>(target)
                                  ->targetTexture();
  if (mtlTexture == nil)
  {
    return nullptr;
  }

  uint32_t w = target->width();
  uint32_t h = target->height();

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = mtlFormatToOre(mtlTexture.pixelFormat);
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = true;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureMetal>(new TextureMetal(texDesc));
  texture->m_mtlTexture = mtlTexture;

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewMetal>(
      new TextureViewMetal(std::move(texture), viewDesc));
  view->m_mtlTextureView = mtlTexture;
  return view;
}

// ============================================================================
// ContextMetal
// ============================================================================

ContextMetal::~ContextMetal()
{
  m_dispatchBounds = {};
  m_mtlCommandBuffer = nil;
  m_mtlQueue = nil;
  m_mtlDevice = nil;
}

std::unique_ptr<ContextMetal> ContextMetal::Make(
    id<MTLDevice> device, id<MTLCommandQueue> queue)
{
  auto ctx = std::unique_ptr<ContextMetal>(new ContextMetal());
  ctx->m_mtlDevice = device;
  ctx->m_mtlQueue = queue;
  ctx->mtlPopulateFeatures(device);
  return ctx;
}

// Apple GPUs sample counters only where a pass's vertex and fragment stages
// begin and end, so each pass takes four samples of a buffer its frame holds
// until the GPU is done with it.
struct ContextMetal::MtlGpuProfile
{
  static constexpr uint32_t kPasses = 64;
  struct Frame
  {
    id<MTLCommandBuffer> commands = nil;
    id samples = nil; // MTLCounterSampleBuffer, nil when unmeasured
    struct Pass
    {
      std::string label;
      bool compute;
    };
    std::vector<Pass> passes;
    uint64_t tag = 0;
  };
  id timestamps = nil;         // the device's timestamp MTLCounterSet
  std::vector<id> idle;        // sample buffers no frame holds
  Frame open;                  // the frame being encoded
  std::deque<Frame> submitted; // oldest first, waiting on the GPU
  bool unavailable = false;
  bool overflowWarned = false;
};

void ContextMetal::mtlBeginProfileFrame()
{
  if (!gpuProfiling())
  {
    // Frames left waiting when profiling stops would publish stale rows
    // once it resumes.
    m_mtlProfile.reset();
    return;
  }
  if (m_mtlProfile == nullptr)
  {
    m_mtlProfile = std::make_shared<MtlGpuProfile>();
  }
  MtlGpuProfile& profile = *m_mtlProfile;
  mtlResolveProfileFrames(/*wait=*/false);
  if (profile.unavailable)
  {
    return;
  }
  id samples = nil;
  if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
  {
    if (profile.timestamps == nil &&
        [m_mtlDevice
            supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary])
    {
      for (id<MTLCounterSet> set in m_mtlDevice.counterSets)
      {
        if ([set.name isEqualToString:MTLCommonCounterSetTimestamp])
          profile.timestamps = set;
      }
    }
    if (!profile.idle.empty())
    {
      samples = profile.idle.back();
      profile.idle.pop_back();
    }
    else if (profile.timestamps != nil)
    {
      MTLCounterSampleBufferDescriptor*
          desc = [[MTLCounterSampleBufferDescriptor alloc] init];
      desc.counterSet = profile.timestamps;
      desc.sampleCount = MtlGpuProfile::kPasses * 4;
      desc.storageMode = MTLStorageModeShared;
      samples = [m_mtlDevice newCounterSampleBufferWithDescriptor:desc
                                                            error:nil];
    }
  }
  if (samples == nil)
  {
    profile.unavailable = true;
    fprintf(
        stderr,
        "[ore gpu] this device cannot time passes, so no profile "
        "will print\n");
    return;
  }
  profile.open.commands = m_mtlCommandBuffer;
  profile.open.samples = samples;
  profile.open.passes.clear();
  profile.open.tag = gpuProfileTag();
}

NSUInteger ContextMetal::mtlNextProfileSample()
{
  if (m_mtlProfile == nullptr || m_mtlProfile->open.samples == nil)
  {
    return NSNotFound;
  }
  if (m_mtlProfile->open.passes.size() >= MtlGpuProfile::kPasses)
  {
    if (!m_mtlProfile->overflowWarned)
    {
      m_mtlProfile->overflowWarned = true;
      fprintf(
          stderr,
          "[ore gpu] passes past %u in a frame go unmeasured\n",
          MtlGpuProfile::kPasses);
    }
    return NSNotFound;
  }
  return m_mtlProfile->open.passes.size() * 4;
}

void ContextMetal::mtlProfilePass(
    MTLRenderPassDescriptor* pass, const RenderPassDesc& desc)
{
  const NSUInteger first = mtlNextProfileSample();
  if (first == NSNotFound)
  {
    return;
  }
  if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
  {
    MtlGpuProfile::Frame& frame = m_mtlProfile->open;
    MTLRenderPassSampleBufferAttachmentDescriptor*
        samples = pass.sampleBufferAttachments[0];
    samples.sampleBuffer = frame.samples;
    samples.startOfVertexSampleIndex = first;
    samples.endOfVertexSampleIndex = first + 1;
    samples.startOfFragmentSampleIndex = first + 2;
    samples.endOfFragmentSampleIndex = first + 3;
    frame.passes.push_back({gpuPassLabel(desc), /*compute=*/false});
  }
}

id<MTLComputeCommandEncoder> ContextMetal::mtlProfiledComputeEncoder(
    const ComputePassDesc& desc)
{
  const NSUInteger first = mtlNextProfileSample();
  if (first != NSNotFound)
  {
    if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
    {
      MtlGpuProfile::Frame& frame = m_mtlProfile->open;
      MTLComputePassDescriptor*
          pass = [MTLComputePassDescriptor computePassDescriptor];
      MTLComputePassSampleBufferAttachmentDescriptor*
          samples = pass.sampleBufferAttachments[0];
      samples.sampleBuffer = frame.samples;
      samples.startOfEncoderSampleIndex = first;
      samples.endOfEncoderSampleIndex = first + 1;
      frame.passes.push_back({gpuPassLabel(desc), /*compute=*/true});
      return [m_mtlCommandBuffer computeCommandEncoderWithDescriptor:pass];
    }
  }
  return [m_mtlCommandBuffer computeCommandEncoder];
}

void ContextMetal::mtlResolveProfileFrames(bool wait)
{
  MtlGpuProfile& profile = *m_mtlProfile;
  while (!profile.submitted.empty())
  {
    MtlGpuProfile::Frame& frame = profile.submitted.front();
    if (wait)
    {
      [frame.commands waitUntilCompleted];
    }
    else if (frame.commands.status < MTLCommandBufferStatusCompleted)
    {
      break;
    }
    std::vector<GpuPassTiming> rows;
    if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *))
    {
      id<MTLCounterSampleBuffer> samples = frame.samples;
      const size_t count = frame.passes.size() * 4;
      NSData* resolved = count != 0
                             ? [samples
                                   resolveCounterRange:NSMakeRange(0, count)]
                             : nil;
      if (resolved.length >= count * sizeof(MTLCounterResultTimestamp))
      {
        auto* stamps = static_cast<const MTLCounterResultTimestamp*>(
            resolved.bytes);
        for (size_t i = 0; i < frame.passes.size(); ++i)
        {
          // A compute pass samples only its first pair.
          const MTLCounterResultTimestamp* pass = stamps + i * 4;
          const size_t sampled = frame.passes[i].compute ? 2 : 4;
          uint64_t nanoseconds = 0;
          bool failed = false;
          for (size_t pair = 0; pair < sampled; pair += 2)
          {
            failed = failed || pass[pair].timestamp == MTLCounterErrorValue ||
                     pass[pair + 1].timestamp == MTLCounterErrorValue;
            nanoseconds += pass[pair + 1].timestamp - pass[pair].timestamp;
          }
          if (failed)
          {
            continue;
          }
          // Apple GPUs, the only ones that sample here, stamp in
          // nanoseconds.
          rows.push_back(
              {std::move(frame.passes[i].label),
               static_cast<double>(nanoseconds) * 1e-6});
        }
      }
    }
    profile.idle.push_back(frame.samples);
    const uint64_t tag = frame.tag;
    profile.submitted.pop_front();
    publishGpuPassTimings(rows, tag);
  }
}

void ContextMetal::flushGpuPassTimings()
{
  if (m_mtlProfile != nullptr)
  {
    mtlResolveProfileFrames(/*wait=*/true);
  }
}

void ContextMetal::beginFrame(const FrameDescriptor&)
{
  dropUnheldNewTextures();
  m_mtlCommandBuffer = [m_mtlQueue commandBuffer];
  mtlBeginProfileFrame();
  m_openEncoders = 0;
  // Serial of the command buffer about to be recorded.
  ++m_currentSerial;
  m_mtlStagedBefore = m_mtlStaged != 0 && m_mtlStaged + 1 == m_currentSerial;
  // Staging the last few frames left unused goes back to the system.
  constexpr uint64_t kIdleFrames = 8;
  for (size_t i = m_mtlStaging.size(); i-- > 0;)
  {
    if (m_mtlStaging[i].serial + kIdleFrames < m_currentSerial)
      m_mtlStaging.erase(m_mtlStaging.begin() + i);
  }
  m_pendingFrame.reset();
}

void ContextMetal::waitForGPU()
{
#if defined(ORE_BACKEND_METAL)
  if (m_mtlCommandBuffer)
    [m_mtlCommandBuffer waitUntilCompleted];
#endif
}

void ContextMetal::replayPendingFrame()
{
  if (m_pendingFrame.empty())
    return;
  cmd::replayCommandBuffer(*this, m_pendingFrame);
  m_pendingFrame.reset();
}

void ContextMetal::endFrame()
{
  if (m_mtlCommandBuffer)
  {
    // Drain the recorded frame before commit. Keyed on a non empty
    // recording rather than the flag so a mid frame toggle still drains.
    replayPendingFrame();
    // Kept for a script that uploads every frame, not for a load: a host
    // that stops drawing would hold it for good.
    if (!m_mtlStagedBefore || m_mtlStaged != m_currentSerial)
      m_mtlStaging.clear();

    // Capture deferred BindGroups in a `__block` vector that the
    // completion handler clears once the GPU is done with the
    // command buffer. Pre-fix the next `beginFrame()` cleared
    // `m_deferredBindGroups` immediately, which freed the
    // underlying `id<MTL...>` resources while the GPU was still
    // reading them — surfaces under iOS thermal-throttle delays
    // and Apple-Silicon shared-memory races. Refcount drops happen
    // on a Metal-internal thread; safe because each resource's
    // destructor is `delete this` against ARC-managed handles.
    __block std::vector<rcp<BindGroup>> deferred = std::move(
        m_deferredBindGroups);
    m_deferredBindGroups.clear();
    // Publish GPU completion so backings up to this serial can be reused.
    uint64_t finishedSerial = m_currentSerial;
    std::shared_ptr<std::atomic<uint64_t>> completed = m_completedSerial;
    [m_mtlCommandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
      deferred.clear();
      uint64_t prev = completed->load(std::memory_order_relaxed);
      while (finishedSerial > prev &&
             !completed->compare_exchange_weak(
                 prev, finishedSerial, std::memory_order_relaxed))
      {
      }
    }];
    if (m_mtlProfile != nullptr && m_mtlProfile->open.samples != nil)
    {
      m_mtlProfile->submitted.push_back(std::move(m_mtlProfile->open));
      m_mtlProfile->open = {};
    }
    [m_mtlCommandBuffer commit];
    m_mtlCommandBuffer = nil;
  }
}

// ============================================================================
// makeBuffer
// ============================================================================

rcp<Buffer> ContextMetal::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  return mtlMakeBuffer(desc);
}

id<MTLCommandBuffer> ContextMetal::copyCommands(
    const char* refusal, std::string* outError)
{
  // An encoder takes no blit beside it, and a pass still recording into the
  // frame's own stream cannot be replayed ahead of one.
  if (m_openEncoders != 0 || (hasOpenPasses() && !m_pendingFrame.empty()))
  {
    *outError = refusal;
    return nil;
  }
  // The passes recorded for the frame's end run ahead of a later copy.
  if (m_mtlCommandBuffer != nil)
    replayPendingFrame();
  // Between frames the copy still queues behind the passes already committed.
  id<MTLCommandBuffer> commands = m_mtlCommandBuffer != nil
                                      ? m_mtlCommandBuffer
                                      : [m_mtlQueue commandBuffer];
  if (commands == nil)
    *outError = "Metal made no command buffer for the copy";
  return commands;
}

bool ContextMetal::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* fromTexture = static_cast<TextureMetal*>(source.texture);
  auto* toTexture = static_cast<TextureMetal*>(destination.texture);
  // A wrapped canvas or target may be one Metal only presents.
  if (fromTexture->m_mtlOreContext != this ||
      toTexture->m_mtlOreContext != this)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  id<MTLCommandBuffer> commands = copyCommands(
      "GPUTexture.copyTo: a texture cannot be copied while a pass "
      "is open",
      outError);
  if (commands == nil)
    return false;
  zeroForCopy(source, &destination, size);
  id<MTLTexture> from = fromTexture->mtlTexture();
  id<MTLTexture> to = toTexture->mtlTexture();
  const bool fromVolume = source.texture->type() == TextureType::texture3D;
  const bool toVolume = destination.texture->type() == TextureType::texture3D;
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  // One at a time: z is a slice on one side and may be a depth on the other.
  for (uint32_t i = 0; i < size.depthOrArrayLayers; ++i)
  {
    [blit copyFromTexture:from
              sourceSlice:fromVolume ? 0 : source.z + i
              sourceLevel:source.mipLevel
             sourceOrigin:MTLOriginMake(
                              source.x, source.y, fromVolume ? source.z + i : 0)
               sourceSize:MTLSizeMake(size.width, size.height, 1)
                toTexture:to
         destinationSlice:toVolume ? 0 : destination.z + i
         destinationLevel:destination.mipLevel
        destinationOrigin:MTLOriginMake(
                              destination.x,
                              destination.y,
                              toVolume ? destination.z + i : 0)];
  }
  [blit endEncoding];
  const bool inFrame = commands == m_mtlCommandBuffer;
  if (!inFrame)
    [commands commit];
  return true;
}

bool ContextMetal::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* fromTexture = static_cast<TextureMetal*>(source.texture);
  auto* to = static_cast<BufferMetal*>(destination);
  // A wrapped canvas or target may be one Metal only presents.
  if (fromTexture->m_mtlOreContext != this || to->m_ctx != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  id<MTLCommandBuffer> commands = copyCommands(
      "GPUTexture.copyToBuffer: a texture cannot be copied while a "
      "pass is open",
      outError);
  if (commands == nil)
    return false;
  zeroForCopy(source, nullptr, size);
  id<MTLTexture> from = fromTexture->mtlTexture();
  id<MTLBuffer> bytes = to->current();
  const bool volume = source.texture->type() == TextureType::texture3D;
  const uint32_t texelBytes = textureFormatBytesPerTexel(
      source.texture->format());
  const NSUInteger rowBytes = NSUInteger(size.width) * texelBytes;
  const NSUInteger stride = layout.bytesPerRow != 0 ? layout.bytesPerRow
                                                    : rowBytes;
  // Metal takes no stride past its widest texture's row.
  const NSUInteger widestRow = NSUInteger(volume ? 2048 : 16384) * texelBytes;
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  for (uint32_t i = 0; i < size.depthOrArrayLayers; ++i)
  {
    const NSUInteger image = layout.offset +
                             NSUInteger(i) * stride * layout.rowsPerImage;
    // Metal wants room for whole rows, so one that ends the buffer goes
    // alone at its own width.
    uint32_t together = size.height;
    if (stride > widestRow)
      together = 0;
    else if (image + stride * size.height > bytes.length)
      together = size.height - 1;
    for (uint32_t row = 0; row < size.height;)
    {
      const uint32_t rows = row < together ? together : 1;
      [blit copyFromTexture:from
                       sourceSlice:volume ? 0 : source.z + i
                       sourceLevel:source.mipLevel
                      sourceOrigin:MTLOriginMake(
                                       source.x,
                                       source.y + row,
                                       volume ? source.z + i : 0)
                        sourceSize:MTLSizeMake(size.width, rows, 1)
                          toBuffer:bytes
                 destinationOffset:image + row * stride
            destinationBytesPerRow:rows > 1 ? stride : rowBytes
          destinationBytesPerImage:0];
      row += rows;
    }
  }
  [blit endEncoding];
  const bool inFrame = commands == m_mtlCommandBuffer;
  if (!inFrame)
    [commands commit];
  return true;
}

bool ContextMetal::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  auto* from = static_cast<BufferMetal*>(source);
  auto* to = static_cast<BufferMetal*>(destination);
  if (from->m_ctx != this || to->m_ctx != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  id<MTLCommandBuffer> commands = copyCommands(
      "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
      "open",
      outError);
  if (commands == nil)
    return false;
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  [blit copyFromBuffer:from->current()
           sourceOffset:sourceOffset
               toBuffer:to->current()
      destinationOffset:destinationOffset
                   size:size];
  [blit endEncoding];
  if (commands != m_mtlCommandBuffer)
    [commands commit];
  return true;
}

bool ContextMetal::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  auto* from = static_cast<BufferMetal*>(buffer);
  if (from->m_ctx != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  // The frame's buffer completes after every copy written so far, and so
  // does one committed now behind them.
  id<MTLCommandBuffer> commands = m_mtlCommandBuffer != nil
                                      ? m_mtlCommandBuffer
                                      : [m_mtlQueue commandBuffer];
  id<MTLBuffer> bytes = from->current();
  // A command buffer let go uncommitted runs no handler.
  struct FailsDropped
  {
    explicit FailsDropped(rcp<BufferRead> read) : read(std::move(read)) {}
    ~FailsDropped() { read->fail(); }
    rcp<BufferRead> read;
  };
  auto held = std::make_shared<FailsDropped>(read);
  [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
    if (done.status == MTLCommandBufferStatusCompleted)
    {
      held->read->finish(
          static_cast<const uint8_t*>(bytes.contents) + offset, size);
    }
    else
    {
      held->read->failOnDevice();
    }
  }];
  if (commands != m_mtlCommandBuffer)
    [commands commit];
  return true;
}

void ContextMetal::writeStorageBuffer(
    BufferMetal* buffer, const void* data, uint32_t size, uint32_t offset)
{
  if (size == 0)
    return;
  // A copy here would land beside an open encoder, or ahead of a pass still
  // recording.
  if (m_openEncoders != 0 || hasOpenPasses())
  {
    setLastError("GPUBuffer.update: a storage buffer cannot be updated while a "
                 "pass is open");
    return;
  }
  // The passes recorded for the frame's end run ahead of a later copy.
  if (m_mtlCommandBuffer != nil)
    replayPendingFrame();
  id<MTLBuffer> staging = [m_mtlDevice
      newBufferWithBytes:data
                  length:size
                 options:MTLResourceStorageModeShared];
  if (staging == nil)
  {
    setLastError("GPUBuffer.update: Metal could not allocate %u bytes", size);
    return;
  }
  // Between frames the copy still queues behind the passes already committed.
  id<MTLCommandBuffer> commands = m_mtlCommandBuffer != nil
                                      ? m_mtlCommandBuffer
                                      : [m_mtlQueue commandBuffer];
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  [blit copyFromBuffer:staging
           sourceOffset:0
               toBuffer:buffer->current()
      destinationOffset:offset
                   size:size];
  [blit endEncoding];
  if (commands != m_mtlCommandBuffer)
    [commands commit];
}

id<MTLBuffer> ContextMetal::stagingFor(
    NSUInteger size, bool inFrame, NSUInteger* outOffset)
{
  // A blit reads from a multiple of its texel or block size.
  constexpr NSUInteger kAlign = 16;
  constexpr NSUInteger kChunkSize = 256 * 1024;
  constexpr NSUInteger kMaxPooled = 32 * 1024 * 1024;
  *outOffset = 0;
  if (!inFrame || size > kMaxPooled)
  {
    return [m_mtlDevice newBufferWithLength:size
                                    options:MTLResourceStorageModeShared];
  }
  m_mtlStaged = m_currentSerial;
  const uint64_t completed = completedSerial();
  StagingChunk* idle = nullptr;
  NSUInteger pooled = 0;
  for (StagingChunk& chunk : m_mtlStaging)
  {
    const NSUInteger length = chunk.mtl.length;
    const NSUInteger at = (chunk.used + kAlign - 1) & ~(kAlign - 1);
    if (chunk.serial == m_currentSerial && at + size <= length)
    {
      chunk.used = at + size;
      *outOffset = at;
      return chunk.mtl;
    }
    if (chunk.serial <= completed && size <= length &&
        (idle == nullptr || length < idle->mtl.length))
    {
      idle = &chunk;
    }
    pooled += length;
  }
  if (idle == nullptr)
  {
    const NSUInteger length = std::max(size, kChunkSize);
    const bool fits = pooled + length <= kMaxPooled;
    id<MTLBuffer> mtl = [m_mtlDevice
        newBufferWithLength:fits ? length : size
                    options:MTLResourceStorageModeShared];
    if (mtl == nil || !fits)
      return mtl;
    m_mtlStaging.push_back({mtl, 0, 0});
    idle = &m_mtlStaging.back();
  }
  idle->serial = m_currentSerial;
  idle->used = size;
  return idle->mtl;
}

void ContextMetal::uploadThroughBlit(
    TextureMetal* texture, const TextureDataDesc& data)
{
  // Staged with no padding: Metal takes no stride past its widest row.
  const NSUInteger rowBytes = textureDataRowBytes(data, texture->format());
  const NSUInteger bytesPerImage = rowBytes *
                                   textureDataRows(data, texture->format());
  const NSUInteger size = bytesPerImage * data.depth;
  // Behind what the open frame holds, or committed now behind earlier frames.
  std::string refusal;
  id<MTLCommandBuffer> commands = copyCommands(
      "upload: an upload cannot go inside a pass of the device's own",
      &refusal);
  if (commands == nil)
  {
    texture->failUpload(refusal.c_str());
    return;
  }
  const bool inFrame = commands == m_mtlCommandBuffer;
  NSUInteger from = 0;
  id<MTLBuffer> staging = stagingFor(size, inFrame, &from);
  if (staging == nil)
  {
    texture->failUpload("upload: Metal could not allocate the staging "
                        "buffer");
    return;
  }
  packTextureDataRows(
      data,
      texture->format(),
      static_cast<uint8_t*>(staging.contents) + from,
      rowBytes);
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  [blit copyFromBuffer:staging
             sourceOffset:from
        sourceBytesPerRow:rowBytes
      sourceBytesPerImage:bytesPerImage
               sourceSize:MTLSizeMake(
                              texture->uploadWidth(data),
                              texture->uploadHeight(data),
                              data.depth)
                toTexture:texture->mtlTexture()
         destinationSlice:data.layer
         destinationLevel:data.mipLevel
        destinationOrigin:MTLOriginMake(data.x, data.y, data.z)];
  [blit endEncoding];
  if (!inFrame)
    [commands commit];
}

// ============================================================================
// Compute
// ============================================================================

rcp<ComputePipeline> ContextMetal::makeComputePipelineImpl(
    const ComputePipelineDesc& desc, std::string* outError)
{
  auto* module = lite_rtti_cast<ShaderModuleMetal*>(desc.module);
  id<MTLFunction> function = module != nullptr
                                 ? [module->m_mtlLibrary
                                       newFunctionWithName:@(desc.entryPoint)]
                                 : nil;
  if (function == nil)
  {
    const std::string why = std::string("compute entry point '") +
                            desc.entryPoint + "' not found in shader library";
    refuse("GPUComputePipeline.new", why.c_str(), outError);
    return nullptr;
  }
  NSError* error = nil;
  id<MTLComputePipelineState> state = [m_mtlDevice
      newComputePipelineStateWithFunction:function
                                    error:&error];
  if (state == nil)
  {
    refuse(
        "GPUComputePipeline.new",
        error != nil ? error.localizedDescription.UTF8String
                     : "Metal built no pipeline",
        outError);
    return nullptr;
  }
  auto pipeline = rcp<ComputePipelineMetal>(new ComputePipelineMetal(desc));
  // Register pressure in the kernel can leave this below the device's limit.
  const uint32_t* size = pipeline->workgroup().size;
  const uint64_t threads = uint64_t(size[0]) * size[1] * size[2];
  if (threads > state.maxTotalThreadsPerThreadgroup)
  {
    const std::string why = "the workgroup runs " + std::to_string(threads) +
                            " threads and Metal allows this shader " +
                            std::to_string(state.maxTotalThreadsPerThreadgroup);
    refuse("GPUComputePipeline.new", why.c_str(), outError);
    return nullptr;
  }
  pipeline->m_mtlState = state;
  return pipeline;
}

std::unique_ptr<ComputePass> ContextMetal::beginComputePass(
    const ComputePassDesc& desc, std::string* outError)
{
  if (refusesPass(
          "beginComputePass",
          m_mtlCommandBuffer != nil,
          m_openEncoders != 0,
          outError))
  {
    return nullptr;
  }
  zeroNewTextures();
  id<MTLComputeCommandEncoder> encoder = mtlProfiledComputeEncoder(desc);
  if (desc.label != nullptr)
    encoder.label = @(desc.label);
  m_openEncoders++;
  return std::make_unique<ComputePassMetal>(this, encoder);
}

// ============================================================================
// makeTexture
// ============================================================================

rcp<Texture> ContextMetal::makeTexture(const TextureDesc& desc)
{
  return mtlMakeTexture(desc);
}

// ============================================================================
// makeTextureView
// ============================================================================

rcp<TextureView> ContextMetal::makeTextureViewImpl(const TextureViewDesc& desc)
{
  return mtlMakeTextureView(desc);
}

// ============================================================================
// makeSampler
// ============================================================================

rcp<Sampler> ContextMetal::makeSampler(const SamplerDesc& desc)
{
  return describedSampler(mtlMakeSampler(desc), desc);
}

// ============================================================================
// makeShaderModule
// ============================================================================

rcp<ShaderModule> ContextMetal::makeShaderModule(const ShaderModuleDesc& desc)
{
  return mtlMakeShaderModule(desc);
}

// ============================================================================
// makePipeline
// ============================================================================

rcp<Pipeline> ContextMetal::makePipeline(
    const PipelineDesc& desc, std::string* outError)
{
  return mtlMakePipeline(desc, outError);
}

// ============================================================================
// makeBindGroup
// ============================================================================

rcp<BindGroup> ContextMetal::makeBindGroup(const BindGroupDesc& desc)
{
  return mtlMakeBindGroup(desc);
}

// ============================================================================
// makeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextMetal::makeBindGroupLayout(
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
  auto layout = rcp<BindGroupLayout>(new BindGroupLayout());
  layout->m_context = this;
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.reserve(desc.entryCount);
  for (uint32_t i = 0; i < desc.entryCount; ++i)
    layout->m_entries.push_back(desc.entries[i]);
  // Metal has no native layout object — entries-only suffices.
  return layout;
}

// ============================================================================
// beginRenderPass
// ============================================================================

std::unique_ptr<RenderPass> ContextMetal::beginRenderPass(
    const RenderPassDesc& desc, std::string* outError)
{
  return mtlBeginRenderPass(desc, outError);
}

// ============================================================================
// wrapCanvasTexture
// ============================================================================

rcp<TextureView> ContextMetal::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return mtlWrapTarget(canvas->renderTarget());
}

bool ContextMetal::copyLayerToCanvas(
    Texture* source, uint32_t layer, gpu::RenderCanvas* canvas)
{
  if (!layerFitsCanvas(source, layer, canvas))
  {
    return false;
  }
  auto* from = lite_rtti_cast<TextureMetal*>(source);
  id<MTLTexture> to = static_cast<gpu::RenderTargetMetal*>(
                          canvas->renderTarget())
                          ->targetTexture();
  std::string error;
  // A blit between formats aborts under Metal's validation.
  id<MTLCommandBuffer> commands = from != nullptr && to != nil &&
                                          to.pixelFormat ==
                                              from->mtlTexture().pixelFormat
                                      ? copyCommands("a pass is open", &error)
                                      : nil;
  if (commands == nil)
  {
    return false;
  }
  id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
  [blit copyFromTexture:from->mtlTexture()
            sourceSlice:layer
            sourceLevel:0
           sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(from->width(), from->height(), 1)
              toTexture:to
       destinationSlice:0
       destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];
  [blit endEncoding];
  if (commands != m_mtlCommandBuffer)
  {
    [commands commit];
  }
  return true;
}

rcp<TextureView> ContextMetal::wrapRenderTarget(gpu::RenderTarget* target)
{
  return target != nullptr ? mtlWrapTarget(target) : nullptr;
}

rcp<TextureView> ContextMetal::wrapRiveTexture(
    gpu::Texture* gpuTex, uint32_t w, uint32_t h)
{
  if (!gpuTex)
    return nullptr;

  id<MTLTexture> mtlTex = (__bridge id<MTLTexture>)gpuTex->nativeHandle();
  if (!mtlTex)
    return nullptr;

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = mtlFormatToOre(mtlTex.pixelFormat);
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = false;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureMetal>(new TextureMetal(texDesc));
  texture->m_mtlTexture = mtlTex; // Borrow — caller owns via RenderImage.

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewMetal>(
      new TextureViewMetal(std::move(texture), viewDesc));
  view->m_mtlTextureView = mtlTex;
  return view;
}

} // namespace rive::ore
