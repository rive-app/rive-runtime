/*
 * Copyright 2025 Rive
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rive::ore
{

// ============================================================================
// Constants
// ============================================================================

// Maximum number of bind groups Ore supports per pipeline. WebGPU's
// `maxBindGroups` minimum is 4, and Ore sits at that minimum. Backends
// preallocate per-group structures using this
// constant (Vulkan DSLs, WebGPU BGLs, D3D12 root params, RenderPass
// `m_boundGroups`). Single source of truth across every backend's
// per-group array, the public `BindGroupDesc::groupIndex` validity
// range, and Lua-side validation in `gpubindgroup_construct` /
// `setBindGroup`.
constexpr uint32_t kMaxBindGroups = 4;
// The most dynamic offsets one setBindGroup takes.
constexpr uint32_t kMaxDynamicOffsets = 8;
constexpr uint32_t kMaxVertexBufferSlots = 8;
// The color targets one pass or pipeline takes.
constexpr uint32_t kMaxColorAttachments = 4;

// ============================================================================
// Enums
// ============================================================================

enum class BufferUsage : uint8_t
{
  vertex,
  index,
  uniform,
  upload,
  storage,
  indirect,
  // Only copies write it and only readBuffer reads it.
  readback,
};

// One bit per usage, for a buffer used in more than one way.
constexpr uint16_t bufferUsageBit(BufferUsage usage)
{
  return static_cast<uint16_t>(1u << static_cast<uint8_t>(usage));
}

// A shader writes it or a draw takes its arguments from it, so it keeps one
// backing on the GPU and takes updates as ordered copies of whole words.
constexpr bool gpuOwnedUsages(uint16_t usages)
{
  return (usages & (bufferUsageBit(BufferUsage::storage) |
                    bufferUsageBit(BufferUsage::indirect))) != 0;
}

enum class ShaderLanguage : uint8_t
{
  glsl, // GLSL via wagyu (GLSLRAW for GLES, GLSL/glslang for Vulkan).
  wgsl, // WGSL — works on both GLES and Vulkan wagyu paths, no pragma needed.
};

enum class ShaderStage : uint8_t
{
  autoDetect, // Infer from source content (legacy gl_Position heuristic).
  vertex,
  fragment,
  compute,
};

enum class TextureFormat : uint8_t
{
  // 8-bit
  r8unorm,
  rg8unorm,
  rgba8unorm,
  rgba8snorm,
  bgra8unorm,

  // 16-bit float
  rgba16float,
  rg16float,
  r16float,

  // 32-bit float
  rgba32float,
  rg32float,
  r32float,

  // Packed
  rgb10a2unorm,
  r11g11b10float,

  // Depth/stencil
  depth16unorm,
  depth24plusStencil8,
  depth32float,
  depth32floatStencil8,

  // Compressed (runtime support via Features query)
  bc1unorm,
  bc3unorm,
  bc7unorm,
  etc2rgb8,
  etc2rgba8,
  astc4x4,
  astc6x6,
  astc8x8,

  // Unsigned integer, appended because scripts hold these values.
  r32uint,
  rg32uint,
  rgba8uint,
};

constexpr TextureFormat kLastTextureFormat = TextureFormat::rgba8uint;

inline bool textureFormatIsBC(TextureFormat fmt)
{
  return fmt == TextureFormat::bc1unorm || fmt == TextureFormat::bc3unorm ||
         fmt == TextureFormat::bc7unorm;
}

inline bool textureFormatIsUint(TextureFormat fmt)
{
  return fmt == TextureFormat::r32uint || fmt == TextureFormat::rg32uint ||
         fmt == TextureFormat::rgba8uint;
}

inline bool textureFormatIsDepthStencil(TextureFormat fmt)
{
  return fmt == TextureFormat::depth16unorm ||
         fmt == TextureFormat::depth24plusStencil8 ||
         fmt == TextureFormat::depth32float ||
         fmt == TextureFormat::depth32floatStencil8;
}

inline bool textureFormatHasStencil(TextureFormat fmt)
{
  return fmt == TextureFormat::depth24plusStencil8 ||
         fmt == TextureFormat::depth32floatStencil8;
}

// The formats a multisampled texture takes.
constexpr TextureFormat kMultisampledFormats[] = {
    TextureFormat::r8unorm,
    TextureFormat::rg8unorm,
    TextureFormat::rgba8unorm,
    TextureFormat::bgra8unorm,
    TextureFormat::rgba16float,
    TextureFormat::rg16float,
    TextureFormat::r16float,
    TextureFormat::r32float,
    TextureFormat::rgb10a2unorm,
    TextureFormat::r11g11b10float,
    TextureFormat::depth16unorm,
    TextureFormat::depth24plusStencil8,
    TextureFormat::depth32float,
    TextureFormat::depth32floatStencil8,
};

// The formats core WebGPU writes through a storage texture.
constexpr TextureFormat kStorageTextureFormats[] = {
    TextureFormat::rgba8unorm,
    TextureFormat::rgba8snorm,
    TextureFormat::rgba16float,
    TextureFormat::rgba32float,
    TextureFormat::rg32float,
    TextureFormat::r32float,
    TextureFormat::r32uint,
    TextureFormat::rg32uint,
    TextureFormat::rgba8uint,
};

inline bool textureFormatIsStorage(TextureFormat fmt)
{
  for (TextureFormat storage : kStorageTextureFormats)
  {
    if (fmt == storage)
      return true;
  }
  return false;
}

// A storage texture's binding row and layout entry keep its format and access
// in the bytes that size a buffer: the format, then a store and a load bit.
inline TextureFormat storageTextureFormat(uint32_t bits)
{
  return static_cast<TextureFormat>(bits & 0xFF);
}
inline bool storageTextureStores(uint32_t bits) { return (bits >> 8) & 1; }
inline bool storageTextureLoads(uint32_t bits) { return (bits >> 8) & 2; }

// Returns bytes per texel for uncompressed formats, or 0 for block-compressed
// formats (which require block-based stride calculation).
inline uint32_t textureFormatBytesPerTexel(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
      return 1;
    case TextureFormat::rg8unorm:
      return 2;
    case TextureFormat::rgba8unorm:
      return 4;
    case TextureFormat::rgba8snorm:
      return 4;
    case TextureFormat::bgra8unorm:
      return 4;
    case TextureFormat::rgba16float:
      return 8;
    case TextureFormat::rg16float:
      return 4;
    case TextureFormat::r16float:
      return 2;
    case TextureFormat::rgba32float:
      return 16;
    case TextureFormat::rg32float:
      return 8;
    case TextureFormat::r32float:
      return 4;
    case TextureFormat::rgb10a2unorm:
      return 4;
    case TextureFormat::r11g11b10float:
      return 4;
    case TextureFormat::depth16unorm:
      return 2;
    case TextureFormat::depth24plusStencil8:
      return 4;
    case TextureFormat::depth32float:
      return 4;
    case TextureFormat::depth32floatStencil8:
      return 8;
    case TextureFormat::r32uint:
      return 4;
    case TextureFormat::rg32uint:
      return 8;
    case TextureFormat::rgba8uint:
      return 4;
    default:
      return 0; // block-compressed
  }
}

// The side of a compressed format's block of texels, one for any other.
inline uint32_t textureFormatBlockSide(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
    case TextureFormat::bc7unorm:
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
      return 4;
    case TextureFormat::astc6x6:
      return 6;
    case TextureFormat::astc8x8:
      return 8;
    default:
      return 1;
  }
}

// The bytes of one block, a texel's for a format that is not compressed.
inline uint32_t textureFormatBlockBytes(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::bc1unorm:
    case TextureFormat::etc2rgb8:
      return 8;
    case TextureFormat::bc3unorm:
    case TextureFormat::bc7unorm:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      return 16;
    default:
      return textureFormatBytesPerTexel(format);
  }
}

enum class TextureType : uint8_t
{
  texture2D,
  cube,
  texture3D,
  array2D,
};

enum class TextureViewDimension : uint8_t
{
  texture2D,
  cube,
  texture3D,
  array2D,
  cubeArray,
};

enum class TextureAspect : uint8_t
{
  all,
  depthOnly,
  stencilOnly,
};

enum class Filter : uint8_t
{
  nearest,
  linear,
};

enum class WrapMode : uint8_t
{
  repeat,
  mirrorRepeat,
  clampToEdge,
};

enum class CompareFunction : uint8_t
{
  none, // Not a comparison (default for samplers = normal filtering).
  never,
  less,
  equal,
  lessEqual,
  greater,
  notEqual,
  greaterEqual,
  always,
};

enum class PrimitiveTopology : uint8_t
{
  pointList,
  lineList,
  lineStrip,
  triangleList,
  triangleStrip,
};

enum class IndexFormat : uint8_t
{
  none,
  uint16,
  uint32,
};

// 32-bit integer vector vertex formats (sint32, sint32x2..4, uint32x2..4) are
// intentionally omitted: scripts don't expose them, and Unreal RHI only
// supports scalar VET_UInt. Reintroduce per-backend if a real use case appears.
enum class VertexFormat : uint8_t
{
  float1,
  float2,
  float3,
  float4,
  uint8x4,
  sint8x4,
  unorm8x4,
  snorm8x4,
  uint16x2,
  sint16x2,
  unorm16x2,
  snorm16x2,
  uint16x4,
  sint16x4,
  float16x2,
  float16x4,
  uint32,
};

// Bytes one attribute of `format` reads from its vertex buffer.
constexpr uint32_t vertexFormatSize(VertexFormat format)
{
  switch (format)
  {
    case VertexFormat::float2:
    case VertexFormat::uint16x4:
    case VertexFormat::sint16x4:
    case VertexFormat::float16x4:
      return 8;
    case VertexFormat::float3:
      return 12;
    case VertexFormat::float4:
      return 16;
    default:
      return 4;
  }
}

constexpr uint32_t indexFormatSize(IndexFormat format)
{
  return format == IndexFormat::uint32 ? 4 : 2;
}

enum class VertexStepMode : uint8_t
{
  vertex,
  instance,
};

enum class CullMode : uint8_t
{
  none,
  front,
  back,
};

enum class FaceWinding : uint8_t
{
  clockwise,
  counterClockwise,
};

enum class BlendFactor : uint8_t
{
  zero,
  one,
  srcColor,
  oneMinusSrcColor,
  srcAlpha,
  oneMinusSrcAlpha,
  dstColor,
  oneMinusDstColor,
  dstAlpha,
  oneMinusDstAlpha,
  srcAlphaSaturated,
  blendColor,
  oneMinusBlendColor,
};

enum class BlendOp : uint8_t
{
  add,
  subtract,
  reverseSubtract,
  min,
  max,
};

enum class StencilOp : uint8_t
{
  keep,
  zero,
  replace,
  incrementClamp,
  decrementClamp,
  invert,
  incrementWrap,
  decrementWrap,
};

enum class LoadOp : uint8_t
{
  clear,
  load,
  dontCare,
};

enum class StoreOp : uint8_t
{
  store,
  discard,
};

enum class ColorWriteMask : uint8_t
{
  none = 0,
  red = 1 << 0,
  green = 1 << 1,
  blue = 1 << 2,
  alpha = 1 << 3,
  all = 0xF,
};

inline ColorWriteMask operator|(ColorWriteMask a, ColorWriteMask b)
{
  return static_cast<ColorWriteMask>(
      static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

inline ColorWriteMask operator&(ColorWriteMask a, ColorWriteMask b)
{
  return static_cast<ColorWriteMask>(
      static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

// ============================================================================
// Forward declarations
// ============================================================================

class Buffer;
class Texture;
class TextureView;
class Sampler;
class ShaderModule;
class Pipeline;
class BindGroupLayout;

// ============================================================================
// Descriptor Structs
// ============================================================================

struct BufferDesc
{
  BufferUsage usage;
  uint32_t size = 0;
  const void* data = nullptr;
  bool immutable = false; // GPU-only allocation; data must be non-null; no
                          // update() calls allowed after creation.
  const char* label = nullptr;
  // The other ways it is used, as bufferUsageBit bits.
  uint16_t extraUsage = 0;
};

// WebGPU's default, which a device may raise and a script cannot count on.
constexpr uint32_t kWebGpuMaxBufferSize = 256u << 20;

constexpr uint16_t bufferUsages(const BufferDesc& desc)
{
  return bufferUsageBit(desc.usage) | desc.extraUsage;
}

struct TextureDesc
{
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t depthOrArrayLayers = 1;
  TextureFormat format = TextureFormat::rgba8unorm;
  TextureType type = TextureType::texture2D;
  bool renderTarget = false;
  // A shader may write it through a storage texture binding.
  bool storageBinding = false;
  uint32_t numMipmaps = 1;
  uint32_t sampleCount = 1;
  const char* label = nullptr;
};

struct TextureViewDesc
{
  Texture* texture = nullptr;
  TextureViewDimension dimension = TextureViewDimension::texture2D;
  TextureAspect aspect = TextureAspect::all;
  uint32_t baseMipLevel = 0;
  uint32_t mipCount = 1; // Zero spans the remaining levels.
  uint32_t baseLayer = 0;
  uint32_t layerCount = 1; // Zero spans the remaining layers.
};

// One side of a texture copy: a mip level and where in it the copied box
// starts. z is the first layer of an array or cube, or the first slice of a
// 3D texture.
struct TextureCopySide
{
  Texture* texture = nullptr;
  uint32_t mipLevel = 0;
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t z = 0;
};

struct TextureCopySize
{
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t depthOrArrayLayers = 1;

  bool empty() const
  {
    return width == 0 || height == 0 || depthOrArrayLayers == 0;
  }
};

// Where a texture's texels land in a buffer. As in WebGPU, a zero
// bytesPerRow suits one row of one image and a zero rowsPerImage one image.
struct TextureBufferLayout
{
  uint32_t offset = 0;
  uint32_t bytesPerRow = 0;
  uint32_t rowsPerImage = 0;
};

// Zero bytesPerRow, rowsPerImage, width, height and depth mean tight rows,
// the region height and the rest of the mip level from the origin.
struct TextureDataDesc
{
  const void* data = nullptr;
  uint32_t dataSize = 0; // Bytes at data; zero skips the size check.
  uint32_t bytesPerRow = 0;
  uint32_t rowsPerImage = 0;
  uint32_t mipLevel = 0;
  uint32_t layer = 0;
  uint32_t x = 0, y = 0, z = 0;
  uint32_t width = 0, height = 0, depth = 1;
};

// A filled upload region's rows of texels or of blocks, and the bytes of one.
inline uint32_t textureDataRows(
    const TextureDataDesc& data,
    TextureFormat format)
{
  return data.height / textureFormatBlockSide(format);
}
inline uint32_t textureDataRowBytes(
    const TextureDataDesc& data,
    TextureFormat format)
{
  return data.width / textureFormatBlockSide(format) *
         textureFormatBlockBytes(format);
}

// Bytes of data a filled upload region needs: to its last texel or block, as
// in WebGPU.
inline uint64_t textureDataBytesNeeded(
    const TextureDataDesc& data,
    TextureFormat format)
{
  uint64_t bytesPerImage = uint64_t(data.bytesPerRow) * data.rowsPerImage;
  return bytesPerImage * (data.depth - 1) +
         uint64_t(data.bytesPerRow) * (textureDataRows(data, format) - 1) +
         textureDataRowBytes(data, format);
}

// Copies a filled upload region's rows to `to`, `stride` bytes apart, with
// no gap between images.
inline void packTextureDataRows(
    const TextureDataDesc& data,
    TextureFormat format,
    uint8_t* to,
    size_t stride)
{
  const uint32_t rows = textureDataRows(data, format);
  const uint32_t rowBytes = textureDataRowBytes(data, format);
  const auto* bytes = static_cast<const uint8_t*>(data.data);
  const size_t imageBytes = size_t(data.bytesPerRow) * data.rowsPerImage;
  for (uint32_t z = 0; z < data.depth; ++z)
  {
    for (uint32_t y = 0; y < rows; ++y)
    {
      memcpy(
          to + (size_t(z) * rows + y) * stride,
          bytes + z * imageBytes + size_t(y) * data.bytesPerRow,
          rowBytes);
    }
  }
}

struct SamplerDesc
{
  Filter minFilter = Filter::nearest;
  Filter magFilter = Filter::nearest;
  Filter mipmapFilter = Filter::nearest;
  WrapMode wrapU = WrapMode::clampToEdge;
  WrapMode wrapV = WrapMode::clampToEdge;
  WrapMode wrapW = WrapMode::clampToEdge;
  CompareFunction compare = CompareFunction::none;
  float minLod = 0.0f;
  float maxLod = 32.0f;
  uint32_t maxAnisotropy = 1;
  const char* label = nullptr;
};

struct ShaderModuleDesc
{
  const void* code = nullptr;
  uint32_t codeSize = 0;
  ShaderLanguage language = ShaderLanguage::glsl;
  ShaderStage stage = ShaderStage::autoDetect;
  const char* label = nullptr;

  // D3D only: HLSL source D3DCompile compiles on the user's machine, at
  // first use on D3D11 and when the module is made on D3D12.
  const char* hlslSource = nullptr;
  uint32_t hlslSourceSize = 0;
  const char* hlslEntryPoint = nullptr;

  // D3D and GL compute: where this module's entry reads its bindings, as a
  // binding map blob. Absent where the entries read at the file's.
  const uint8_t* entryRegisterBytes = nullptr;
  uint32_t entryRegisterSize = 0;

  // Metal only: each entry's own slots, as a per entry container of binding
  // map blobs. Absent where the entries read at the file's.
  const uint8_t* entrySlotBytes = nullptr;
  uint32_t entrySlotSize = 0;

  // Required binding-map sidecar bytes from the RSTB (target IDs 10-13,
  // 16, one per source backend). `makeShaderModule` parses them via
  // `ore::BindingMap::fromBlob` into `ShaderModule::m_bindingMap`. The
  // sidecar is mandatory: a missing or unparseable blob is a programming
  // error, not a fallback condition.
  const uint8_t* bindingMapBytes = nullptr;
  uint32_t bindingMapSize = 0;

  // Texture-sampler pairs from the RSTB, four bytes each: texture group and
  // binding, then sampler group and binding. Travels in the desc so it
  // survives deferred record and replay, which rebuilds modules from this.
  const uint8_t* texSamplerPairBytes = nullptr;
  uint32_t texSamplerPairSize = 0;

  // What each entry point it serves binds, by physical name; absent for
  // older bakes, whose pipelines then derive layouts for the whole module.
  const uint8_t* entryBindingBytes = nullptr;
  uint32_t entryBindingSize = 0;

  // The workgroup of each compute entry point it serves, by physical name,
  // as RSTB section 4 encodes them.
  const uint8_t* workgroupBytes = nullptr;
  uint32_t workgroupBytesSize = 0;

  // What each fragment entry point it serves writes, by physical name, as
  // RSTB section 5 encodes them; absent when every output is a float.
  const uint8_t* fragmentOutputBytes = nullptr;
  uint32_t fragmentOutputBytesSize = 0;

  // GL program-link fixup blob from the RSTB (target IDs 14/15, one per
  // GLSL stage). Consumed by `oreGLFixupProgramBindings` at
  // `glLinkProgram` time to call `glUniformBlockBinding` / `glUniform1i`
  // by uniform name — no runtime string parsing. Required when the
  // module's source target is GLSL (target 1); null for other targets.
  const uint8_t* glFixupBytes = nullptr;
  uint32_t glFixupSize = 0;

  // Source ShaderAsset id (FileAsset::assetId()), or 0 if synthesized.
  // Storage on ShaderModule is gated by TRACK_RIVE_SHADER_ID.
  uint32_t shaderAssetId = 0;

  // Returns before the driver compiles; an error fails the linking pipelines.
  bool deferBuildCheck = false;
};

// Recorded into the blob arena as raw structs, so the layout is gapless and
// pad trails the real fields. Aggregate init stays { offset, shaderSlot,
// format }, widest first like the recorded PODs.
struct VertexAttribute
{
  uint32_t offset = 0;
  uint32_t shaderSlot = 0;
  VertexFormat format = VertexFormat::float4;
  uint8_t pad[3] = {};
};
static_assert(sizeof(VertexAttribute) == 12, "VertexAttribute grew gaps");

struct VertexBufferLayout
{
  uint32_t stride = 0;
  VertexStepMode stepMode = VertexStepMode::vertex;
  const VertexAttribute* attributes = nullptr;
  uint32_t attributeCount = 0;
};

struct BlendState
{
  BlendFactor srcColor = BlendFactor::one;
  BlendFactor dstColor = BlendFactor::zero;
  BlendOp colorOp = BlendOp::add;
  BlendFactor srcAlpha = BlendFactor::one;
  BlendFactor dstAlpha = BlendFactor::zero;
  BlendOp alphaOp = BlendOp::add;
};

struct ColorTargetState
{
  TextureFormat format = TextureFormat::bgra8unorm;
  bool blendEnabled = false;
  BlendState blend;
  ColorWriteMask writeMask = ColorWriteMask::all;
};

struct StencilFaceState
{
  CompareFunction compare = CompareFunction::always;
  StencilOp failOp = StencilOp::keep;
  StencilOp depthFailOp = StencilOp::keep;
  StencilOp passOp = StencilOp::keep;
};

struct DepthStencilState
{
  // rgba8unorm is the sentinel for "no depth/stencil attachment" (checked by
  // the Vulkan backend in ore_pipeline_vulkan.cpp). Set this to an actual
  // depth format to attach a depth/stencil buffer to the pipeline.
  TextureFormat format = TextureFormat::rgba8unorm;
  CompareFunction depthCompare = CompareFunction::always;
  bool depthWriteEnabled = false;
  // Named so a recorded copy of this struct carries no indeterminate bytes.
  uint8_t pad = 0;
  int32_t depthBias = 0;
  float depthBiasSlopeScale = 0.0f;
  float depthBiasClamp = 0.0f;
};
static_assert(sizeof(DepthStencilState) == 16, "DepthStencilState grew gaps");

// ============================================================================
// BindGroupLayout Descriptor, explicit layout, Dawn-shaped.
//
// One layout per WGSL `@group(N)`. Created via `Context::makeBindGroupLayout`
// and consumed by both `PipelineDesc::bindGroupLayouts[]` and
// `BindGroupDesc::layout`. Replaces the previous "BindGroup is built against
// a Pipeline" coupling — the layout is the contract that pipelines and bind
// groups agree on, so a single BindGroup can be used with any pipeline that
// declares the same layout for its corresponding group.
// ============================================================================

// Resource kind a layout entry describes. Values intentionally distinct from
// `ore::ResourceKind` (in ore_binding_map.hpp) so the public layout API
// doesn't drag the binding-map header into every translation unit. The two
// are mapped 1:1 inside the layout-creation code.
enum class BindingKind : uint8_t
{
  uniformBuffer,
  storageBufferRO,
  storageBufferRW,
  sampledTexture,
  storageTexture,
  sampler,
  comparisonSampler,
};

// Stage-visibility bits. Bitwise-OR of `kVertex` / `kFragment` / `kCompute`.
// Mirrors WebGPU's `GPUShaderStage` flagset.
struct StageVisibility
{
  static constexpr uint8_t kVertex = 1u << 0;
  static constexpr uint8_t kFragment = 1u << 1;
  static constexpr uint8_t kCompute = 1u << 2;

  uint8_t mask = kVertex | kFragment;
};

struct BindGroupLayoutEntry
{
  // WGSL `@binding(N)` value this entry describes. The (group, binding)
  // pair must agree with the shader's reflected binding map; mismatch
  // is rejected at `makePipeline` time with a clear error.
  uint32_t binding = 0;

  BindingKind kind = BindingKind::uniformBuffer;

  // Stage-visibility mask. Default vertex+fragment matches the most
  // common case; visibility narrower than the shader's reflected
  // stageMask is rejected at makePipeline (broader is fine).
  StageVisibility visibility;

  // UBO-only: declares the binding will receive a dynamic offset at
  // `setBindGroup` time. Vulkan DSL picks
  // `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` vs `UNIFORM_BUFFER`;
  // D3D12 uses a root CBV instead of an in-table CBV; Metal / GL /
  // D3D11 cache the flag for per-draw `setVertexBuffer` offset apply.
  bool hasDynamicOffset = false;

  // Texture-only: dimension + sample type + multisampled. Drives the
  // WebGPU BGL entry's `texture.{viewDimension, sampleType, multisampled}`.
  // Ignored for non-texture kinds.
  TextureViewDimension textureViewDim = TextureViewDimension::texture2D;
  // sampleType is one of "float", "unfilterable-float", "depth", "sint",
  // "uint" in WebGPU. Encoded compactly here as a small enum that
  // backends map to the Dawn enum.
  enum class SampleType : uint8_t
  {
    floatFilterable,
    floatUnfilterable,
    depth,
    sint,
    uint,
  };
  SampleType textureSampleType = SampleType::floatFilterable;
  bool textureMultisampled = false;
  // Sampler-only: WebGPU forbids a filtering-typed sampler binding on a
  // depth texture, so a sampler paired only with depth textures declares
  // non-filtering. Other backends ignore it.
  bool samplerNonFiltering = false;
  // Named so recording an entry array copies no indeterminate bytes.
  uint8_t pad[1] = {};

  // UBO-only: smallest valid bind size for this entry. 0 = no minimum
  // (use the full buffer range). Matches WebGPU's
  // `BindGroupLayoutEntry::buffer.minBindingSize`. Filled from the
  // shader's reflected block size and enforced by `validateBindGroupDesc`.
  uint32_t minBindingSize = 0;

  // Pre-resolved native slots, per-stage. Populated by the caller from
  // the shader's binding map (typically via
  // `makeBindGroupLayoutFromShader(ctx, shader, group)`). Vulkan binds at
  // the layout's slots and rejects a pipeline whose shader numbers them
  // differently; Metal, GL, D3D11 and D3D12 resolve them through the bound
  // pipeline, and WebGPU uses `binding` directly.
  //
  // 0xFFFFFFFF = `kAbsent` (binding not visible to that stage). Default
  // is "absent in all stages".
  static constexpr uint32_t kNativeSlotAbsent = 0xFFFFFFFFu;
  uint32_t nativeSlotVS = kNativeSlotAbsent;
  uint32_t nativeSlotFS = kNativeSlotAbsent;
  uint32_t nativeSlotCS = kNativeSlotAbsent;
};
static_assert(
    sizeof(BindGroupLayoutEntry) == 28,
    "BindGroupLayoutEntry grew gaps");

struct BindGroupLayoutDesc
{
  // WGSL `@group(N)` this layout describes. Valid range [0, kMaxBindGroups).
  uint32_t groupIndex = 0;

  const BindGroupLayoutEntry* entries = nullptr;
  uint32_t entryCount = 0;

  const char* label = nullptr;
};

struct PipelineDesc
{
  ShaderModule* vertexModule = nullptr;
  const char* vertexEntryPoint = "vs_main";
  ShaderModule* fragmentModule = nullptr;
  const char* fragmentEntryPoint = "fs_main";

  const VertexBufferLayout* vertexBuffers = nullptr;
  uint32_t vertexBufferCount = 0;

  PrimitiveTopology topology = PrimitiveTopology::triangleList;
  IndexFormat indexFormat = IndexFormat::none;
  CullMode cullMode = CullMode::none;
  FaceWinding winding = FaceWinding::counterClockwise;
  // Depth past the near and far planes is clamped, not clipped. Needs
  // features().depthClipControl.
  bool unclippedDepth = false;

  ColorTargetState colorTargets[kMaxColorAttachments] = {};
  uint32_t colorCount = 1;

  DepthStencilState depthStencil;

  StencilFaceState stencilFront;
  StencilFaceState stencilBack;
  uint8_t stencilReadMask = 0xFF;
  uint8_t stencilWriteMask = 0xFF;

  uint32_t sampleCount = 1;

  // The views of the multiview passes it draws in, zero for an ordinary
  // pass. Needs features().multiview.
  uint32_t multiview = 0;

  // Explicit bind-group layouts — one entry per `@group(N)` the shader
  // declares bindings for. `bindGroupLayouts[g]` is the layout used when
  // a BindGroup is bound at group index `g` via
  // `RenderPass::setBindGroup(g, ...)`. NULL entries are allowed for
  // groups the shader doesn't use.
  //
  // Required (no auto-derive). Mismatch with the shader's reflected
  // binding map causes `makePipeline` to set lastError + return null.
  BindGroupLayout* const* bindGroupLayouts = nullptr;
  uint32_t bindGroupLayoutCount = 0;

  const char* label = nullptr;

  // Returns before the driver links; Context::pipelineStatus settles it.
  bool deferBuildCheck = false;
};

struct ComputePipelineDesc
{
  ShaderModule* module = nullptr;
  // The name the module's source gave the entry point.
  const char* entryPoint = nullptr;

  // One per `@group(N)` the entry point binds, as PipelineDesc's.
  BindGroupLayout* const* bindGroupLayouts = nullptr;
  uint32_t bindGroupLayoutCount = 0;

  const char* label = nullptr;
};

struct ComputePassDesc
{
  const char* label = nullptr;
};

enum class BuildStatus : uint8_t
{
  ready,
  pending,
  failed,
};

// WebGPU's GPUDeviceLostReason.
enum class DeviceLostReason : uint8_t
{
  unknown,
  destroyed,
};

struct ClearColor
{
  float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
};

// WebGPU clamps the clear value of an integer target to what its format holds.
inline std::array<uint32_t, 4> clearColorAsUint(
    const ClearColor& color,
    TextureFormat fmt)
{
  const uint32_t max = fmt == TextureFormat::rgba8uint ? 255u : UINT32_MAX;
  const float channels[4] = {color.r, color.g, color.b, color.a};
  std::array<uint32_t, 4> out;
  for (size_t i = 0; i < out.size(); ++i)
  {
    // The first test also sends a NaN to zero.
    out[i] = !(channels[i] > 0) ? 0
             : channels[i] >= static_cast<float>(max)
                 ? max
                 : static_cast<uint32_t>(channels[i]);
  }
  return out;
}

constexpr uint32_t kDepthSliceUndefined = UINT32_MAX;

struct ColorAttachment
{
  TextureView* view = nullptr;
  TextureView* resolveTarget = nullptr;
  // The slice of a 3D view the pass renders into, and undefined for any
  // other view.
  uint32_t depthSlice = kDepthSliceUndefined;
  LoadOp loadOp = LoadOp::clear;
  StoreOp storeOp = StoreOp::store;
  ClearColor clearColor;
};

struct DepthStencilAttachment
{
  TextureView* view = nullptr;
  LoadOp depthLoadOp = LoadOp::clear;
  StoreOp depthStoreOp = StoreOp::store;
  float depthClearValue = 1.0f;
  LoadOp stencilLoadOp = LoadOp::clear;
  StoreOp stencilStoreOp = StoreOp::discard;
  uint32_t stencilClearValue = 0;
};

struct RenderPassDesc
{
  ColorAttachment colorAttachments[kMaxColorAttachments] = {};
  uint32_t colorCount = 1;
  DepthStencilAttachment depthStencil;
  // Draws each draw once per view into that view's layer of the attachments,
  // array views of this many layers. Zero is an ordinary pass.
  uint32_t multiview = 0;
  const char* label = nullptr;
};

// The views one multiview pass draws: a left and a right eye.
constexpr uint32_t kMultiviewViews = 2;

// ============================================================================
// BindGroup Descriptor
// ============================================================================

struct BindGroupDesc
{
  // The layout the BindGroup conforms to. The layout's `groupIndex`
  // determines which `setBindGroup(g, ...)` slot this BindGroup is
  // bindable at. Resource kinds and per-slot expectations come from the
  // layout's entries.
  BindGroupLayout* layout = nullptr;

  struct UBOEntry
  {
    uint32_t slot = 0; // WGSL @binding within the layout's group.
    Buffer* buffer = nullptr;
    uint32_t offset = 0;
    uint32_t size = 0;
  };
  struct TexEntry
  {
    uint32_t slot = 0;
    TextureView* view = nullptr;
  };
  struct SampEntry
  {
    uint32_t slot = 0;
    Sampler* sampler = nullptr;
  };

  const UBOEntry* ubos = nullptr;
  uint32_t uboCount = 0;
  const TexEntry* textures = nullptr;
  uint32_t textureCount = 0;
  const SampEntry* samplers = nullptr;
  uint32_t samplerCount = 0;
  const char* label = nullptr;

  // Storage buffers bind a range as uniform buffers do.
  using StorageEntry = UBOEntry;
  const StorageEntry* storageBuffers = nullptr;
  uint32_t storageBufferCount = 0;
};

// ============================================================================
// Features — runtime capability query
// ============================================================================

struct Features
{
  // 32-bit float color render targets (rgba32float etc).
  bool colorBufferFloat = false;
  // 16-bit float color render targets (rgba16float etc). Implied by
  // colorBufferFloat, but on WebGL can be present without it.
  bool colorBufferHalfFloat = false;
  // r11g11b10float color render targets, which WebGPU makes a device feature.
  bool colorBufferPackedFloat = false;
  // The unsigned integer formats.
  bool integerTextures = false;
  // Storage textures, stored to in the compute and fragment stages.
  bool storageTextures = false;
  // One declared read or read_write, WebGPU's language feature
  // readonly_and_readwrite_storage_textures. Apple GPUs before the A11 lack
  // read_write, so they report neither.
  bool storageTextureRead = false;
  // copyTextureToTexture.
  bool textureCopy = false;
  // A compressed copy may take in blocks that reach past one level's texels
  // and not the other's. GL counts one box of texels for both.
  bool textureCopyPastLevelEdge = false;
  // copyBufferToBuffer, readBuffer and BufferUsage::readback.
  bool bufferReadback = false;
  // copyTextureToBuffer.
  bool textureReadback = false;
  bool perTargetBlend = false;
  bool perTargetWriteMask = false;
  bool textureViewSampling = false;
  bool drawBaseInstance = false;
  bool depthBiasClamp = false;
  // PipelineDesc::unclippedDepth.
  bool depthClipControl = false;
  // A shader may filter r32float, rg32float and rgba32float.
  bool float32Filterable = false;
  bool anisotropicFiltering = false;
  bool texture3D = false;
  // A pass renders into one slice of a 3D texture.
  bool depthSlice = false;
  bool textureArrays = false;
  // RenderPassDesc::multiview and @builtin(view_index).
  bool multiview = false;
  // A multisampled render target may be a 2D array, as a multiview pass
  // that resolves needs.
  bool multisampledArrays = false;
  bool computeShaders = false;
  bool storageBuffers = false;
  // drawIndirect and drawIndexedIndirect.
  bool indirectDraw = false;
  // dispatchWorkgroupsIndirect.
  bool indirectDispatch = false;
  // The device keeps a draw's reads inside its vertex and index buffers
  // itself, whatever its indices or indirect arguments hold.
  bool boundsDraws = false;
  // GLSL ES 3.00 has no sampler2DMS, so WebGL2 and GLES 3.0 cannot.
  bool multisampledTextureRead = false;

  bool bc = false;
  bool etc2 = false;
  bool astc = false;

  uint32_t maxColorAttachments = kMaxColorAttachments;
  uint32_t maxTextureSize2D = 4096;
  uint32_t maxTextureSizeCube = 4096;
  uint32_t maxTextureSize3D = 256;
  uint32_t maxUniformBufferSize = 16384;
  // What setBindGroup's dynamic offsets must be a multiple of.
  uint32_t minUniformBufferOffsetAlignment = 256;
  uint32_t maxVertexAttributes = 16;
  uint32_t maxSamplers = 16;
  // Maximum MSAA sample count supported for color render targets.
  // Scripts should query this before creating MSAA textures; values are
  // always a power-of-two (1, 2, 4, 8). Conservative default: 4.
  uint32_t maxSamples = 4;

  // Zero unless computeShaders.
  uint32_t maxComputeWorkgroupSizeX = 0;
  uint32_t maxComputeWorkgroupSizeY = 0;
  uint32_t maxComputeWorkgroupSizeZ = 0;
  uint32_t maxComputeInvocationsPerWorkgroup = 0;
  // Bytes of var<workgroup> one entry point may use.
  uint32_t maxComputeWorkgroupStorageSize = 0;
  uint32_t maxComputeWorkgroupsPerDimension = 0;

  // What a draw's stages bind, WebGPU's limits of these names. GL may give a
  // draw stage fewer than a compute stage.
  uint32_t maxStorageBuffersInVertexStage = 0;
  uint32_t maxStorageBuffersInFragmentStage = 0;
  uint32_t maxStorageTexturesInVertexStage = 0;
  uint32_t maxStorageTexturesInFragmentStage = 0;
};

// Draw stages that bind what WebGPU gives every stage. A vertex stage only
// reads a storage texture.
inline void fillDrawStageStorage(Features& f)
{
  const uint32_t buffers = f.storageBuffers ? 8 : 0;
  f.maxStorageBuffersInVertexStage = buffers;
  f.maxStorageBuffersInFragmentStage = buffers;
  f.maxStorageTexturesInVertexStage = f.storageTextureRead ? 4 : 0;
  f.maxStorageTexturesInFragmentStage = f.storageTextures ? 4 : 0;
}

// WebGPU's defaults at most, so no device takes a workgroup the lint refuses.
inline void clampComputeLimits(Features& f)
{
  f.maxComputeWorkgroupSizeX = std::min(f.maxComputeWorkgroupSizeX, 256u);
  f.maxComputeWorkgroupSizeY = std::min(f.maxComputeWorkgroupSizeY, 256u);
  f.maxComputeWorkgroupSizeZ = std::min(f.maxComputeWorkgroupSizeZ, 64u);
  f.maxComputeInvocationsPerWorkgroup = std::min(
      f.maxComputeInvocationsPerWorkgroup,
      256u);
  f.maxComputeWorkgroupStorageSize = std::min(
      f.maxComputeWorkgroupStorageSize,
      16384u);
  f.maxComputeWorkgroupsPerDimension = std::min(
      f.maxComputeWorkgroupsPerDimension,
      65535u);
}

} // namespace rive::ore
