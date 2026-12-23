/*
 * Copyright 2022 Rive
 */

#include "rive/renderer/render_context.hpp"

#include "gr_inner_fan_triangulator.hpp"
#include "intersection_board.hpp"
#include "gradient.hpp"
#include "rive/renderer/draw.hpp"
#ifdef RIVE_CANVAS
#include "rive/renderer/render_canvas.hpp"
#endif
#include "rive/renderer/rive_render_image.hpp"
#include "rive/renderer/rive_render_paint.hpp"
#include "rive/renderer/render_context_impl.hpp"
#include "rive/gpu_texture_format.hpp"
#include "rive/renderer/stack_vector.hpp"
#include "rive/profiler/profiler_macros.h"

#include "shaders/constants.glsl"

#include <algorithm>
#include <limits>
#include <string_view>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#ifdef RIVE_DECODERS
#include "rive/decoders/bitmap_decoder.hpp"
#endif

#ifdef RIVE_KTX2
#include "rive/decoders/decode_ktx2.hpp"
#endif

#include "sort_key_builder.hpp"

namespace rive::gpu
{
#ifdef WITH_RIVE_TOOLS
// Scales pixel bounds into a render target magnified for debugging AA.
static IAABB magnifyBounds(IAABB bounds, float magnification)
{
  if (magnification == 1 || bounds.empty())
    return bounds;
  // Normal paths round their bounds out to the pixel grid, because with 1/2px
  // AA outsets, that captures any pixel whose center will be within an AA ramp.
  // Magnified paths need to round out more because their AA ramps are larger.
  const float outset = magnification * .5f;
  return {
      static_cast<int32_t>(std::floor(bounds.left * magnification - outset)),
      static_cast<int32_t>(std::floor(bounds.top * magnification - outset)),
      static_cast<int32_t>(std::ceil(bounds.right * magnification + outset)),
      static_cast<int32_t>(std::ceil(bounds.bottom * magnification + outset)),
  };
}
#endif

IAABB dstReadBounds(const FlushDescriptor& desc, const Draw* draw)
{
  IAABB bounds = draw->pixelBounds();
#ifdef WITH_RIVE_TOOLS
  // Account for debug AA magnification.
  bounds = magnifyBounds(bounds, desc.testingOnly_magnification);
#endif
  return desc.renderTargetUpdateBounds.intersect(bounds);
}

// TODO: Move this variable to PlatformFeatures.
constexpr uint32_t kMaxTextureHeight = 2048;
constexpr size_t kMaxTessellationSpokeCount = kMaxTextureHeight *
                                              kTessTextureWidth;
// Real depthStencil vertex IDs (after virtual patch resolution) carry flags
// above VERTEX_FLAGS_SHIFT. Virtual stroke vertex IDs don't, but
// DSIndexRangeChunker still asserts they fit below it because it fits anyway.
// Their worst case is every patch being an AA stroke, which draws as 5 virtual
// patches.
static_assert(
    (5 * (kMaxTessellationSpokeCount / kMidpointFanPatchSegmentSpan)
     << DSStrokeBandShift) <= 1u << VERTEX_FLAGS_SHIFT);
static_assert(
    (kMaxTessellationSpokeCount / kMidpointFanPatchSegmentSpan
     << DSStrokePatchIdxShift) <= 1u << VERTEX_FLAGS_SHIFT);

// Every texture that polyfills a storage buffer has to fit a single flush's
// records within MaxStorageTextureHeight rows of STORAGE_TEXTURE_WIDTH.
// +1 for the clearColor path record.
static_assert(
    storageTextureHeight(
        (MaxPathID(1) + 1) *
        (sizeof(PathData) /
         StorageBufferElementSizeInBytes(PathData::kBufferStructure))) <=
    MaxStorageTextureHeight);
static_assert(
    storageTextureHeight(
        kMaxContourID *
        (sizeof(ContourData) /
         StorageBufferElementSizeInBytes(ContourData::kBufferStructure))) <=
    MaxStorageTextureHeight);
// Inkbleed AA strokes draw up to 5 virtual patches per midpointFan patch.
static_assert(
    storageTextureHeight(
        kMaxTessellationSpokeCount / kMidpointFanPatchSegmentSpan * 5 *
        (sizeof(VirtualPatchData) / StorageBufferElementSizeInBytes(
                                        VirtualPatchData::kBufferStructure))) <=
    MaxStorageTextureHeight);

// The depthStencil vertex shader requires contourIDs to be consecutive in the
// tessellation texture, so a flush allocates 2 throwaway contourIDs:
//   * A padding-only ID between midpointFan and outerCubic regions.
//   * A padding-only ID on the final padding spoke (lastContourID + 1).
// (The initial padding spoke just uses 0, which is invalid for 1-based IDs.)
constexpr size_t PaddingContourIDsPerFlush = 2;

constexpr size_t kMaxTessellationPaddingSpokeCount =
    // Padding at the beginning of the tessellation texture.
    gpu::kMidpointFanPatchSegmentSpan +
    // Max padding between patch types in the tessellation texture: A 2-spoke
    // minimum so the FIRST/LAST boundary flags land on different spokes, plus
    // up to 16 more to align on a 17-spoke outer-cubic patch.
    2 + (gpu::OuterCubicPatchSegmentSpanPlusBowtie - 1) +
    // Padding at the end of the tessellation texture.
    1;
constexpr size_t
    kMaxTessellationSpokeCountBeforePadding = kMaxTessellationSpokeCount -
                                              kMaxTessellationPaddingSpokeCount;

constexpr size_t
    kMaxTessSpanAlignmentPadding = gpu::TessSpanBufferAlignmentInElements - 1;

// We can only reorder 32767 draws at a time since the one-based groupIndex
// returned by IntersectionBoard is a signed 16-bit integer.
constexpr size_t
    kMaxReorderedDrawPassCount = std::numeric_limits<int16_t>::max();

// How tall to make a resource texture in order to support the given number of
// items.
template <size_t WidthInItems>
constexpr static size_t resource_texture_height(size_t itemCount)
{
  return (itemCount + WidthInItems - 1) / WidthInItems;
}

constexpr static size_t gradient_data_height(
    size_t simpleRampCount,
    size_t complexRampCount)
{
  return resource_texture_height<gpu::kGradTextureWidthInSimpleRamps>(
             simpleRampCount) +
         complexRampCount;
}

// Returns true if the current bounds poke outside of the containing bounds (and
// thus would need to be clipped against them)
inline bool needsScissor(
    IAABB currentBounds,
    IAABB containingBounds,
    uint32_t renderTargetWidth,
    uint32_t renderTargetHeight)
{
  // intersect the current bounds with the screen dimensions before testing so
  // that if we end up outside the containing bounds on a side that is also a
  // screen edge it doesn't matter.
  return !containingBounds.contains(currentBounds.intersect(
      IAABB::MakeWH(renderTargetWidth, renderTargetHeight)));
}

inline GradientContentKey::GradientContentKey(rcp<const Gradient> gradient)
    : m_gradient(std::move(gradient))
{}

inline GradientContentKey::GradientContentKey(GradientContentKey&& other)
    : m_gradient(std::move(other.m_gradient))
{}

bool GradientContentKey::operator==(const GradientContentKey& other) const
{
  if (m_gradient.get() == other.m_gradient.get())
  {
    return true;
  }
  else
  {
    return m_gradient->count() == other.m_gradient->count() &&
           !memcmp(
               m_gradient->stops(),
               other.m_gradient->stops(),
               m_gradient->count() * sizeof(float)) &&
           !memcmp(
               m_gradient->colors(),
               other.m_gradient->colors(),
               m_gradient->count() * sizeof(ColorInt));
  }
}

size_t DeepHashGradient::operator()(const GradientContentKey& key) const
{
  const Gradient* grad = key.gradient();
  std::hash<std::string_view> hash;
  size_t x = hash(std::string_view(
      reinterpret_cast<const char*>(grad->stops()),
      grad->count() * sizeof(float)));
  size_t y = hash(std::string_view(
      reinterpret_cast<const char*>(grad->colors()),
      grad->count() * sizeof(ColorInt)));
  return x ^ y;
}

RenderContext::RenderContext(std::unique_ptr<RenderContextImpl> impl)
    : m_impl(std::move(impl))
    // -1 from m_maxPathID so we reserve a path record for the clearColor paint
    // (for atomic mode). This also allows us to index the storage buffers
    // directly by pathID.
    , m_maxPathID(MaxPathID(m_impl->platformFeatures().pathIDGranularity) - 1)
    , m_riveRendererStatePoolAllocator{
          std::make_shared<detail::RiveRendererStatePoolAllocator>()}
{
  // Validate platformFeatures: if supportsBlendAdvancedCoherentKHR is set,
  // supportsBlendAdvancedKHR must also be.
  assert(
      !m_impl->platformFeatures().supportsBlendAdvancedCoherentKHR ||
      m_impl->platformFeatures().supportsBlendAdvancedKHR);

#ifdef RIVE_GENERATE_FEATHER_LUT
  float table[GAUSSIAN_TABLE_SIZE];
  generate_gausian_integral_table(table);
  generate_inverse_gausian_integral_table(table);
#endif

  setResourceSizes(ResourceAllocationCounts(), /*forceRealloc =*/true);
  releaseResources();
}

RenderContext::~RenderContext()
{
  // Always call flush() to avoid deadlock.
  assert(!m_didBeginFrame);
  // Delete the logical flushes before the block allocators let go of their
  // allocations.
  m_logicalFlushes.clear();
#ifdef RIVE_CANVAS
  m_oreContext.reset();
#endif
}

const gpu::PlatformFeatures& RenderContext::platformFeatures() const
{
  return m_impl->platformFeatures();
}

rcp<RenderBuffer> RenderContext::makeRenderBuffer(
    RenderBufferType type,
    RenderBufferFlags flags,
    size_t sizeInBytes)
{
  return m_impl->makeRenderBuffer(type, flags, sizeInBytes);
}

#ifdef RIVE_CANVAS
rcp<RenderCanvas> RenderContext::makeRenderCanvas(
    uint32_t width,
    uint32_t height)
{
  return m_impl->makeRenderCanvas(width, height);
}

rcp<RenderCanvas> RenderContext::makeDeferredRenderCanvas(
    uint32_t width,
    uint32_t height)
{
  return m_impl->makeDeferredRenderCanvas(width, height);
}
rive::ore::Context* RenderContext::ore()
{
  if (m_oreContext == nullptr)
  {
    m_oreContext = m_impl->makeOreContext();
    if (m_oreContext != nullptr)
      m_oreContext->adoptDeviceLoss(m_deviceLoss);
  }
  return m_oreContext.get();
}
#endif

rcp<RenderImage> RenderContext::decodeImage(Span<const uint8_t> encodedBytes)
{
  RIVE_PROF_SCOPE_L(1)
  rcp<Texture> texture = m_impl->platformDecodeImageTexture(encodedBytes);

#ifdef RIVE_KTX2
  // KTX2 magic = «KTX 20»\r\n\x1A\n. Match the first 4 bytes for the cheap
  // dispatch; full magic is re-checked inside DecodeKtx2.
  if (texture == nullptr && encodedBytes.size() >= 12 &&
      encodedBytes[0] == 0xAB && encodedBytes[1] == 0x4B &&
      encodedBytes[2] == 0x54 && encodedBytes[3] == 0x58)
  {
    const Ktx2HwSupport hwSupport = {
        platformFeatures().supportsTextureCompressionBC,
        platformFeatures().supportsTextureCompressionASTC,
        platformFeatures().supportsTextureCompressionETC2,
    };
    Ktx2DecodeResult ktx2;
    if (DecodeKtx2(encodedBytes.data(), encodedBytes.size(), ktx2, hwSupport))
    {
      // KTX2 provides the full level chain (or just level 0). The
      // backends never auto-generate; whatever the file ships with is
      // exactly what gets uploaded.
      texture = m_impl->makeImageTexture(
          ktx2.pixelWidth,
          ktx2.pixelHeight,
          ktx2.levelCount,
          ktx2.format,
          ktx2.blocks.data(),
          ktx2.blockWidth,
          ktx2.blockHeight,
          ktx2.srgb);
    }
  }
#endif

#ifdef RIVE_DECODERS
  if (texture == nullptr)
  {
    auto bitmap = Bitmap::decode(encodedBytes.data(), encodedBytes.size());
    if (bitmap)
    {
      // Bitmap::decode always produces RGBA — convert if needed.
      if (bitmap->pixelFormat() != Bitmap::PixelFormat::RGBAPremul)
      {
        bitmap->pixelFormat(Bitmap::PixelFormat::RGBAPremul);
      }
      uint32_t width = bitmap->width();
      uint32_t height = bitmap->height();
      uint32_t mipLevelCount = math::msb(height | width);
      texture = m_impl->makeImageTexture(
          width,
          height,
          mipLevelCount,
          GPUTextureFormat::rgba32,
          bitmap->bytes(),
          /*blockWidth=*/1,
          /*blockHeight=*/1,
          /*srgb=*/false,
          /*generateRemainingMips=*/true);
    }
  }
#endif
  return texture != nullptr ? make_rcp<RiveRenderImage>(std::move(texture))
                            : nullptr;
}

rcp<RenderImage> RenderContext::onMakeImageFromPixels(
    uint32_t width,
    uint32_t height,
    Span<const uint8_t> rgbaPremul)
{
  // Past the device's limit, backends differ: some fail, some assert.
  const uint32_t maxSize = platformFeatures().maxTextureSize;
  if (width > maxSize || height > maxSize)
  {
    return nullptr;
  }
  rcp<Texture> texture = m_impl->makeImageTexture(
      width,
      height,
      math::msb(height | width),
      GPUTextureFormat::rgba32,
      rgbaPremul.data(),
      /*blockWidth=*/1,
      /*blockHeight=*/1,
      /*srgb=*/false,
      /*generateRemainingMips=*/true);
  return texture != nullptr ? make_rcp<RiveRenderImage>(std::move(texture))
                            : nullptr;
}

void RenderContext::releaseResources()
{
  assert(!m_didBeginFrame);
  resetContainers();
  setResourceSizes(ResourceAllocationCounts());
  m_maxRecentResourceRequirements = ResourceAllocationCounts();
  m_lastResourceTrimTimeInSeconds = m_impl->secondsNow();
}

void RenderContext::resetContainers()
{
  assert(!m_didBeginFrame);

  if (!m_logicalFlushes.empty())
  {
    // Should get reset to 1 after flush().
    assert(m_logicalFlushes.size() == 1);
    m_logicalFlushes.resize(1);
#ifndef NDEBUG
    m_logicalFlushes.front()->validatePerFrameMemoryFreed();
#endif
  }

  m_indirectDrawList.clear();
  m_indirectDrawList.shrink_to_fit();

  m_intersectionBoard = nullptr;

  m_baseDrawGroupContents.clear();
  m_baseDrawGroupContents.shrink_to_fit();
}

RenderContext::LogicalFlush::LogicalFlush(RenderContext* parent) : m_ctx(parent)
{
  rewind();
}

void RenderContext::LogicalFlush::ensurePerFrameContainers()
{
  if (!m_perFrame.has_value())
  {
    m_perFrame.emplace(m_ctx->perFrameAllocator());
  }
}

RenderContext::LogicalFlush::PerFrameContainers::PerFrameContainers(
    TrivialBlockAllocator& alloc)
    : m_simpleGradients{{&alloc}}
    , m_pendingSimpleGradDraws{{&alloc}}
    , m_complexGradients{{&alloc}}
    , m_pendingComplexGradDraws{{&alloc}}
    , m_clips{{&alloc}}
    , m_draws{{&alloc}}
    , m_pendingFeatherAtlasDraws{{&alloc}}
{}

void RenderContext::LogicalFlush::rewind()
{
  RIVE_PROF_SCOPE_L(1)
  m_resourceCounts = Draw::ResourceCounters();
  m_drawPassCount = 0;
  m_perFrame = std::nullopt;
  m_pendingGradSpanCount = 0;
  m_combinedDrawBounds = IAABB::makeMaximallyNegative();
  m_combinedDrawContents = gpu::DrawContents::none;

  m_pathPaddingCount = 0;
  m_contourPaddingCount = 0;
  m_virtualPatchPaddingCount = 0;
  m_gradSpanPaddingCount = 0;
  m_midpointFanTessEndLocation = 0;
  m_outerCubicTessEndLocation = 0;
  m_outerCubicTessSpokeIdx = 0;
  m_midpointFanTessSpokeIdx = 0;
  m_baselineShaderMiscFlags = gpu::ShaderMiscFlags::none;

  m_flushDesc = FlushDescriptor();

  m_drawList.reset();
  m_firstDstBlendBarrier = nullptr;
  m_dstBlendBarrierListTail = &m_firstDstBlendBarrier;
  m_combinedShaderFeatures = gpu::ShaderFeatures::NONE;

  m_currentPathID = 0;

  // Invalid until writeResources() knows where the outerCubic IDs begin.
  m_nextMidpointFanContourID = 0;
  m_nextOuterCubicContourID = 0;

  m_featherAtlasRectanizer = std::nullopt;
  m_featherAtlasMaxX = 0;
  m_featherAtlasMaxY = 0;

#if RIVE_USE_COVERAGE_BUFFER
  m_coverageBufferLength = 0;
#endif

  m_pendingBarriers = BarrierFlags::none;

  RIVE_DEBUG_CODE(m_hasDoneLayout = false;)
}

#ifndef NDEBUG
void RenderContext::LogicalFlush::validatePerFrameMemoryFreed()
{
  assert(!m_perFrame.has_value());
}
#endif

gpu::InterlockMode RenderContext::selectInterlockMode(
    const RenderContext::FrameDescriptor& frameDescriptor)
{
  if (frameDescriptor.msaaSampleCount != 0 || frameDescriptor.enableInkbleed)
  {
    return gpu::InterlockMode::depthStencil;
  }
  if (frameDescriptor.clockwiseFillOverride &&
      platformFeatures().supportsClockwiseMode &&
      !frameDescriptor.disableRasterOrdering)
  {
    return gpu::InterlockMode::clockwise;
  }
  if (platformFeatures().supportsRasterOrderingMode &&
      (!frameDescriptor.disableRasterOrdering ||
       // Only respect "disableRasterOrdering" if we have atomic mode to fall
       // back on.
       // FIXME: This API can be improved.
       !platformFeatures().supportsAtomicMode))
  {
    return gpu::InterlockMode::rasterOrdering;
  }
  if (platformFeatures().supportsAtomicMode)
  {
    return gpu::InterlockMode::atomics;
  }
  return gpu::InterlockMode::depthStencil;
}

void RenderContext::beginFrame(const FrameDescriptor& frameDescriptor)
{
  RIVE_PROF_SCOPE_L(0)

  m_impl->preBeginFrame(this);
  assert(!m_didBeginFrame);
  // Zero-area frames are legal (a collapsed canvas) and draw nothing.
  m_frameDescriptor = frameDescriptor;
  // Inkbleed is depthStencil with msaaSampleCount == 0, and wins over MSAA.
  // It also only supports clockwise fills.
  if (m_frameDescriptor.enableInkbleed)
  {
    m_frameDescriptor.msaaSampleCount = 0;
    m_frameDescriptor.clockwiseFillOverride = true;
  }
  m_frameInterlockMode = selectInterlockMode(m_frameDescriptor);
  // TEMP: If we're falling back on depthStencil out of necessity rather than
  // choice, don't use inkbleed.
  if (!m_frameDescriptor.enableInkbleed &&
      m_frameInterlockMode == gpu::InterlockMode::depthStencil &&
      m_frameDescriptor.msaaSampleCount == 0)
  {
    // No other mode was supported. Say so once, since MSAA costs differently
    // and a host that wants it should ask for it.
    [[maybe_unused]] static const bool warned = [] {
      const char* msg = "rive: no interlock mode supports this frame, "
                        "drawing it in depthStencil with 4x MSAA\n";
#if defined(__ANDROID__)
      // stderr goes nowhere on Android.
      __android_log_print(ANDROID_LOG_WARN, "Rive", "%s", msg);
#else
      fprintf(stderr, "%s", msg);
#endif
      return true;
    }();
    m_frameDescriptor.msaaSampleCount = 4;
  }
  m_frameShaderFeaturesMask = gpu::ShaderFeaturesMaskFor(m_frameInterlockMode);
  m_triangulationController.beginFrame(
      m_frameDescriptor.triangulationThresholds);
  if (m_logicalFlushes.empty())
  {
    m_logicalFlushes.emplace_back(new LogicalFlush(this));
  }
  RIVE_DEBUG_CODE(m_didBeginFrame = true);
}

bool RenderContext::isOutsideCurrentFrame(const IAABB& pixelBounds)
{
  assert(m_didBeginFrame);
  int4 bounds = simd::load4i(&pixelBounds);
  auto renderTargetSize = simd::cast<int32_t>(uint2{
      m_frameDescriptor.renderTargetWidth,
      m_frameDescriptor.renderTargetHeight});
  // Clamp before testing so an empty frame rejects everything.
  bounds.xy = simd::max(bounds.xy, int2(0));
  bounds.zw = simd::min(bounds.zw, renderTargetSize);
  return simd::any(bounds.xy >= bounds.zw);
}

bool RenderContext::frameSupportsClipRects() const
{
  assert(m_didBeginFrame);
  return m_frameInterlockMode != gpu::InterlockMode::depthStencil ||
         platformFeatures().supportsClipPlanes;
}

bool RenderContext::frameSupportsImagePaintForPaths() const
{
  assert(m_didBeginFrame);
  return m_frameInterlockMode != gpu::InterlockMode::atomics;
}

uint32_t RenderContext::generateClipID(
    IAABB contentBounds,
    uint32_t parentClipID,
    AABBu16 tightenedBounds)
{
  assert(m_didBeginFrame);
  assert(!m_logicalFlushes.empty());
  return m_logicalFlushes.back()->generateClipID(
      contentBounds,
      parentClipID,
      tightenedBounds);
}

uint32_t RenderContext::LogicalFlush::generateClipID(
    IAABB contentBounds,
    uint32_t parentClipID,
    AABBu16 tightenedBounds)
{
  ensurePerFrameContainers();

  if (m_perFrame->m_clips.size() <
      m_ctx->m_maxPathID) // maxClipID == maxPathID.
  {
    if (m_perFrame->m_clips.capacity() == 0)
    {
      // Reserve some amount of clips at the start, since this is using the
      // per-frame allocator and we don't want to churn a whole vector on it
      constexpr size_t MinClipReserveCount = 16;
      m_perFrame->m_clips.reserve(MinClipReserveCount);
    }

    m_perFrame->m_clips.emplace_back(
        contentBounds,
        parentClipID,
        tightenedBounds);
    assert(m_ctx->m_clipContentID != m_perFrame->m_clips.size());
    return math::lossless_numeric_cast<uint32_t>(m_perFrame->m_clips.size());
  }
  return 0; // There are no available clip IDs. The caller should flush and
            // try again.
}

RenderContext::LogicalFlush::ClipInfo& RenderContext::LogicalFlush::
    getWritableClipInfo(uint32_t clipID)
{
  assert(m_perFrame.has_value());
  assert(clipID > 0);
  assert(clipID <= m_perFrame->m_clips.size());
  return m_perFrame->m_clips[clipID - 1];
}

bool RenderContext::pushDraws(DrawUniquePtr draws[], size_t drawCount)
{
  assert(m_didBeginFrame);
  assert(!m_logicalFlushes.empty());
  return m_logicalFlushes.back()->pushDraws(draws, drawCount);
}

bool RenderContext::LogicalFlush::pushDraws(
    DrawUniquePtr draws[],
    size_t drawCount)
{
  RIVE_PROF_SCOPE_L(1)
  assert(!m_hasDoneLayout);

  ensurePerFrameContainers();

  PUSH_DISABLE_CLANG_SIMD_ABI_WARNING()
  auto countsVector = m_resourceCounts.toVec();
  for (size_t i = 0; i < drawCount; ++i)
  {
    assert(!draws[i]->pixelBounds().empty());
    assert(
        m_ctx->frameSupportsClipRects() ||
        draws[i]->clipRectInverseMatrix() == nullptr);
    countsVector += draws[i]->resourceCounts().toVec();
  }
  POP_DISABLE_CLANG_SIMD_ABI_WARNING()
  Draw::ResourceCounters countsWithNewBatch = countsVector;

  // Textures and buffers have hard size limits. If the new batch doesn't fit
  // within our constraints, the caller needs to flush and try again.
  if (countsWithNewBatch.pathCount > m_ctx->m_maxPathID ||
      countsWithNewBatch.contourCount() + PaddingContourIDsPerFlush >
          kMaxContourID ||
      countsWithNewBatch.midpointFanTessSpokeCount +
              countsWithNewBatch.outerCubicTessSpokeCount >
          kMaxTessellationSpokeCountBeforePadding)
  {
    return false;
  }

  // Allocate subpasses.
  int passCountInBatch = 0;
  for (size_t i = 0; i < drawCount; ++i)
  {
    draws[i]->countSubpasses(platformFeatures());
    assert(draws[i]->prepassCount() >= 0);
    assert(draws[i]->subpassCount() >= 0);
    assert(draws[i]->prepassCount() + draws[i]->subpassCount() >= 1);
    passCountInBatch += draws[i]->prepassCount() + draws[i]->subpassCount();
  }

  // We can only reorder 32k draws at a time in atomic and depthStencil modes
  // since the sort key addresses them with a signed 16-bit index. Make sure
  // we don't exceed that limit.
  if (m_ctx->frameInterlockMode() != gpu::InterlockMode::rasterOrdering &&
      m_drawPassCount + passCountInBatch > kMaxReorderedDrawPassCount)
  {
    return false;
  }

  // Allocate final resources.
  for (size_t i = 0; i < drawCount; ++i)
  {
    if (!draws[i]->allocateResources(this))
    {
      // The draw failed to allocate resources. Give up and let the caller
      // flush and try again.
      //
      // FIXME: This works today, but the surrounding code could be
      // modified to inadvertently leave a stale dangling reference to one
      // of these draws in m_pendingFeatherAtlasDraws. This needs to be
      // revisited.
      return false;
    }
  }

  if (m_perFrame->m_draws.capacity() == 0)
  {
    // Reserve a reasonable amount of draws.
    // NOTE: Most of the rivs in our test directory have a m_draws.size() in the
    // low-hundreds, one has 1089 and one has 3726. 2k was chosen here to catch
    // all but one of these cases with no reallocations (the one remaining one
    // will have a single reallocation).
    //
    // We could (if we determine it matters) get smarter about this by reserving
    // this amount, then jumping up larger than just the standard std::vector
    // doubling
    m_perFrame->m_draws.reserve(2 * 1024);
  }

  for (size_t i = 0; i < drawCount; ++i)
  {
    m_perFrame->m_draws.push_back(std::move(draws[i]));
    // Note: not updating m_combinedDrawBounds here because it will get done
    // in tightenClipBounds later, after we've determined the minimal write
    // sizes for any clips.
    m_combinedDrawContents |= m_perFrame->m_draws.back()
                                  ->combinedDrawContents();
  }

  m_resourceCounts = countsWithNewBatch;
  m_drawPassCount += passCountInBatch;
  return true;
}

bool RenderContext::LogicalFlush::allocateGradient(
    const Gradient* gradient,
    gpu::ColorRampLocation* colorRampLocation)
{
  RIVE_PROF_SCOPE_L(2)
  assert(!m_hasDoneLayout);

  ensurePerFrameContainers();

  const float* stops = gradient->stops();
  size_t stopCount = gradient->count();
  assert(stopCount > 0); // RiveRenderFactory guarantees this.

  if (gradient->paintType() != PaintType::angularGradient &&
      (stopCount == 1 || (stopCount == 2 && stops[0] == 0 && stops[1] == 1)))
  {
    // This is a simple gradient that can be implemented by a two-texel
    // color ramp.
    // Note that angular gradients rely on being complex always (even if the
    // stops would otherwise play nice), as it uses texture wrapping to wrap
    // back around.
    const ColorInt* colors = gradient->colors();
    TwoTexelRamp colorRamp = {
        colors[0],
        // Handle ramps with a single stop.
        colors[std::min<size_t>(1, stopCount - 1)]};
    uint64_t simpleKey;
    static_assert(sizeof(simpleKey) == sizeof(ColorInt) * 2);
    RIVE_INLINE_MEMCPY(&simpleKey, &colorRamp, sizeof(ColorInt) * 2);
    uint32_t rampTexelsIdx;
    auto iter = m_perFrame->m_simpleGradients.find(simpleKey);
    if (iter != m_perFrame->m_simpleGradients.end())
    {
      // This gradient is already in the texture.
      rampTexelsIdx = iter->second;
    }
    else
    {
      if (gradient_data_height(
              m_perFrame->m_pendingSimpleGradDraws.size() + 1,
              m_perFrame->m_pendingComplexGradDraws.size()) > kMaxTextureHeight)
      {
        // We ran out of rows in the gradient texture. Caller has to
        // flush and try again.
        return false;
      }
      rampTexelsIdx = math::lossless_numeric_cast<uint32_t>(
          m_perFrame->m_simpleGradients.size() * 2);
      m_perFrame->m_simpleGradients.insert({simpleKey, rampTexelsIdx});
      m_perFrame->m_pendingSimpleGradDraws.push_back(colorRamp);
      // Simple gradients get uploaded to the GPU as a single GradientSpan
      // instance.
      ++m_pendingGradSpanCount;
    }
    colorRampLocation->row = rampTexelsIdx / kGradTextureWidth;
    colorRampLocation->col = rampTexelsIdx % kGradTextureWidth;
  }
  else
  {
    // This is a complex gradient. Render it to an entire row of the
    // gradient texture.
    GradientContentKey key(ref_rcp(gradient));
    auto iter = m_perFrame->m_complexGradients.find(key);
    uint16_t row;
    if (iter != m_perFrame->m_complexGradients.end())
    {
      row = iter->second; // This gradient is already in the texture.
    }
    else
    {
      if (gradient_data_height(
              m_perFrame->m_pendingSimpleGradDraws.size(),
              m_perFrame->m_pendingComplexGradDraws.size() + 1) >
          kMaxTextureHeight)
      {
        // We ran out of rows in the gradient texture. Caller has to
        // flush and try again.
        return false;
      }

      row = static_cast<uint32_t>(m_perFrame->m_complexGradients.size());
      m_perFrame->m_complexGradients.emplace(std::move(key), row);
      m_perFrame->m_pendingComplexGradDraws.push_back(gradient);

      size_t spanCount = stopCount - 1;
      m_pendingGradSpanCount += spanCount;
    }
    // Store the row relative to the first complex gradient for now.
    // PathData::set() will offset this value by the number of simple
    // gradient rows once its final value is known.
    colorRampLocation->row = row;
    colorRampLocation->col = ColorRampLocation::kComplexGradientMarker;
  }
  return true;
}

bool RenderContext::LogicalFlush::allocateFeatherAtlasDraw(
    PathDraw* pathDraw,
    uint16_t drawWidth,
    uint16_t drawHeight,
    uint16_t desiredPadding,
    uint16_t* x,
    uint16_t* y,
    AABBu16* paddedRegion)
{
  RIVE_PROF_SCOPE_L(2)

  ensurePerFrameContainers();

  if (!m_featherAtlasRectanizer.has_value())
  {
    uint16_t atlasMaxSize = m_ctx->featherAtlasMaxSize();
    // Use an atlas larger than featherAtlasMaxSize if it's too small for
    // the request (meaning the render target is larger than
    // featherAtlasMaxSize).
    m_featherAtlasRectanizer.emplace(
        std::max(atlasMaxSize, drawWidth),
        std::max(atlasMaxSize, drawHeight),
        RectanizerSkyline::Allocator{&m_ctx->perFrameAllocator()});
  }

  const uint16_t atlasMaxWidth = m_featherAtlasRectanizer->width();
  const uint16_t atlasMaxHeight = m_featherAtlasRectanizer->height();
  uint16_t paddedWidth = std::min<uint16_t>(
      drawWidth + desiredPadding * 2,
      atlasMaxWidth);
  uint16_t paddedHeight = std::min<uint16_t>(
      drawHeight + desiredPadding * 2,
      atlasMaxHeight);
  int16_t ix, iy;
  if (!m_featherAtlasRectanizer->addRect(paddedWidth, paddedHeight, &ix, &iy))
  {
    // Delete the rectanizer if it wasn't big enough for this path. It will
    // be reallocated to a large enough size on the next call.
    m_featherAtlasRectanizer = std::nullopt;
    return false;
  }

  assert(ix >= 0);
  assert(iy >= 0);
  assert(ix + paddedWidth <= atlasMaxWidth);
  assert(iy + paddedHeight <= atlasMaxHeight);

  *x = ix + (paddedWidth - drawWidth) / 2;
  *y = iy + (paddedHeight - drawHeight) / 2;
  *paddedRegion = {
      math::lossless_numeric_cast<uint16_t>(ix),
      math::lossless_numeric_cast<uint16_t>(iy),
      math::lossless_numeric_cast<uint16_t>(ix + paddedWidth),
      math::lossless_numeric_cast<uint16_t>(iy + paddedHeight)};
  assert(
      (AABBu16{0, 0, atlasMaxWidth, atlasMaxHeight}).contains(*paddedRegion));

  m_featherAtlasMaxX = std::max<uint32_t>(
      m_featherAtlasMaxX,
      paddedRegion->right);
  m_featherAtlasMaxY = std::max<uint32_t>(
      m_featherAtlasMaxY,
      paddedRegion->bottom);
  assert(m_featherAtlasMaxX <= atlasMaxWidth);
  assert(m_featherAtlasMaxY <= atlasMaxHeight);

  m_perFrame->m_pendingFeatherAtlasDraws.push_back(pathDraw);
  return true;
}

#if RIVE_USE_COVERAGE_BUFFER
size_t RenderContext::LogicalFlush::allocateCoverageBufferRange(size_t length)
{
  RIVE_PROF_SCOPE_L(2)
  // Allocations must be aligned to the tile size.
  assert(length % (BUFFER_IMAGE_TILE_SIZE * BUFFER_IMAGE_TILE_SIZE) == 0u);
  uint32_t offset = m_coverageBufferLength;
  if (offset + length > m_ctx->platformFeatures().maxCoverageBufferLength)
  {
    return -1;
  }
  m_coverageBufferLength += length;
  return offset;
}
#endif

void RenderContext::logicalFlush()
{
  assert(m_didBeginFrame);

  // Reset clipping state after every logical flush because the clip buffer is
  // not preserved between render passes.
  m_clipContentID = 0;
  ++m_clipEpoch;

  // Don't issue any GPU commands between logical flushes. Instead, build up a
  // list of flushes that we will submit all at once at the end of the frame.
  m_logicalFlushes.emplace_back(new LogicalFlush(this));
}

void RenderContext::flush(const FlushResources& flushResources)
{
  RIVE_PROF_SCOPE_L(0)
  assert(m_didBeginFrame);
  assert(
      flushResources.renderTarget->width() ==
      m_frameDescriptor.renderTargetWidth);
  assert(
      flushResources.renderTarget->height() ==
      m_frameDescriptor.renderTargetHeight);

  m_triangulationController.endFrame();

  m_clipContentID = 0;
  ++m_clipEpoch;

  // Layout this frame's resource buffers and textures.
  LogicalFlush::ResourceCounters totalFrameResourceCounts;
  LogicalFlush::LayoutCounters layoutCounts;
  for (size_t i = 0; i < m_logicalFlushes.size(); ++i)
  {
    m_logicalFlushes[i]->layoutResources(
        flushResources,
        i,
        &totalFrameResourceCounts,
        &layoutCounts);
  }

  // Determine the minimum required resource allocation sizes to service this
  // flush.
  const ResourceAllocationCounts resourceRequirements = {
      .flushUniformBufferCount = m_logicalFlushes.size(),
      .pathBufferCount = totalFrameResourceCounts.pathCount +
                         layoutCounts.pathPaddingCount,
      .contourBufferCount = totalFrameResourceCounts.contourCount() +
                            layoutCounts.contourPaddingCount,
      .virtualPatchBufferCount = totalFrameResourceCounts.virtualPatchCount +
                                 layoutCounts.virtualPatchPaddingCount,
      .gradSpanBufferCount = layoutCounts.gradSpanCount +
                             layoutCounts.gradSpanPaddingCount,
      .tessSpanBufferCount = totalFrameResourceCounts
                                 .maxTessellatedSegmentCount,
      .triangleVertexBufferCount = totalFrameResourceCounts
                                               .maxTriangleVertexCount > 0
                                       ? totalFrameResourceCounts
                                                 .maxTriangleVertexCount +
                                             (m_logicalFlushes.size() + 1) *
                                                 (kTriangleVertexGroupSize - 1)
                                       : 0,
      .imageRectInstanceBufferCount = totalFrameResourceCounts.imageRectCount,
      .imageMeshInstanceBufferCount = totalFrameResourceCounts.imageMeshCount,
      .gradTextureHeight = layoutCounts.maxGradTextureHeight,
      .tessTextureHeight = layoutCounts.maxTessTextureHeight,
      .featherAtlasTextureWidth = layoutCounts.maxFeatherAtlasWidth,
      .featherAtlasTextureHeight = layoutCounts.maxFeatherAtlasHeight,
      .plsTransientBackingWidth = (layoutCounts
                                       .maxPLSTransientBackingPlaneCount > 0)
                                      ? static_cast<size_t>(
                                            m_frameDescriptor.renderTargetWidth)
                                      : 0,
      .plsTransientBackingHeight = (layoutCounts
                                        .maxPLSTransientBackingPlaneCount > 0)
                                       ? static_cast<size_t>(
                                             m_frameDescriptor
                                                 .renderTargetHeight)
                                       : 0,
      .plsTransientBackingPlaneCount = layoutCounts
                                           .maxPLSTransientBackingPlaneCount,
      .plsAtomicCoverageBackingWidth = (frameInterlockMode() ==
                                        gpu::InterlockMode::atomics)
                                           ? static_cast<size_t>(
                                                 m_frameDescriptor
                                                     .renderTargetWidth)
                                           : 0,
      .plsAtomicCoverageBackingHeight = (frameInterlockMode() ==
                                         gpu::InterlockMode::atomics)
                                            ? static_cast<size_t>(
                                                  m_frameDescriptor
                                                      .renderTargetHeight)
                                            : 0,
#if RIVE_USE_COVERAGE_BUFFER
      .coverageBufferLength = layoutCounts.maxCoverageBufferLength,
#endif
  };

  // Ensure we're within hardware limits.
  assert(resourceRequirements.gradTextureHeight <= kMaxTextureHeight);
  assert(resourceRequirements.tessTextureHeight <= kMaxTextureHeight);
  assert(
      resourceRequirements.featherAtlasTextureWidth <= featherAtlasMaxSize() ||
      resourceRequirements.featherAtlasTextureWidth <=
          frameDescriptor().renderTargetWidth);
  assert(
      resourceRequirements.featherAtlasTextureHeight <= featherAtlasMaxSize() ||
      resourceRequirements.featherAtlasTextureHeight <=
          frameDescriptor().renderTargetHeight);
  assert(
      resourceRequirements.plsTransientBackingWidth <=
      m_frameDescriptor.renderTargetWidth);
  assert(
      resourceRequirements.plsTransientBackingHeight <=
      m_frameDescriptor.renderTargetHeight);
#if RIVE_USE_COVERAGE_BUFFER
  assert(
      resourceRequirements.coverageBufferLength <=
      platformFeatures().maxCoverageBufferLength);
#endif

  PUSH_DISABLE_CLANG_SIMD_ABI_WARNING()

  // Track m_maxRecentResourceRequirements so we can trim GPU allocations when
  // steady-state usage goes down.
  m_maxRecentResourceRequirements = ResourceAllocationCounts::FromVec(simd::max(
      resourceRequirements.toVec(),
      m_maxRecentResourceRequirements.toVec()));

  // Grow resources enough to handle this flush.
  // If "allocs" already fits in our current allocations, then don't change
  // them.
  // If they don't fit, overallocate by the specified amount in order to
  // create some slack for growth.
  constexpr static ResourceAllocationCounts OVERALLOC_x4 = {
      .flushUniformBufferCount = 5,        // 125%
      .pathBufferCount = 5,                // 125%
      .contourBufferCount = 5,             // 125%
      .virtualPatchBufferCount = 5,        // 125%
      .gradSpanBufferCount = 5,            // 125%
      .tessSpanBufferCount = 5,            // 125%
      .triangleVertexBufferCount = 5,      // 125%
      .imageRectInstanceBufferCount = 5,   // 125%
      .imageMeshInstanceBufferCount = 5,   // 125%
      .gradTextureHeight = 5,              // 125%
      .tessTextureHeight = 5,              // 125%
      .featherAtlasTextureWidth = 5,       // 125%
      .featherAtlasTextureHeight = 5,      // 125%
      .plsTransientBackingWidth = 4,       // 100% (i.e., don't overallocate)
      .plsTransientBackingHeight = 4,      // 100% (i.e., don't overallocate)
      .plsTransientBackingPlaneCount = 4,  // 100% (i.e., don't overallocate)
      .plsAtomicCoverageBackingWidth = 4,  // 100% (i.e., don't overallocate)
      .plsAtomicCoverageBackingHeight = 4, // 100% (i.e., don't overallocate)
#if RIVE_USE_COVERAGE_BUFFER
      .coverageBufferLength = 5, // 125%
#endif
  };
  ResourceAllocationCounts allocs = ResourceAllocationCounts::FromVec(
      simd::if_then_else(
          resourceRequirements.toVec() <= m_currentResourceAllocations.toVec(),
          m_currentResourceAllocations.toVec(),
          (resourceRequirements.toVec() * OVERALLOC_x4.toVec()) >> 2));

  // In case the 25% growth pushed us above limits.
  allocs.gradTextureHeight = std::min<size_t>(
      allocs.gradTextureHeight,
      kMaxTextureHeight);
  allocs.tessTextureHeight = std::min<size_t>(
      allocs.tessTextureHeight,
      kMaxTextureHeight);
  allocs.featherAtlasTextureWidth = std::min<size_t>(
      allocs.featherAtlasTextureWidth,
      std::max(featherAtlasMaxSize(), frameDescriptor().renderTargetWidth));
  allocs.featherAtlasTextureHeight = std::min<size_t>(
      allocs.featherAtlasTextureHeight,
      std::max(featherAtlasMaxSize(), frameDescriptor().renderTargetHeight));
#if RIVE_USE_COVERAGE_BUFFER
  allocs.coverageBufferLength = std::min(
      allocs.coverageBufferLength,
      platformFeatures().maxCoverageBufferLength);
#endif

  // Additionally, every 5 seconds, trim resources down to the most recent
  // steady-state usage.
  double flushTime = m_impl->secondsNow();
  bool needsResourceTrim = flushTime - m_lastResourceTrimTimeInSeconds >= 5;
  if (needsResourceTrim)
  {
    // Trim GPU resource allocations to their maximum recent usage, plus
    // overallocation, and only if the recent usage is below a certain
    // threshold.
    constexpr static ResourceAllocationCounts SHRINK_THRESHOLD_x3 = {
        .flushUniformBufferCount = 2,        // 66.7%
        .pathBufferCount = 2,                // 66.7%
        .contourBufferCount = 2,             // 66.7%
        .virtualPatchBufferCount = 2,        // 66.7%
        .gradSpanBufferCount = 2,            // 66.7%
        .tessSpanBufferCount = 2,            // 66.7%
        .triangleVertexBufferCount = 2,      // 66.7%
        .imageRectInstanceBufferCount = 2,   // 66.7%
        .imageMeshInstanceBufferCount = 2,   // 66.7%
        .gradTextureHeight = 2,              // 66.7%
        .tessTextureHeight = 2,              // 66.7%
        .featherAtlasTextureWidth = 2,       // 66.7%
        .featherAtlasTextureHeight = 2,      // 66.7%
        .plsTransientBackingWidth = 3,       // 100% (i.e., always shrink)
        .plsTransientBackingHeight = 3,      // 100% (i.e., always shrink)
        .plsTransientBackingPlaneCount = 3,  // 100% (i.e., always shrink)
        .plsAtomicCoverageBackingWidth = 3,  // 100% (i.e., always shrink)
        .plsAtomicCoverageBackingHeight = 3, // 100% (i.e., always shrink)
#if RIVE_USE_COVERAGE_BUFFER
        .coverageBufferLength = 2, // 66.7%
#endif
    };
    allocs = ResourceAllocationCounts::FromVec(simd::if_then_else(
        m_maxRecentResourceRequirements.toVec() <=
            (allocs.toVec() * SHRINK_THRESHOLD_x3.toVec()) / size_t(3),
        // TODO: Do we actually need overallocation here?? Or should we just
        // trust the past 5 seconds of steady usage?
        (m_maxRecentResourceRequirements.toVec() * OVERALLOC_x4.toVec()) >> 2,
        allocs.toVec()));

    // Ensure we stayed within limits.
    assert(allocs.gradTextureHeight <= kMaxTextureHeight);
    assert(allocs.tessTextureHeight <= kMaxTextureHeight);
    assert(
        allocs.featherAtlasTextureWidth <= featherAtlasMaxSize() ||
        allocs.featherAtlasTextureWidth <= frameDescriptor().renderTargetWidth);
    assert(
        allocs.featherAtlasTextureHeight <= featherAtlasMaxSize() ||
        allocs.featherAtlasTextureHeight <=
            frameDescriptor().renderTargetHeight);
#if RIVE_USE_COVERAGE_BUFFER
    assert(
        allocs.coverageBufferLength <=
        platformFeatures().maxCoverageBufferLength);
#endif

    // Zero out m_maxRecentResourceRequirements for the next interval.
    m_maxRecentResourceRequirements = ResourceAllocationCounts();
    m_lastResourceTrimTimeInSeconds = flushTime;
  }

  assert(simd::all(allocs.toVec() >= resourceRequirements.toVec()));
  POP_DISABLE_CLANG_SIMD_ABI_WARNING()

  setResourceSizes(allocs);

  m_impl->prepareToFlush(
      flushResources.currentFrameNumber,
      flushResources.safeFrameNumber);
  if (mapResourceBuffers(resourceRequirements))
  {
    for (const auto& flush : m_logicalFlushes)
    {
      flush->writeResources();
    }

    assert(m_flushUniformData.elementsWritten() == m_logicalFlushes.size());
    assert(
        m_imageRectInstanceData.elementsWritten() ==
        totalFrameResourceCounts.imageRectCount);
    assert(
        m_imageMeshInstanceData.elementsWritten() ==
        totalFrameResourceCounts.imageMeshCount);
    assert(
        m_pathData.elementsWritten() ==
        totalFrameResourceCounts.pathCount + layoutCounts.pathPaddingCount);
    assert(
        m_contourData.elementsWritten() ==
        totalFrameResourceCounts.contourCount() +
            layoutCounts.contourPaddingCount);
    assert(
        m_virtualPatchData.elementsWritten() ==
        totalFrameResourceCounts.virtualPatchCount +
            layoutCounts.virtualPatchPaddingCount);
    assert(
        m_gradSpanData.elementsWritten() ==
        layoutCounts.gradSpanCount + layoutCounts.gradSpanPaddingCount);
    assert(
        m_tessSpanData.elementsWritten() <=
        totalFrameResourceCounts.maxTessellatedSegmentCount);
    assert(
        m_triangleVertexData.elementsWritten() <=
        totalFrameResourceCounts.maxTriangleVertexCount +
            m_logicalFlushes.size() * (kTriangleVertexGroupSize - 1));

    unmapResourceBuffers(resourceRequirements);

    // Issue logical flushes to the backend. A zero-area target has no pixels
    // to touch.
    if (m_frameDescriptor.renderTargetWidth != 0 &&
        m_frameDescriptor.renderTargetHeight != 0)
    {
      for (const auto& flush : m_logicalFlushes)
      {
        m_impl->flush(flush->desc());
      }
    }
  }
  else
  {
    fprintf(stderr, "Buffer mapping failed, cannot render.\n");
    unmapResourceBuffers(resourceRequirements);
  }

  m_impl->postFlush(flushResources);

  if (!m_logicalFlushes.empty())
  {
    m_logicalFlushes.resize(1);
    m_logicalFlushes.front()->rewind();
  }

  // Drop all memory that was allocated for this frame using
  // TrivialBlockAllocator.
  m_perFrameAllocator = m_impl->recyclePerFrameAllocator(
      flushResources,
      std::move(m_perFrameAllocator));
  assert(m_perFrameAllocator != nullptr);
  assert(m_perFrameAllocator->empty());
  m_numChopsAllocator.reset();
  m_chopVerticesAllocator.reset();
  m_tangentPairsAllocator.reset();
  m_polarSegmentCountsAllocator.reset();
  m_parametricSegmentCountsAllocator.reset();

  m_frameDescriptor = FrameDescriptor();

  RIVE_DEBUG_CODE(m_didBeginFrame = false;)

  // Wait to reset CPU-side containers until after the flush has finished.
  if (needsResourceTrim)
  {
    resetContainers();
  }
}

static uint32_t pls_transient_backing_plane_count(
    gpu::InterlockMode interlockMode,
    gpu::DrawContents combinedDrawContents)
{
  switch (interlockMode)
  {
    case gpu::InterlockMode::rasterOrdering:
      return 3; // clip, scratch, coverage
    case gpu::InterlockMode::atomics:
      return 1; // only clip (coverage is atomic)
    case gpu::InterlockMode::clockwise:
    {
      uint32_t n = 1; // coverage
      if (enums::any_flag_set(
              combinedDrawContents,
              gpu::DrawContents::activeClip | gpu::DrawContents::clipUpdate))
      {
        ++n; // clip
      }
      if (enums::is_flag_set(
              combinedDrawContents,
              gpu::DrawContents::advancedBlend))
      {
        ++n; // scratch color
      }
      return n;
    }
    case gpu::InterlockMode::depthStencil:
      return 0; // N/A
  }
  RIVE_UNREACHABLE();
}

static bool wants_fixed_function_color_output(
    const gpu::PlatformFeatures& platformFeatures,
    gpu::InterlockMode interlockMode,
    gpu::DrawContents combinedDrawContents,
    bool manuallyResolved,
    uint32_t msaaSampleCount)
{
  switch (interlockMode)
  {
    case gpu::InterlockMode::rasterOrdering:
      // rasterOrdering shaders always read the framebuffer, even with
      // srcOver blend.
      return false;

    case gpu::InterlockMode::atomics:
      return !enums::is_flag_set(
          combinedDrawContents,
          gpu::DrawContents::advancedBlend);

    case gpu::InterlockMode::clockwise:
      assert(enums::no_flags_set(
          combinedDrawContents,
          gpu::DrawContents::nonZeroFill | gpu::DrawContents::evenOddFill));
      return platformFeatures.supportsClockwiseFixedFunctionMode &&
             !enums::is_flag_set(
                 combinedDrawContents,
                 gpu::DrawContents::advancedBlend);

    case gpu::InterlockMode::depthStencil:
      // Manual MSAA resolves read the framebuffer, so they can't use
      // fixedFunctionColorOutput.
      return !manuallyResolved && !enums::is_flag_set(
                                      combinedDrawContents,
                                      gpu::DrawContents::advancedBlend);
  }

  RIVE_UNREACHABLE();
}

void RenderContext::LogicalFlush::layoutResources(
    const FlushResources& flushResources,
    size_t logicalFlushIdx,
    ResourceCounters* runningFrameResourceCounts,
    LayoutCounters* runningFrameLayoutCounts)
{
  RIVE_PROF_SCOPE_L(1)
  assert(!m_hasDoneLayout);

  const FrameDescriptor& frameDescriptor = m_ctx->frameDescriptor();

  // Reserve a path record for the clearColor paint (used by atomic mode).
  // This also allows us to index the storage buffers directly by pathID.
  ++m_resourceCounts.pathCount;

  // Reserve the padding-only contour IDs.
  m_resourceCounts.outerCubicContourCount += PaddingContourIDsPerFlush;

  // Storage buffer offsets are required to be aligned on multiples of 256.
  m_pathPaddingCount = math::padding_to_align_up<
      gpu::kPathBufferAlignmentInElements>(m_resourceCounts.pathCount);
  m_contourPaddingCount = math::padding_to_align_up<
      gpu::kContourBufferAlignmentInElements>(m_resourceCounts.contourCount());
  m_virtualPatchPaddingCount = math::padding_to_align_up<
      gpu::VirtualPatchBufferAlignmentInElements>(
      m_resourceCounts.virtualPatchCount);

  // Metal requires vertex buffers to be 256-byte aligned.
  m_gradSpanPaddingCount = math::padding_to_align_up<
      gpu::kGradSpanBufferAlignmentInElements>(m_pendingGradSpanCount);

  size_t totalTessSpokeCountWithPadding = 0;
  if ((m_resourceCounts.midpointFanTessSpokeCount |
       m_resourceCounts.outerCubicTessSpokeCount) != 0)
  {
    // midpointFan tessellation spokes reside at the beginning of the
    // tessellation texture, after 1 patch of padding spokes.
    constexpr uint32_t kPrePadding = gpu::kMidpointFanPatchSegmentSpan;
    m_midpointFanTessSpokeIdx = kPrePadding;
    m_midpointFanTessEndLocation = m_midpointFanTessSpokeIdx +
                                   math::lossless_numeric_cast<uint32_t>(
                                       m_resourceCounts
                                           .midpointFanTessSpokeCount);

    // outerCubic tessellation spokes reside after the midpointFan spokes,
    // aligned on a multiple of the outerCubic patch size.
    // We also need at least 2 padding spokes between midpoint & outer in order
    // to feed the necessary boundary flags to the vertex shader.
    uint32_t interiorPadding = math::padding_to_align_up<
                                   gpu::OuterCubicPatchSegmentSpanPlusBowtie>(
                                   m_midpointFanTessEndLocation + 2) +
                               2;
    m_outerCubicTessSpokeIdx = m_midpointFanTessEndLocation + interiorPadding;
    m_outerCubicTessEndLocation = m_outerCubicTessSpokeIdx +
                                  math::lossless_numeric_cast<uint32_t>(
                                      m_resourceCounts
                                          .outerCubicTessSpokeCount);

    // We need one more padding spoke after all the tessellation spokes.
    constexpr uint32_t kPostPadding = 1;
    totalTessSpokeCountWithPadding = m_outerCubicTessEndLocation + kPostPadding;

    assert(
        kPrePadding + interiorPadding + kPostPadding <=
        kMaxTessellationPaddingSpokeCount);
    assert(totalTessSpokeCountWithPadding <= kMaxTessellationSpokeCount);
  }

  uint32_t tessDataHeight = math::lossless_numeric_cast<uint32_t>(
      resource_texture_height<kTessTextureWidth>(
          totalTessSpokeCountWithPadding));
  if (m_resourceCounts.maxTessellatedSegmentCount != 0)
  {
    // Conservatively account for line breaks and padding in the tessellation
    // span count. In a texture, line breaks potentially introduce a new span.
    // Count the maximum number of line breaks we might encounter, which is at
    // most TWO for every line in the tessellation texture (one for a forward
    // span, and one for its reflection.)
    size_t maxSpanBreakCount = platformFeatures().tessellationTarget ==
                                       gpu::TessellationTarget::texture
                                   ? tessDataHeight * 2
                                   : 0;
    // The tessellation texture requires 3 separate spans of padding spokes (see
    // above and below).
    constexpr size_t kPaddingSpanCount = 3;
    m_resourceCounts.maxTessellatedSegmentCount += maxSpanBreakCount +
                                                   kPaddingSpanCount +
                                                   kMaxTessSpanAlignmentPadding;
  }

  auto pendingSimpleGradCount = m_perFrame.has_value()
                                    ? m_perFrame->m_pendingSimpleGradDraws
                                          .size()
                                    : 0u;
  auto pendingComplexGradCount = m_perFrame.has_value()
                                     ? m_perFrame->m_pendingComplexGradDraws
                                           .size()
                                     : 0u;

  // Complex gradients begin on the first row immediately after the simple
  // gradients.
  m_gradTextureLayout.complexOffsetY = math::lossless_numeric_cast<uint32_t>(
      resource_texture_height<gpu::kGradTextureWidthInSimpleRamps>(
          pendingSimpleGradCount));

  m_flushDesc.renderTarget = flushResources.renderTarget;
  m_flushDesc.interlockMode = m_ctx->frameInterlockMode();
  m_flushDesc.enableInkbleed = frameDescriptor.enableInkbleed;
  if (m_flushDesc.interlockMode == gpu::InterlockMode::depthStencil)
  {
    // Backends need a physical sample count in depthStencil, including 1x for
    // inkbleed (which we denote earlier using msaaSampleCount == 0).
    m_flushDesc.msaaSampleCount = std::max(frameDescriptor.msaaSampleCount, 1u);
  }
  else
  {
    m_flushDesc.msaaSampleCount = frameDescriptor.msaaSampleCount;
  }
  // A nonzero sample count is exactly what selects depthStencil.
  assert(
      (m_flushDesc.interlockMode == gpu::InterlockMode::depthStencil) ==
      (m_flushDesc.msaaSampleCount != 0));

  // In atomic mode, we may be able to skip the explicit clear of the color
  // buffer and fold it into the atomic "resolve" operation instead.
  bool doClearDuringAtomicResolve = false;

  if (logicalFlushIdx != 0)
  {
    // We always have to preserve the renderTarget between logical flushes.
    m_flushDesc.colorLoadAction = gpu::LoadAction::preserveRenderTarget;
  }
  else if (frameDescriptor.loadAction == gpu::LoadAction::clear)
  {
    // In atomic mode, we can clear during the resolve operation if the
    // clearColor is opaque (because we don't want or have a "source only"
    // blend mode).
    doClearDuringAtomicResolve = m_ctx->frameInterlockMode() ==
                                     gpu::InterlockMode::atomics &&
                                 colorAlpha(frameDescriptor.clearColor) == 255;
    m_flushDesc.colorLoadAction = doClearDuringAtomicResolve
                                      ? gpu::LoadAction::dontCare
                                      : gpu::LoadAction::clear;
  }
  else
  {
    m_flushDesc.colorLoadAction = frameDescriptor.loadAction;
  }
  m_flushDesc.colorClearValue = frameDescriptor.clearColor;

  if (doClearDuringAtomicResolve)
  {
    // In atomic mode we can accomplish a clear of the color buffer while
    // the shader resolves coverage, instead of actually clearing.
    // writeResources() will configure the fill for pathID=0 to be a solid
    // fill matching the clearColor, so if we just initialize coverage
    // buffer to solid coverage with pathID=0, the resolve step will write
    // out the correct clear color.
    assert(m_flushDesc.interlockMode == gpu::InterlockMode::atomics);
    m_flushDesc.coverageClearValue = static_cast<uint32_t>(FIXED_COVERAGE_ONE);
  }
  else if (m_flushDesc.interlockMode == gpu::InterlockMode::atomics)
  {
    // When we don't skip the initial clear in atomic mode, clear the
    // coverage buffer to pathID=0 and a transparent coverage value.
    // pathID=0 meets the requirement that pathID is always monotonically
    // increasing. Transparent coverage makes sure the clearColor doesn't
    // get written out while resolving.
    m_flushDesc.coverageClearValue = static_cast<uint32_t>(FIXED_COVERAGE_ZERO);
  }
  else
  {
    // In non-atomic mode, the coverage buffer just needs to be initialized
    // with "pathID=0" to avoid collisions with any pathIDs being rendered.
    m_flushDesc.coverageClearValue = 0;
  }

  // Adjust the clip bounds so that they are as tight on the writes/reads as
  // possible, to enable minimal scissor rectangle sizes.
  // Note: This is done here so that m_combinedDrawBounds are updated before
  // we try to use them, to ensure they're also tightened in on the clipping
  // (when scissor is supported).
  tightenClipBounds();

  if (doClearDuringAtomicResolve ||
      m_flushDesc.colorLoadAction == gpu::LoadAction::clear)
  {
    // If we're clearing then we always update the entire render target.
    m_flushDesc.renderTargetUpdateBounds = m_flushDesc.renderTarget->bounds();
  }
  else
  {
    // When we don't clear, we only update the draw bounds.
    IAABB drawBounds = m_combinedDrawBounds;
#ifdef WITH_RIVE_TOOLS
    // Account for debug AA magnification.
    drawBounds = magnifyBounds(
        drawBounds,
        frameDescriptor.testingOnly_magnification);
#endif
    m_flushDesc.renderTargetUpdateBounds = m_flushDesc.renderTarget->bounds()
                                               .intersect(drawBounds);
  }
  if (m_flushDesc.renderTargetUpdateBounds.empty())
  {
    // If this is empty it means there are no draws and no clear.
    m_flushDesc.renderTargetUpdateBounds = {0, 0, 0, 0};
  }

  m_flushDesc.virtualTileWidth = frameDescriptor.virtualTileWidth;
  m_flushDesc.virtualTileHeight = frameDescriptor.virtualTileHeight;

  m_flushDesc.manuallyResolved = m_ctx->m_impl->wantsManualRenderPassResolve(
      m_flushDesc.interlockMode,
      m_flushDesc.renderTarget,
      m_flushDesc.renderTargetUpdateBounds,
      m_flushDesc.virtualTileWidth,
      m_flushDesc.virtualTileHeight,
      m_combinedDrawContents,
      m_flushDesc.msaaSampleCount);

  m_flushDesc.fixedFunctionColorOutput = wants_fixed_function_color_output(
      m_ctx->platformFeatures(),
      m_ctx->frameInterlockMode(),
      m_combinedDrawContents,
      m_flushDesc.manuallyResolved,
      m_flushDesc.msaaSampleCount);
  if (m_flushDesc.fixedFunctionColorOutput)
  {
    m_baselineShaderMiscFlags |= gpu::ShaderMiscFlags::fixedFunctionColorOutput;
  }
  m_flushDesc.featherAtlasContentWidth = m_featherAtlasMaxX;
  m_flushDesc.featherAtlasContentHeight = m_featherAtlasMaxY;

  m_flushDesc.flushUniformDataOffsetInBytes = logicalFlushIdx *
                                              sizeof(gpu::FlushUniforms);
  m_flushDesc.pathCount = math::lossless_numeric_cast<uint32_t>(
      m_resourceCounts.pathCount);
  m_flushDesc.firstPath = runningFrameResourceCounts->pathCount +
                          runningFrameLayoutCounts->pathPaddingCount;
  m_flushDesc.contourCount = math::lossless_numeric_cast<uint32_t>(
      m_resourceCounts.contourCount());
  m_flushDesc.firstContour = runningFrameResourceCounts->contourCount() +
                             runningFrameLayoutCounts->contourPaddingCount;
  m_flushDesc.virtualPatchCount = math::lossless_numeric_cast<uint32_t>(
      m_resourceCounts.virtualPatchCount);
  m_flushDesc
      .firstVirtualPatch = runningFrameResourceCounts->virtualPatchCount +
                           runningFrameLayoutCounts->virtualPatchPaddingCount;
  m_flushDesc.gradSpanCount = math::lossless_numeric_cast<uint32_t>(
      m_pendingGradSpanCount);
  m_flushDesc.firstGradSpan = runningFrameLayoutCounts->gradSpanCount +
                              runningFrameLayoutCounts->gradSpanPaddingCount;
  m_flushDesc.gradDataHeight = math::lossless_numeric_cast<uint32_t>(
      m_gradTextureLayout.complexOffsetY + pendingComplexGradCount);
  m_flushDesc.tessDataHeight = tessDataHeight;
  m_flushDesc.tessSpokeCount = math::lossless_numeric_cast<uint32_t>(
      totalTessSpokeCountWithPadding);
  m_flushDesc.clockwiseFillOverride = frameDescriptor.clockwiseFillOverride;
  m_flushDesc.wireframe = frameDescriptor.wireframe;
  m_flushDesc.ditherMode = m_ctx->frameDescriptor().ditherMode;
#ifdef WITH_RIVE_TOOLS
  m_flushDesc.synthesizedFailureType = frameDescriptor.synthesizedFailureType;
  m_flushDesc.testingOnly_magnification = frameDescriptor
                                              .testingOnly_magnification;
#endif

  m_flushDesc.externalCommandBuffer = flushResources.externalCommandBuffer;

  PUSH_DISABLE_CLANG_SIMD_ABI_WARNING()
  *runningFrameResourceCounts = runningFrameResourceCounts->toVec() +
                                m_resourceCounts.toVec();
  POP_DISABLE_CLANG_SIMD_ABI_WARNING()

  runningFrameLayoutCounts->pathPaddingCount += m_pathPaddingCount;
  runningFrameLayoutCounts->contourPaddingCount += m_contourPaddingCount;
  runningFrameLayoutCounts
      ->virtualPatchPaddingCount += m_virtualPatchPaddingCount;
  runningFrameLayoutCounts->gradSpanCount += m_pendingGradSpanCount;
  runningFrameLayoutCounts->gradSpanPaddingCount += m_gradSpanPaddingCount;
  runningFrameLayoutCounts->maxGradTextureHeight = std::max(
      m_flushDesc.gradDataHeight,
      runningFrameLayoutCounts->maxGradTextureHeight);
  runningFrameLayoutCounts->maxTessTextureHeight = std::max(
      m_flushDesc.tessDataHeight,
      runningFrameLayoutCounts->maxTessTextureHeight);
  runningFrameLayoutCounts->maxFeatherAtlasWidth = std::max(
      m_featherAtlasMaxX,
      runningFrameLayoutCounts->maxFeatherAtlasWidth);
  runningFrameLayoutCounts->maxFeatherAtlasHeight = std::max(
      m_featherAtlasMaxY,
      runningFrameLayoutCounts->maxFeatherAtlasHeight);
  runningFrameLayoutCounts->maxPLSTransientBackingPlaneCount = std::max(
      pls_transient_backing_plane_count(
          m_flushDesc.interlockMode,
          m_combinedDrawContents),
      runningFrameLayoutCounts->maxPLSTransientBackingPlaneCount);
#if RIVE_USE_COVERAGE_BUFFER
  runningFrameLayoutCounts->maxCoverageBufferLength = std::max<size_t>(
      m_coverageBufferLength,
      runningFrameLayoutCounts->maxCoverageBufferLength);
#endif

  assert(m_flushDesc.firstPath % gpu::kPathBufferAlignmentInElements == 0);
  assert(
      m_flushDesc.firstContour % gpu::kContourBufferAlignmentInElements == 0);
  assert(
      m_flushDesc.firstGradSpan % gpu::kGradSpanBufferAlignmentInElements == 0);
  RIVE_DEBUG_CODE(m_hasDoneLayout = true;)
}

void RenderContext::LogicalFlush::pushBarriers(BarrierFlags barrierFlags)
{
  m_pendingBarriers |= barrierFlags;
}

void RenderContext::LogicalFlush::writeResources()
{
  RIVE_PROF_SCOPE_L(1)

  ensurePerFrameContainers();

  const gpu::PlatformFeatures& platformFeatures = m_ctx->platformFeatures();
  assert(m_hasDoneLayout);
  assert(m_flushDesc.firstPath == m_ctx->m_pathData.elementsWritten());

  // Wait until here before we record these texture sizes; they aren't decided
  // until after all LogicalFlushes have run layoutResources().
  m_flushDesc.featherAtlasTextureWidth = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_currentResourceAllocations.featherAtlasTextureWidth);
  m_flushDesc.featherAtlasTextureHeight = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_currentResourceAllocations.featherAtlasTextureHeight);
  m_gradTextureLayout.inverseHeight = 1.f / m_ctx->m_currentResourceAllocations
                                                .gradTextureHeight;
  m_flushDesc.gradTextureHeight = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_currentResourceAllocations.gradTextureHeight);

  // Exact tessSpan/triangleVertex counts aren't known until after their data
  // is written out.
  size_t firstTessSpokeSpan = m_ctx->m_tessSpanData.elementsWritten();
  if (m_ctx->m_triangleVertexData)
  {
    // Start on a vertex group, so neither this flush nor the one before it
    // shades the other's vertices through the wrong path offsets.
    const size_t
        groupPadding = math::padding_to_align_up<kTriangleVertexGroupSize>(
            m_ctx->m_triangleVertexData.elementsWritten());
    for (size_t i = 0; i < groupPadding; ++i)
    {
      m_ctx->m_triangleVertexData.emplace_back(Vec2D{}, 0, 0);
    }
  }
  size_t initialTriangleVertexDataSize = m_ctx->m_triangleVertexData
                                             .bytesWritten();

  size_t tessAlignmentPadding = math::padding_to_align_up<
      gpu::TessSpanBufferAlignmentInElements>(firstTessSpokeSpan);
  assert(tessAlignmentPadding <= kMaxTessSpanAlignmentPadding);
  m_ctx->m_tessSpanData.push_back_n(nullptr, tessAlignmentPadding);
  m_flushDesc.firstTessSpokeSpan = firstTessSpokeSpan + tessAlignmentPadding;
  assert(
      m_flushDesc.firstTessSpokeSpan ==
      m_ctx->m_tessSpanData.elementsWritten());

  // Write out the simple gradient data.
  constexpr static uint32_t ONE_TEXEL_FIXED = 65536 / gpu::kGradTextureWidth;
  assert(
      m_perFrame->m_simpleGradients.size() ==
      m_perFrame->m_pendingSimpleGradDraws.size());
  if (!m_perFrame->m_pendingSimpleGradDraws.empty())
  {
    size_t i = 0;
    for (auto [color0, color1] : m_perFrame->m_pendingSimpleGradDraws)
    {
      // Render each simple gradient as a single, empty GradientSpan with
      // 1px borders to the left and right.
      uint32_t y = math::lossless_numeric_cast<uint32_t>(
          i / gpu::kGradTextureWidthInSimpleRamps);
      size_t centerX = (i % gpu::kGradTextureWidthInSimpleRamps) * 2 + 1;
      uint32_t centerXFixed = math::lossless_numeric_cast<uint32_t>(
          centerX * ONE_TEXEL_FIXED);
      m_ctx->m_gradSpanData.set_back(
          centerXFixed,
          centerXFixed,
          y,
          GRAD_SPAN_FLAG_LEFT_BORDER | GRAD_SPAN_FLAG_RIGHT_BORDER,
          color0,
          color1);
      i++;
    }
  }

  // Write out the vertex data for rendering complex gradients.
  assert(
      m_perFrame->m_complexGradients.size() ==
      m_perFrame->m_pendingComplexGradDraws.size());
  if (!m_perFrame->m_pendingComplexGradDraws.empty())
  {
    // The viewport will start at simpleGradDataHeight when rendering color
    // ramps.
    uint32_t i = 0;
    for (auto* gradient : m_perFrame->m_pendingComplexGradDraws)
    {
      // Push "GradientSpan" instances that will render each section of
      // this color ramp's gradient.
      const float* stops = gradient->stops();
      const ColorInt* colors = gradient->colors();
      size_t stopCount = gradient->count();
      uint32_t y = i + m_gradTextureLayout.complexOffsetY;

      // "stop * m + a" converts a stop position to a fixed-point x
      // coordinate in the gradient texture. (In an ideal world, stops
      // would all be aligned on pixel centers for the texture sampling to
      // be identical to the gradient, but here we just stretch it across
      // kGradTextureWidth pixels and hope everything looks ok.)
      float m = (kGradTextureWidth - 1.f) * ONE_TEXEL_FIXED;
      float a = .5f * ONE_TEXEL_FIXED;
      uint32_t lastXFixed = static_cast<uint32_t>(stops[0] * m + a);
      ColorInt lastColor = colors[0];
      assert(stopCount >= 2);
      for (size_t j = 1; j < stopCount; ++j)
      {
        uint32_t xFixed = static_cast<uint32_t>(stops[j] * m + a);
        // stops[] must be ordered.
        assert(lastXFixed <= xFixed && xFixed < 65536);
        uint32_t flags = GRAD_SPAN_FLAG_COMPLEX_BORDER;
        if (j == 1)
          flags |= GRAD_SPAN_FLAG_LEFT_BORDER;
        if (j == stopCount - 1)
          flags |= GRAD_SPAN_FLAG_RIGHT_BORDER;
        m_ctx->m_gradSpanData
            .set_back(lastXFixed, xFixed, y, flags, lastColor, colors[j]);
        lastColor = colors[j];
        lastXFixed = xFixed;
      }

      i++;
    }
  }

  // Write a path record for the clearColor paint (used by atomic mode).
  // This also allows us to index the storage buffers directly by pathID.
  m_ctx->m_pathData.emplace_back(m_ctx->frameDescriptor().clearColor);

  // Reserve all the contour records up front. These are written out of order.
  assert(m_ctx->m_contourData.elementsWritten() == m_flushDesc.firstContour);
  m_ctx->m_contourData.push_back_n(nullptr, m_resourceCounts.contourCount());

  // Initialize the padding-only contours so they refer to invalid path 0.
  // (The GPU will definitely fetch these.)
  const uint32_t middlePaddingContourID = math::lossless_numeric_cast<uint32_t>(
      m_resourceCounts.midpointFanContourCount + 1);
  const uint32_t finalPaddingContourID = math::lossless_numeric_cast<uint32_t>(
      m_resourceCounts.contourCount());
  for (uint32_t contourID : {middlePaddingContourID, finalPaddingContourID})
  {
    m_ctx->m_contourData.emplace_at(
        m_flushDesc.firstContour + contourID - 1,
        Vec2D{0, 0},
        /*pathID=*/0,
        /*closed=*/true,
        /*isStroke=*/false,
        /*inkbleedComplement=*/0,
        /*spokeIndex0=*/0);
  }

  m_nextMidpointFanContourID = 1;
  m_nextOuterCubicContourID = middlePaddingContourID + 1;
  const uint32_t interiorTessPaddingCount = m_outerCubicTessSpokeIdx -
                                            m_midpointFanTessEndLocation;

  // Render padding spokes in the tessellation texture.
  if (m_flushDesc.tessDataHeight > 0)
  {
    // Padding at the beginning of the tessellation texture. (Non-depthStencil
    // mirrored contours can peek one spoke before their first.)
    pushPaddingSpokes(
        gpu::kMidpointFanPatchSegmentSpan,
        0,
        TESS_FLAG_LAST_IN_MEMORY);

    // Padding between midpointFan and outerCubic regions in the tessellation
    // texture.
    assert(interiorTessPaddingCount >= 2);
    pushPaddingSpokes(
        interiorTessPaddingCount,
        m_midpointFanTessEndLocation,
        middlePaddingContourID | TESS_FLAG_FIRST_IN_MEMORY |
            TESS_FLAG_LAST_IN_MEMORY);

    // Padding at the end of the tessellation texture. (The final contour's
    // contour-closing spoke crosses into it, then wraps or clamps.)
    pushPaddingSpokes(
        1,
        m_outerCubicTessEndLocation,
        finalPaddingContourID | TESS_FLAG_FIRST_IN_MEMORY);
  }

  // Write out all the data for our high level draws, and build up a low-level
  // draw list.
  if (!platformFeatures.supportsClipScissor &&
      m_ctx->frameInterlockMode() == gpu::InterlockMode::rasterOrdering)
  {
    for (const DrawUniquePtr& draw : m_perFrame->m_draws)
    {
      // TODO: We don't currently support a front-to-back prepass in
      // rasterOrdering mode. If we decide to support this, we will either
      // need to walk the draws backwards here, or, more likely, start
      // sorting and re-ordering in rasterOrdering mode as well.
      assert(draw->prepassCount() == 0);
      assert(draw->subpassCount() > 0);
      for (int i = 0; i < draw->subpassCount(); ++i)
      {
        // Non-depthStencil draws don't use zIndex.
        assert(m_ctx->frameInterlockMode() != gpu::InterlockMode::depthStencil);
        draw->pushToRenderContext(this, i, /*zIndex =*/0);
      }
    }
  }
  else
  {
    assert(m_drawPassCount <= kMaxReorderedDrawPassCount);

    // Sort the draw list to optimize batching, since we can only batch
    // non-overlapping draws.
    auto& indirectDrawList = m_ctx->m_indirectDrawList;
    indirectDrawList.clear();
    indirectDrawList.reserve(m_drawPassCount);

    constexpr static uint16_t kOverlapBits = 0;
    constexpr static uint16_t kDisallowOverlapMask = 0;
    constexpr static GroupingType kGroupingType = GroupingType::disjoint;

    if (m_ctx->m_intersectionBoard == nullptr)
    {
      m_ctx->m_intersectionBoard = std::make_unique<IntersectionBoard>(
          kGroupingType);
    }

    assert(m_ctx->m_intersectionBoard->groupingType() == kGroupingType);
    IntersectionBoard* intersectionBoard = m_ctx->m_intersectionBoard.get();
    intersectionBoard->resizeAndReset(
        m_flushDesc.renderTarget->width(),
        m_flushDesc.renderTarget->height());

    static constexpr SortKeyBuilder keyBuilder{
        // Our top priority in re-ordering is to group non-overlapping draws
        // together, in order to maximize batching while preserving
        // correctness.
        {.entry = SortEntry::drawGroup, .bitCount = 15},

        // Within sub-groups of non-overlapping draws, sort similar draw
        // types together.
        {.entry = SortEntry::drawType, .bitCount = 3},

        // Within sub-groups of matching draw type, sort by texture binding.
        {.entry = SortEntry::textureHash, .bitCount = 14},

        // It's less expensive to change the scissorID than texture, but
        // more expensive than the blend mode, so here's where it lives.
        {.entry = SortEntry::scissorID, .bitCount = 15},

        // If using KHR_blend_equation_advanced, we need a batching barrier
        // between draws with different blend modes. If not using
        // KHR_blend_equation_advanced, sorting by blend mode may still give
        // us better branching on the GPU.
        {.entry = SortEntry::blendMode, .bitCount = 4},

        // depthStencil mode draws strokes, fills, and even/odd with
        // different stencil settings.
        {.entry = SortEntry::drawContents, .bitCount = 9},

        // Finally, we need sorting by subpass. Without this, the
        // depthStencil subpasses (and maybe others) won't run in the
        // correct order when allSubpassesInSameDrawGroup was true.
        {.entry = SortEntry::subpassIndex, .bitCount = 3},
    };

    auto& baseDrawGroupContents = m_ctx->m_baseDrawGroupContents;
    baseDrawGroupContents.assign(
        m_perFrame->m_draws.size() * Draw::MaxSubpassCount + 1,
        gpu::DrawContents::none);

    m_ctx->m_scissorIDLookup.clear();

    // Set this to 0, any actual scissor IDs used will then start at 1.
    m_ctx->m_prevScissorID = 0;

    const bool hasDstBlend = enums::is_flag_set(
                                 m_combinedDrawContents,
                                 gpu::DrawContents::advancedBlend) &&
                             m_ctx->frameInterlockMode() ==
                                 gpu::InterlockMode::depthStencil &&
                             !platformFeatures.supportsBlendAdvancedCoherentKHR;
    const bool hasDstBlendBarriers = hasDstBlend &&
                                     !(m_ctx->frameInterlockMode() ==
                                           gpu::InterlockMode::depthStencil &&
                                       platformFeatures
                                           .supportsRasterOrderDstReads);

    // When the dstBlend barrier has no other option than to copy out a
    // texture, this copy destroys MSAA information and we can no longer
    // put subpasses in different drawGroups.
    // Otherwise, we put subpasses into different draw groups because it
    // yields better reordering.
    // TODO: This also gets set when using input attachments. Investigate
    // whether this is necessary in that case, and whether it even helps to
    // split subpasses in the first place.
    const bool
        allSubpassesInSameDrawGroup = hasDstBlend &&
                                      m_ctx->frameInterlockMode() ==
                                          gpu::InterlockMode::depthStencil &&
                                      !platformFeatures
                                           .supportsBlendAdvancedKHR;

    int16_t maxZIndex = 0;

    for (int16_t drawIndex = 0; drawIndex < int16_t(m_perFrame->m_draws.size());
         ++drawIndex)
    {
      Draw* draw = m_perFrame->m_draws[drawIndex].get();

      int16_t scissorID = 0;
      auto drawPixelBoundRect = draw->pixelBounds();

      if (platformFeatures.supportsClipScissor &&
          (draw->clipID() != 0 || draw->clippingPixelBounds().has_value()))
      {
        const auto drawClipID = draw->clipID();

        // Start with either the clipping pixel bounds (if they exist)
        // or a maximally-large rectangle.
        auto clipBounds = draw->clippingPixelBounds().value_or(
            IAABB::makeMaximal());

        if (drawClipID != 0)
        {
          // Intersect with the tightened clip bounds if there was a
          // clip in the stack (which may be tighter than it was when
          // originally rendered - but also there may have been a clip
          // rect that happened after this clip path, which is why the
          // intersect still needs to happen)
          clipBounds = clipBounds.intersect(
              getClipInfo(drawClipID).tightenedBounds);
        }

        const auto drawBounds = draw->pixelBounds();

        if (needsScissor(
                drawBounds,
                clipBounds,
                frameDescriptor().renderTargetWidth,
                frameDescriptor().renderTargetHeight))
        {
          drawPixelBoundRect = clipBounds;

          const auto clipBoundsU16 = clipBounds.clamp_cast<uint16_t>();

          // If the value is already in the map, get it, otherwise
          // we'll add the next new ID (which is 1 + the size of
          // the array, since we're using "0" as "no scissor")
          auto result = m_ctx->m_scissorIDLookup.try_emplace(
              clipBoundsU16,
              m_ctx->m_prevScissorID + 1);
          scissorID = result.first->second;
          assert(scissorID > 0);
          if (scissorID > m_ctx->m_prevScissorID)
          {
            ++m_ctx->m_prevScissorID;
          }

          // Update the scissor rect for this draw so we can
          // ensure it doesn't batch with draws with different
          // scissor rects.
#ifdef WITH_RIVE_TOOLS
          // AA magnification is a debug tool that no GMs are currently using
          // for clips. If we ever need this, the scissor needs to account for
          // their magnified bounds. (See magnifyBounds().)
          assert(frameDescriptor().testingOnly_magnification == 1);
#endif
          draw->setScissorRect(clipBoundsU16);
        }
      }

      int4 drawBounds = simd::load4i(&drawPixelBoundRect);

      // Add one extra pixel of padding to the draw bounds to make
      // absolutely certain we get no overlapping pixels, which destroy
      // the atomic shader.
      constexpr int32_t Max32i = std::numeric_limits<int32_t>::max();
      constexpr int32_t Min32i = std::numeric_limits<int32_t>::min();
      drawBounds = simd::if_then_else(
          drawBounds != int4{Min32i, Min32i, Max32i, Max32i},
          drawBounds + int4{-1, -1, 1, 1},
          drawBounds);

      // Our top priority in re-ordering is to group non-overlapping draws
      // together, in order to maximize batching while preserving
      // correctness.
      const int8_t maxSubpasses = math::lossless_numeric_cast<int8_t>(
          std::max(draw->prepassCount(), draw->subpassCount()));
      int16_t baseDrawGroupIdx = intersectionBoard->addRectangle(
          drawBounds,
          kOverlapBits,
          kDisallowOverlapMask,
          allSubpassesInSameDrawGroup ? 1 : maxSubpasses);
      assert(baseDrawGroupIdx > 0);
      assert(size_t(baseDrawGroupIdx) < baseDrawGroupContents.size());
      baseDrawGroupContents[baseDrawGroupIdx] |= draw->combinedDrawContents();
      // All subpasses share the same Z index, even if they are in different
      // drawGroups.
      const int16_t drawZIndex = baseDrawGroupIdx;
      // Update any clips we read so they account for our Z index.
      for (uint32_t clipID = draw->isClipUpdate() ? 0 : draw->clipID();
           clipID != 0;)
      {
        auto& clipInfo = getWritableClipInfo(clipID);
        clipInfo.maxReaderZIndex = std::max(
            clipInfo.maxReaderZIndex,
            drawZIndex);
        // Clips also need to consider Z indices of draws that read their nested
        // clips.
        clipID = clipInfo.parentClipID;
      }
      maxZIndex = std::max(maxZIndex, drawZIndex);
      const auto textureHash = (draw->imageTexture() != nullptr)
                                   ? draw->imageTexture()->textureResourceHash()
                                   : 0;
      // The parts of the key that every subpass shares.
      const int64_t drawKeyCommon = keyBuilder.buildPartialKey({
          {SortEntry::blendMode,
           gpu::ConvertBlendModeToPLSBlendMode(draw->blendMode())},
          {SortEntry::drawType, draw->type()},
          {SortEntry::scissorID, scissorID},

          // The hash may lose bits in the key
          {SortEntry::textureHash, textureHash, ValidateKeyEntry::no},
      });
      for (int8_t i = 0; i < maxSubpasses; ++i)
      {
        // Usually each subpass gets its own drawGroup. (The
        // intersectionBoard already reserved "maxPasses" layers of
        // drawGroupIndices for us.) Special case: all subpasses belong
        // to the same drawGroup, so only the subpassIndex and
        // drawContents can differ.
        const int16_t subpassDrawGroup = allSubpassesInSameDrawGroup
                                             ? baseDrawGroupIdx
                                             : baseDrawGroupIdx + i;
        auto subpassKey = [&](int signedSubpassIdx) {
          // drawContents are higher order in the key than
          // subpassIndex. So when subpasses share a drawGroup,
          // mismatched drawContents could cause subpasses to go out
          // of order. In this case, make them all use the same
          // combinedDrawContents so subpasses stay in order.
          const auto drawContents = allSubpassesInSameDrawGroup
                                        ? draw->combinedDrawContents()
                                        : draw->subpassDrawContents(
                                              signedSubpassIdx);
          return drawKeyCommon | int64_t(keyBuilder.buildPartialKey({
                                     {SortEntry::drawGroup, subpassDrawGroup},
                                     {SortEntry::subpassIndex, i},
                                     {SortEntry::drawContents, drawContents},
                                 }));
        };
        if (i < draw->prepassCount())
        {
          // Negating the key is an easy way to sort the prepasses
          // front-to-back, and before the subpasses.
          indirectDrawList.push_back({
              .sortKey = -subpassKey(-1 - i),
              // (because of course "-int16_t" is an "int".)
              .signedDrawIndex = static_cast<int16_t>(-drawIndex),
          });
        }
        if (i < draw->subpassCount())
        {
          indirectDrawList.push_back({
              .sortKey = subpassKey(i),
              .signedDrawIndex = drawIndex,
          });
        }
      }
    }
    assert(indirectDrawList.size() == m_drawPassCount);

    // Re-order the draws
    std::sort(
        indirectDrawList.begin(),
        indirectDrawList.end(),
        [](const auto& a, const auto& b) {
          // Break ties by signedDrawIndex. This is needed for overlappable
          // draws, as well as so multi-pass draws all execute their subpasses
          // in the same order (front-to-back for (opaque) prepasses,
          // back-to-front otherwise).
          //
          // The first pass of a draw allocates its tessellation spokes, and
          // subsequent passes reuse those same spokes from pass 1.
          //
          // Since batching is only possible when the tessellation spokes are in
          // order and contiguous, subsequent passes (hairline strokes,
          // non-dynamic-state fills) are highly likely to not batch unless we
          // guarantee their ordering by breaking the tie here.
          return a.sortKey != b.sortKey ? a.sortKey < b.sortKey
                                        : a.signedDrawIndex < b.signedDrawIndex;
        });

    assert(m_pendingBarriers == BarrierFlags::none);
    if (m_ctx->frameInterlockMode() == gpu::InterlockMode::atomics &&
        platformFeatures.atomicPLSInitNeedsDraw)
    {
      // Atomic mode sometimes needs to initialize PLS with a draw when
      // the backend can't do it with typical clear/load APIs.
      // So far only Metal needs this, and its implementation doesn't
      // require a barrier before or after.
      m_drawList.emplace_back(
          m_ctx->perFrameAllocator(),
          gpu::DrawType::renderPassInitialize,
          m_baselineShaderMiscFlags,
          gpu::DrawContents::none,
          1,
          0,
          BlendMode::srcOver,
          ImageSampler::LinearClamp(),
          BarrierFlags::none);
    }
    else if (
        m_ctx->frameInterlockMode() == gpu::InterlockMode::depthStencil &&
        m_flushDesc.colorLoadAction == gpu::LoadAction::preserveRenderTarget &&
        platformFeatures.msaaColorPreserveNeedsDraw &&
        m_flushDesc.msaaSampleCount > 1)
    {
      // When implemented with a transient attachment, MSAA needs us to
      // draw the old renderTarget contents into the framebuffer at the
      // beginning of the render pass when
      // LoadAction::preserveRenderTarget is specified.
      m_drawList.emplace_back(
          m_ctx->perFrameAllocator(),
          gpu::DrawType::renderPassInitialize,
          m_baselineShaderMiscFlags,
          gpu::DrawContents::opaquePaint,
          1,
          0,
          // A more realistic value here would be "BlendMode::none" (which
          // is what actually happens), but since that isn't a Rive blend
          // mode, we just need any value here. It will get ignored by the
          // draw.
          BlendMode::srcOver,
          ImageSampler{.filter = ImageFilter::bilinear},
          // The MSAA init reads the framebuffer, so it needs the
          // equivalent of a "dstBlend" barrier.
          BarrierFlags::dstBlend);
      m_combinedDrawContents |= m_drawList.tail()->drawContents;
      // The draw that follows the this init will need a special
      // "msaaPostInit" barrier.
      pushBarriers(BarrierFlags::msaaPostInit);
      assert(m_dstBlendBarrierListTail == &m_firstDstBlendBarrier);
      assert(m_firstDstBlendBarrier == nullptr);
      m_firstDstBlendBarrier = m_drawList.tail();
      m_dstBlendBarrierListTail = &m_drawList.tail()->nextDstBlendBarrier;
    }

    // Indicates required barriers between draws whose keys differ on the
    // given mask.
    struct BarriersForKeyDiff
    {
      int64_t mask;
      BarrierFlags barrier;
    };
    StackVector<BarriersForKeyDiff, 3> barriersForKeyDiffs;

    // Find a mask that tells us when to insert barriers, and which barriers
    // are needed. When the keys of two adjacent draws differ within this
    // bitmask, we insert a barrier between them.
    switch (m_flushDesc.interlockMode)
    {
      case gpu::InterlockMode::atomics:
      {
        // In atomic mode, we need barriers any time draws overlap.
        // Insert a barrier every time the drawGroupIdx changes.
        barriersForKeyDiffs.push_back(
            {keyBuilder.mask(SortEntry::drawGroup),
             BarrierFlags::plsAtomic | BarrierFlags::drawBatchBreak});
        // We need a plsAtomic barrier after the initial clears, loads,
        // etc.
        pushBarriers(BarrierFlags::plsAtomic | BarrierFlags::drawBatchBreak);
        break;
      }

      case gpu::InterlockMode::rasterOrdering:
      case gpu::InterlockMode::clockwise:
        // clockwise and rasterOrdering modes don't need barriers, but
        // we still reorder in order to improve batching.
        break;

      case gpu::InterlockMode::depthStencil:
      {
        // depthStencil can't splice draws that overlap because they rely on the
        // depth/stencil buffer across subpasses.
        // Instead, start a new ElementRange every time the drawGroupIdx
        // changes. (Each range runs all of its passes before the next begins.)
        // TODO: depthStencil should still allow imageMeshes to overlap.
        barriersForKeyDiffs.push_back(
            {keyBuilder.mask(SortEntry::drawGroup),
             BarrierFlags::elementRangeBreak});
        // depthStencil mode draws clips, strokes, fills, and even/odd with
        // different stencil settings, so these can't be batched.
        int64_t needsBreakMask = keyBuilder.mask(SortEntry::drawContents);
        if (m_flushDesc.enableInkbleed)
        {
          // Inkbleed AA strokes and hairlines (which also carry the
          // clockwiseFill flag when allSubpassesInSameDrawGroup) have identical
          // pipeline state, so they batch together. A stroke/fill transition
          // only needs a new ElementRange.
          // NOTE: A non-clockwise fill sets either nonZeroFill or evenOddFill,
          // so those still cause batch breaks. And we also still break between
          // fills and hairlines because they have different drawTypes.
          const int64_t strokeOrFillMask = keyBuilder.buildPartialKey(
              {{SortEntry::drawContents,
                gpu::DrawContents::stroke | gpu::DrawContents::clockwiseFill}});
          needsBreakMask &= ~strokeOrFillMask;
          barriersForKeyDiffs.push_back(
              {strokeOrFillMask, BarrierFlags::elementRangeBreak});
        }
        if (platformFeatures.supportsBlendAdvancedKHR)
        {
          // If using KHR_blend_equation_advanced, we also need to stop batching
          // between blend modes in order to change the blend equation.
          needsBreakMask |= keyBuilder.mask(SortEntry::blendMode);
        }
        // depthStencil barriers only need to prevent batching of draws for now.
        // If we also need a dstBlend barrier, that will be decided later.
        barriersForKeyDiffs.push_back(
            {needsBreakMask, BarrierFlags::drawBatchBreak});
        break;
      }
    }

    // zIndex occupies 15 bits of our packed depth value. (See common.glsl,
    // packNormalizedDepth().) If we don't have 15 bits worth of Z in this
    // flush, shift our indices so we still light up that 15th bit.
    //
    // On a float buffer, this frees up more mantissa bits for coverage, which
    // mitigates double hits. D24_S8 is already exact at any shift.
    //
    // The other reason is hypothetical. Hierarchical-Z is a huge
    // optimization for us (i.e., early depth discard, full chunks at a
    // time), but if the GPU doesn't use full precision for that coarse
    // discard, we will benefit from spacing our Z values as far apart as
    // possible. In practice this has not yet measured as a win on any
    // physical device, but it only costs a shift, so we might as well.
    const uint32_t zIndexMSB = math::msb(maxZIndex);
    assert(zIndexMSB <= DEPTH_Z_INDEX_BIT_COUNT);
    const uint32_t zIndexShift = DEPTH_Z_INDEX_BIT_COUNT - zIndexMSB;
    m_flushDesc.depthZIndexShift = zIndexShift;
#ifndef NDEBUG
    constexpr uint32_t DEPTH_Z_INDEX_MASK = (1u << DEPTH_Z_INDEX_BIT_COUNT) -
                                            1u;
    constexpr uint32_t DEPTH_Z_INDEX_TOP_BIT = 1u
                                               << (DEPTH_Z_INDEX_BIT_COUNT - 1);
    // Make sure nothing lands outside the zIndex field.
    assert(((maxZIndex << zIndexShift) & ~DEPTH_Z_INDEX_MASK) == 0);
    // Make sure the largest zIndex lights up the top bit of the field.
    assert(
        maxZIndex == 0 ||
        ((maxZIndex << zIndexShift) & DEPTH_Z_INDEX_TOP_BIT) != 0);
#endif

    // Write out the draw data from the sorted draw list, and build up a
    // condensed/batched list of low-level draws.
    constexpr int64_t BEGIN_KEY = std::numeric_limits<int64_t>::min();
    int64_t priorSignedKey = BEGIN_KEY;

    int16_t lastDrawGroupWithDstBlendBarrier = 0;
    DrawBatch* firstBatchInCurrentDstBlend = nullptr;
    bool needsFirstBatchInCurrentDstBlend = false;

    for (const auto& sortEntry : indirectDrawList)
    {
      auto signedKey = sortEntry.sortKey;
      assert(signedKey >= priorSignedKey);
      auto key = abs(signedKey);
      auto drawIndex = abs(sortEntry.signedDrawIndex);
      const int8_t keySubpassIdx = keyBuilder.extract<int8_t>(
          SortEntry::subpassIndex,
          key);
      const int16_t drawGroup = keyBuilder.extract<int16_t>(
          SortEntry::drawGroup,
          key);
      assert(drawGroup > 0);
      // All subpasses of a draw have the same zIndex, even though they're
      // in different drawGroups. Use the zIndex of the lowest subpass.
      assert(keySubpassIdx >= 0);
      const int16_t baseDrawGroup = allSubpassesInSameDrawGroup
                                        ? drawGroup
                                        : drawGroup - keySubpassIdx;
      assert(baseDrawGroup > 0);
      Draw* draw = m_perFrame->m_draws[drawIndex].get();
      int16_t drawZIndex = baseDrawGroup;
      if (draw->isClipUpdate() && draw->clipID() != 0)
      {
        // A clip update can only be Z-occluded by paths that also Z-occlude
        // every one of its readers.
        drawZIndex = getClipInfo(draw->clipID()).maxReaderZIndex;
        // Every clip has a reader. And readers are always at a higher Z index.
        assert(drawZIndex > baseDrawGroup);
      }
      const uint32_t zIndex = uint32_t(drawZIndex) << zIndexShift;
      assert(zIndex < (1u << DEPTH_Z_INDEX_BIT_COUNT));

      // Negative keys are a prepass, which pushToRenderContext() indexes
      // negatively.
      const int8_t signedSubpassIdx = signedKey < 0 ? -1 - keySubpassIdx
                                                    : keySubpassIdx;

      assert(
          (allSubpassesInSameDrawGroup
               ? draw->combinedDrawContents()
               : draw->subpassDrawContents(signedSubpassIdx)) ==
          keyBuilder.extract<gpu::DrawContents>(SortEntry::drawContents, key));
      assert(
          draw->blendMode() != BlendMode::srcOver == draw->hasAdvancedBlend());
      assert(enums::all_flags_set(
          baseDrawGroupContents[baseDrawGroup],
          draw->combinedDrawContents()));

      // The first draw never gets simple barriers. If barriers are required
      // before the first draw, those get scheduled outside this loop.
      if (priorSignedKey != BEGIN_KEY)
      {
        for (auto [mask, barriers] : barriersForKeyDiffs)
        {
          if ((priorSignedKey & mask) != (signedKey & mask))
          {
            pushBarriers(barriers);
          }
        }
      }
      priorSignedKey = signedKey;

      // dstBlend barriers have to go on the first batch in the drawGroup.
      // Otherwise we might see something get reordered like this:
      //
      //   - drawA, subpass0
      //   - dstBlendBarrier (because drawB has a dstBlend)
      //   - drawB, subpass0
      //   - drawA, subpass1
      //   - drawB, subpass1
      //
      // In this scenario, drawA gets a dstBlend barrier between subpasses. When
      // dstBlend is implemented as a texture copy, it interrupts the render
      // pass and resolves MSAA, causing the MSAA data to be lost between
      // supbasses of drawA.
      //
      // Since drawA and drawB don't overlap, the correct solution is to only
      // apply barriers on the first batch of a drawGroup:
      //
      //   - dstBlendBarrier (because drawB has a dstBlend)
      //   - drawA, subpass0
      //   - drawB, subpass0
      //   - drawA, subpass1
      //   - drawB, subpass1
      //
      // (This also leads to fewer barriers overall.)
      if (hasDstBlendBarriers && signedSubpassIdx == 0 &&
          baseDrawGroup != lastDrawGroupWithDstBlendBarrier &&
          enums::is_flag_set(
              baseDrawGroupContents[baseDrawGroup],
              gpu::DrawContents::advancedBlend))
      {
        assert(baseDrawGroup > lastDrawGroupWithDstBlendBarrier);
        pushBarriers(
            gpu::BarrierFlags::dstBlend | gpu::BarrierFlags::drawBatchBreak);
        lastDrawGroupWithDstBlendBarrier = baseDrawGroup;
        firstBatchInCurrentDstBlend = nullptr;
        needsFirstBatchInCurrentDstBlend = true;
      }

      DrawBatch* batch = draw->pushToRenderContext(
          this,
          signedSubpassIdx,
          zIndex);
      if (batch == nullptr)
      {
        continue;
      }

      if (platformFeatures.supportsClipScissor)
      {
        batch->scissorRect = draw->scissorRect();
      }

      if (signedSubpassIdx != 0)
      {
        // Advanced blend and clip barriers never occur in a prepass, and always
        // before the first subpass.
        continue;
      }

      if (needsFirstBatchInCurrentDstBlend)
      {
        firstBatchInCurrentDstBlend = batch;
        addBatchToDstBarrierList(firstBatchInCurrentDstBlend);
        needsFirstBatchInCurrentDstBlend = false;
      }

      if (hasDstBlendBarriers && draw->hasAdvancedBlend())
      {
        assert(firstBatchInCurrentDstBlend != nullptr);
        assert(enums::is_flag_set(
            firstBatchInCurrentDstBlend->barriers,
            BarrierFlags::dstBlend));
        assert(draw->nextDstRead() == nullptr);

        firstBatchInCurrentDstBlend->dstReadList = draw->addToDstReadList(
            firstBatchInCurrentDstBlend->dstReadList);

        // We either added ourselves to the dstBlendBarrier list or merged into
        // a batch that was already part of it.
        assert(
            m_dstBlendBarrierListTail ==
            &firstBatchInCurrentDstBlend->nextDstBlendBarrier);
      }

      if (m_ctx->frameInterlockMode() == gpu::InterlockMode::depthStencil)
      {
        // depthStencil doesn't mix srcOver draws with advanced blend draws.
        assert(
            enums::is_flag_set(
                batch->shaderFeatures,
                gpu::ShaderFeatures::ENABLE_ADVANCED_BLEND) ==
            (draw->blendMode() != BlendMode::srcOver));

        // If using KHR_blend_equation_advanced, we can't mix blend modes in a
        // depthStencil batch.
        assert(
            !m_ctx->platformFeatures().supportsBlendAdvancedKHR ||
            batch->firstBlendMode == draw->blendMode());
      }
    }
  }

  // Some modes need one more draw to resolve all the pixels.
  if (m_ctx->frameInterlockMode() == gpu::InterlockMode::atomics ||
      m_flushDesc.manuallyResolved)
  {
    m_drawList.emplace_back(
        m_ctx->perFrameAllocator(),
        gpu::DrawType::renderPassResolve,
        m_baselineShaderMiscFlags,
        (m_ctx->frameInterlockMode() == gpu::InterlockMode::atomics)
            ? gpu::DrawContents::none
            : gpu::DrawContents::opaquePaint,
        1,
        0,
        BlendMode::srcOver,
        ImageSampler::LinearClamp(),
        (m_ctx->frameInterlockMode() == gpu::InterlockMode::atomics)
            ? BarrierFlags::plsAtomicPreResolve
            : BarrierFlags::preManualResolve);
    m_combinedDrawContents |= m_drawList.tail()->drawContents;
  }

  // Build the virtual patch buffer now that the drawList is complete.
  assert(
      m_ctx->m_virtualPatchData.elementsWritten() ==
      m_flushDesc.firstVirtualPatch);
  if (m_flushDesc.virtualPatchCount > 0)
  {
    assert(!m_drawList.empty());
    for (gpu::DrawBatch& batch :
         NextPtrRange<gpu::DrawBatch>(m_drawList.head()))
    {
      if (!gpu::drawTypeUsesVirtualPatches(batch.drawType))
      {
        continue;
      }

      // Build a contiguous run of virtual patches for this batch's elementRange
      // list.
      const uint32_t firstVirtualPatch = math::lossless_numeric_cast<uint32_t>(
          m_ctx->m_virtualPatchData.elementsWritten() -
          m_flushDesc.firstVirtualPatch);
      const uint32_t patchIdxShift = gpu::dsPatchIdxShift(batch.drawType);
      const bool isInkbleedStroke = gpu::drawTypeIsDepthAAStroke(
          batch.drawType);
      StackVector<uint32_t, 2> subpassFlags;
      if (isInkbleedStroke)
      {
        // Inkbleed strokes (and hairlines) render in two passes: a depth-only
        // pass followed by color. We select the pass by vertex flags rather
        // than pipeline state.
        subpassFlags.push_back(
            VERTEX_FLAG_DISABLE_COLOR_WRITE | VERTEX_FLAG_STROKE_DEPTH_PASS);
      }
      subpassFlags.push_back(0);
      // Since linked ElementRanges can overlap in pixels, and since subpasses
      // communicate with the depth buffer, we need to iterate all subpasses
      // before moving on to the next range.
      for (const gpu::DrawBatch::ElementRange& range : batch.elementRanges())
      {
        const auto emitBand = [&](uint32_t flags, uint32_t band) {
          for (uint32_t i = 0; i < range.count; ++i)
          {
            // This is the "real" baseVertex that the shader will load for this
            // virtual patch.
            m_ctx->m_virtualPatchData.emplace_back(
                (range.base + (i << gpu::DSStrokePatchIdxShift)) |
                (band << gpu::DSStrokeBandShift) | flags);
          }
        };
        if (isInkbleedStroke && !(range.base & VERTEX_FLAG_HAIRLINE_STROKE))
        {
          // Inkbleed polar strokes are composed of 5 separate bands of virtual
          // patches (built from 3 geometric patches):
          //
          //   0:   solid body color
          //   1-2: inner/outer AA depth (to accumulate max coverage)
          //   3-4: inner/outer AA color
          //
          // (Since the center body band has solid coverage, it's already max
          // all throughout and doesn't need the depth pass, which is why we can
          // get away with 5 instead of 6.)
          //
          // Emit the body band first. Since it doesn't have a depth pass, its
          // max-coverage pixels need to go first in order to win over AA bands.
          emitBand(subpassFlags.back(), 1);
          for (uint32_t flags : subpassFlags)
          {
            emitBand(flags, 0);
            emitBand(flags, 2);
          }
        }
        else
        {
          // Hairline strokes only draw the outer AA band (lanes 0 & 1).
          // MSAA strokes only draw the solid body band (lanes 1 & 2).
          const bool isMSAAStroke = batch.drawType == DrawType::depthStrokes;
          const uint32_t band = isMSAAStroke ? 1 : 0;
          for (uint32_t flags : subpassFlags)
            emitBand(flags, band);
        }
      }

      // Replace the batch's elementRange list with the single contiguous run
      // of virtual patches we just built. (The virtual patch buffer carries all
      // the flags, so the range doesn't need them anymore.)
      const uint32_t virtualPatchCount = math::lossless_numeric_cast<uint32_t>(
          m_ctx->m_virtualPatchData.elementsWritten() -
          m_flushDesc.firstVirtualPatch - firstVirtualPatch);
      batch.elementRange = gpu::DrawBatch::ElementRange(
          virtualPatchCount,
          firstVirtualPatch << patchIdxShift);
      batch.elementRangeTail = &batch.elementRange;
    }
  }
  assert(
      m_ctx->m_virtualPatchData.elementsWritten() ==
      m_flushDesc.firstVirtualPatch + m_flushDesc.virtualPatchCount);

  // Write out the draws to the feather atlas. Do this after the main draws
  // (even though the atlas ones execute first) so that our path info and Z
  // index are decided and available to pushFeatherAtlasTessellation().
  if (!m_perFrame->m_pendingFeatherAtlasDraws.empty())
  {
    AABBu16 fullAtlasViewport = {
        0,
        0,
        m_flushDesc.featherAtlasContentWidth,
        m_flushDesc.featherAtlasContentHeight};
    gpu::AtlasDrawBatch*
        currentBatch = m_ctx->perFrameAllocator()
                           .makePODArray<gpu::AtlasDrawBatch>(
                               m_perFrame->m_pendingFeatherAtlasDraws.size());
    // Iterate the atlas draws 4 times so we can sort by fill / stroke /
    // scissored / not, and batch together the draws that don't have
    // scissor.
    for (bool stroked : {false, true})
    {
      if (stroked)
      {
        m_flushDesc.featherAtlasStrokeBatches = currentBatch;
      }
      else
      {
        m_flushDesc.featherAtlasFillBatches = currentBatch;
      }
      for (bool scissored : {false, true})
      {
        gpu::AtlasDrawBatch* lastBatch = nullptr;
        for (PathDraw* draw : m_perFrame->m_pendingFeatherAtlasDraws)
        {
          if (draw->isStroke() != stroked ||
              draw->featherAtlasScissorEnabled() != scissored)
          {
            continue;
          }
          uint32_t tessSpokeCount, tessBaseSpoke;
          draw->pushFeatherAtlasTessellation(
              this,
              &tessSpokeCount,
              &tessBaseSpoke);
          uint32_t patchCount = tessSpokeCount /
                                gpu::kMidpointFanPatchSegmentSpan;
          uint32_t basePatch = tessBaseSpoke /
                               gpu::kMidpointFanPatchSegmentSpan;
          assert(patchCount > 0);
          assert(
              patchCount * gpu::kMidpointFanPatchSegmentSpan == tessSpokeCount);
          assert(
              basePatch * gpu::kMidpointFanPatchSegmentSpan == tessBaseSpoke);
          if (lastBatch == nullptr || scissored)
          {
            lastBatch = currentBatch++;
            *lastBatch = {
                lastBatch->scissor = scissored ? draw->featherAtlasScissor()
                                               : fullAtlasViewport,
                lastBatch->patchCount = patchCount,
                lastBatch->basePatch = basePatch,
            };
          }
          else
          {
            assert(lastBatch->basePatch + lastBatch->patchCount == basePatch);
            lastBatch->patchCount += patchCount;
          }
        }
      }
      if (stroked)
      {
        m_flushDesc
            .featherAtlasStrokeBatchCount = currentBatch -
                                            m_flushDesc
                                                .featherAtlasStrokeBatches;
      }
      else
      {
        m_flushDesc.featherAtlasFillBatchCount = currentBatch -
                                                 m_flushDesc
                                                     .featherAtlasFillBatches;
      }
    }
    assert(
        m_flushDesc.featherAtlasFillBatchCount +
            m_flushDesc.featherAtlasStrokeBatchCount ==
        currentBatch - m_flushDesc.featherAtlasFillBatches);
    assert(
        m_flushDesc.featherAtlasFillBatchCount +
            m_flushDesc.featherAtlasStrokeBatchCount <=
        m_perFrame->m_pendingFeatherAtlasDraws.size());
  }

  assert(
      m_nextMidpointFanContourID ==
      m_resourceCounts.midpointFanContourCount + 1);
  assert(m_nextOuterCubicContourID == m_resourceCounts.contourCount());

  // Pad our buffers to 256-byte alignment.
  m_ctx->m_pathData.push_back_n(nullptr, m_pathPaddingCount);
  m_ctx->m_contourData.push_back_n(nullptr, m_contourPaddingCount);
  m_ctx->m_virtualPatchData.push_back_n(nullptr, m_virtualPatchPaddingCount);
  m_ctx->m_gradSpanData.push_back_n(nullptr, m_gradSpanPaddingCount);

  assert(
      m_ctx->m_pathData.elementsWritten() ==
      m_flushDesc.firstPath + m_resourceCounts.pathCount + m_pathPaddingCount);
  assert(
      m_ctx->m_contourData.elementsWritten() ==
      m_flushDesc.firstContour + m_resourceCounts.contourCount() +
          m_contourPaddingCount);
  assert(
      m_ctx->m_virtualPatchData.elementsWritten() ==
      m_flushDesc.firstVirtualPatch + m_flushDesc.virtualPatchCount +
          m_virtualPatchPaddingCount);
  assert(
      m_ctx->m_gradSpanData.elementsWritten() == m_flushDesc.firstGradSpan +
                                                     m_pendingGradSpanCount +
                                                     m_gradSpanPaddingCount);
  assert(m_midpointFanTessSpokeIdx == m_midpointFanTessEndLocation);
  assert(m_outerCubicTessSpokeIdx == m_outerCubicTessEndLocation);

  // Some of the flushDescriptor's data isn't known until after
  // writeResources(). Update it now that it's known.
  m_flushDesc.combinedShaderFeatures = m_combinedShaderFeatures;

#if RIVE_USE_COVERAGE_BUFFER
  if (m_coverageBufferLength > 0)
  {
    // The coverage buffer prefix gets reset to zero when the buffer is
    // reallocated, so wait until here to get the prefix.
    m_flushDesc.coverageBufferPrefix = m_ctx->incrementCoverageBufferPrefix(
        &m_flushDesc.needsCoverageBufferClear);
  }
#endif

  m_flushDesc.tessSpokeSpanCount = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_tessSpanData.elementsWritten() - m_flushDesc.firstTessSpokeSpan);

  m_flushDesc.hasTriangleVertices = m_ctx->m_triangleVertexData
                                        .bytesWritten() !=
                                    initialTriangleVertexDataSize;

  m_flushDesc.drawList = &m_drawList;
  m_flushDesc.firstDstBlendBarrier = m_firstDstBlendBarrier;
  // Write out the uniforms for this flush now that the flushDescriptor is
  // complete.
  m_ctx->m_flushUniformData.emplace_back(m_flushDesc, platformFeatures);

#ifndef NDEBUG
  for (const DrawBatch& batch : *m_flushDesc.drawList)
  {
    assert((batch.drawContents & m_combinedDrawContents) == batch.drawContents);
    assert(
        (batch.shaderFeatures & m_flushDesc.combinedShaderFeatures) ==
        batch.shaderFeatures);
  }
#endif
}

void RenderContext::LogicalFlush::tightenClipBounds()
{
  assert(
      m_combinedDrawBounds == IAABB::makeMaximallyNegative() &&
      "m_combinedDrawBounds should not have been updated yet");

  if (!m_perFrame.has_value())
  {
    // There is no draw list so there are no draws to tighten bounds on
    return;
  }

  // Iterate through the draws in reverse - this ensures that all paths
  // clipped by a given clip update will update read bounds first, then any
  // nested clips will update, and all bounds state should bubble nicely to
  // the top.
  for (size_t i = m_perFrame->m_draws.size() - 1; i != size_t(-1); i--)
  {
    const auto& draw = m_perFrame->m_draws[i];

    // Depending on whether the platform supports clip scissor or not, use
    // the clipped bounds or the pixel bounds as the default bounds for
    // calculating the combined bounds.
    IAABB drawBoundsForCombinedBounds = m_ctx->platformFeatures()
                                                .supportsClipScissor
                                            ? draw->clippedPixelBounds()
                                            : draw->pixelBounds();

    if (draw->clipID() == 0)
    {
      // Do nothing here, but we'll update the combined draw bounds after
      // the `else`s.
    }
    else if (draw->isClipUpdate())
    {
      auto& clipInfo = getWritableClipInfo(draw->clipID());

      // Ensure the clip's write bounds are as tight on both the clip
      // shape and all reads as possible.
      clipInfo.tightenedBounds = clipInfo.tightenedBounds.intersect(
          clipInfo.readBounds);

      if (m_ctx->platformFeatures().supportsClipScissor)
      {
        // Bring in the draw bounds for combining based on the
        // newly-tightened bounds.
        assert(drawBoundsForCombinedBounds.contains(clipInfo.tightenedBounds));
        drawBoundsForCombinedBounds = clipInfo.tightenedBounds
                                          .lossless_numeric_cast<int32_t>();
      }

      if (draw->hasActiveClip())
      {
        assert(clipInfo.parentClipID != 0);

        // This is a nested clip so we need to additionally add its
        // adjusted bounds to its parent clip as its read bounds.
        auto& parentClipInfo = getWritableClipInfo(clipInfo.parentClipID);
        parentClipInfo.readBounds = parentClipInfo.readBounds.join(
            clipInfo.tightenedBounds);
      }
      else
      {
        assert(clipInfo.parentClipID == 0);
      }
    }
    else if (draw->hasActiveClip())
    {
      // Anything else with a clip should add itself to the clip's read
      // bounds.
      auto& clipInfo = getWritableClipInfo(draw->clipID());
      clipInfo.readBounds = clipInfo.readBounds.join(
          draw->clippedPixelBounds().clamp_cast<uint16_t>());
    }

    m_combinedDrawBounds = m_combinedDrawBounds.join(
        drawBoundsForCombinedBounds);
  }
}

void RenderContext::setResourceSizes(
    ResourceAllocationCounts allocs,
    bool forceRealloc)
{
  RIVE_PROF_SCOPE_L(1)
#if 0
    class Logger
    {
    public:
        void logSize(const char* name,
                     size_t oldSize,
                     size_t newSize,
                     size_t newSizeInBytes)
        {
            m_totalSizeInBytes += newSizeInBytes;
            if (oldSize == newSize)
            {
                return;
            }
            if (!m_hasChanged)
            {
                printf("RenderContext::setResourceSizes():\n");
                m_hasChanged = true;
            }
            printf("  resize %s: %zu -> %zu (%zu KiB)\n",
                   name,
                   oldSize,
                   newSize,
                   newSizeInBytes >> 10);
        }

        void logTextureSize(const char* widthName,
                            const char* heightName,
                            size_t oldWidth,
                            size_t oldHeight,
                            size_t newWidth,
                            size_t newHeight,
                            size_t bytesPerPixel)
        {
            m_totalSizeInBytes += newHeight * newWidth * bytesPerPixel;
            if (oldWidth == newWidth && oldHeight == newHeight)
            {
                return;
            }
            if (!m_hasChanged)
            {
                printf("RenderContext::setResourceSizes():\n");
                m_hasChanged = true;
            }
            printf("  resize %s x %s: %zu x %zu -> %zu x %zu (%zu KiB)\n",
                   widthName,
                   heightName,
                   oldWidth,
                   oldHeight,
                   newWidth,
                   newHeight,
                   (newHeight * newWidth * bytesPerPixel) >> 10);
        }

        void logTexture3dSize(const char* name,
                              size_t oldWidth,
                              size_t oldHeight,
                              size_t oldDepth,
                              size_t newWidth,
                              size_t newHeight,
                              size_t newDepth,
                              size_t bytesPerPixel)
        {
            m_totalSizeInBytes += newHeight * newWidth * bytesPerPixel;
            if (oldWidth == newWidth && oldHeight == newHeight &&
                oldDepth == newDepth)
            {
                return;
            }
            if (!m_hasChanged)
            {
                printf("RenderContext::setResourceSizes():\n");
                m_hasChanged = true;
            }
            printf("  resize %s: [%zu x %zu x %zu] -> [%zu x %zu x %zu] "
                   "(%zu KiB)\n",
                   name,
                   oldWidth,
                   oldHeight,
                   oldDepth,
                   newWidth,
                   newHeight,
                   newDepth,
                   (newHeight * newWidth * newDepth * bytesPerPixel) >> 10);
        }

        ~Logger()
        {
            if (!m_hasChanged)
            {
                return;
            }
            printf("  TOTAL GPU resource usage: %zu KiB\n",
                   m_totalSizeInBytes >> 10);
        }

    private:
        size_t m_totalSizeInBytes = 0;
        bool m_hasChanged = false;
    } logger;
// Disabling clang format here because it's mis-formatting these in the
// version we have on CI (which is fighting with newer versions).
// clang-format off
#define LOG_BUFFER_RING_SIZE(NAME, ITEM_SIZE_IN_BYTES)                         \
    logger.logSize(#NAME,                                                      \
                   m_currentResourceAllocations.NAME,                          \
                   allocs.NAME,                                                \
                   allocs.NAME * ITEM_SIZE_IN_BYTES * gpu::kBufferRingSize)
// clang-format on
#define LOG_TEXTURE_SIZE(NAME, BYTES_PER_VALUE)                                \
  logger.logSize(                                                              \
      #NAME,                                                                   \
      m_currentResourceAllocations.NAME,                                       \
      allocs.NAME,                                                             \
      allocs.NAME*(BYTES_PER_VALUE))
#define LOG_TEXTURE_2D_SIZE(NAME, WIDTH_NAME, HEIGHT_NAME, BYTES_PER_PIXEL)    \
  logger.logTexture3dSize(                                                     \
      NAME,                                                                    \
      m_currentResourceAllocations.WIDTH_NAME,                                 \
      m_currentResourceAllocations.HEIGHT_NAME,                                \
      1,                                                                       \
      allocs.WIDTH_NAME,                                                       \
      allocs.HEIGHT_NAME,                                                      \
      1,                                                                       \
      BYTES_PER_PIXEL)
#define LOG_TEXTURE_3D_SIZE(                                                   \
    NAME,                                                                      \
    WIDTH_NAME,                                                                \
    HEIGHT_NAME,                                                               \
    DEPTH_NAME,                                                                \
    BYTES_PER_PIXEL)                                                           \
  logger.logTexture3dSize(                                                     \
      NAME,                                                                    \
      m_currentResourceAllocations.WIDTH_NAME,                                 \
      m_currentResourceAllocations.HEIGHT_NAME,                                \
      m_currentResourceAllocations.DEPTH_NAME,                                 \
      allocs.WIDTH_NAME,                                                       \
      allocs.HEIGHT_NAME,                                                      \
      allocs.DEPTH_NAME,                                                       \
      BYTES_PER_PIXEL)
#define LOG_BUFFER_SIZE(NAME, BYTES_PER_ELEMENT)                               \
  logger.logSize(                                                              \
      #NAME,                                                                   \
      m_currentResourceAllocations.NAME,                                       \
      allocs.NAME,                                                             \
      allocs.NAME* BYTES_PER_ELEMENT)
#else
#define LOG_BUFFER_RING_SIZE(NAME, ITEM_SIZE_IN_BYTES)
#define LOG_TEXTURE_SIZE(NAME, BYTES_PER_ROW)
#define LOG_TEXTURE_2D_SIZE(NAME, WIDTH_NAME, HEIGHT_NAME, BYTES_PER_PIXEL)
#define LOG_TEXTURE_3D_SIZE(                                                   \
    NAME,                                                                      \
    WIDTH_NAME,                                                                \
    HEIGHT_NAME,                                                               \
    DEPTH_NAME,                                                                \
    BYTES_PER_PIXEL)
#define LOG_BUFFER_SIZE(NAME, BYTES_PER_ELEMENT)
#endif

  LOG_BUFFER_RING_SIZE(flushUniformBufferCount, sizeof(gpu::FlushUniforms));
  if (allocs.flushUniformBufferCount !=
          m_currentResourceAllocations.flushUniformBufferCount ||
      forceRealloc)
  {
    m_impl->resizeFlushUniformBuffer(
        allocs.flushUniformBufferCount * sizeof(gpu::FlushUniforms));
  }

  LOG_BUFFER_RING_SIZE(pathBufferCount, sizeof(gpu::PathData));
  if (allocs.pathBufferCount != m_currentResourceAllocations.pathBufferCount ||
      forceRealloc)
  {
    m_impl->resizePathBuffer(
        allocs.pathBufferCount * sizeof(gpu::PathData),
        gpu::PathData::kBufferStructure);
  }

  LOG_BUFFER_RING_SIZE(contourBufferCount, sizeof(gpu::ContourData));
  if (allocs.contourBufferCount !=
          m_currentResourceAllocations.contourBufferCount ||
      forceRealloc)
  {
    m_impl->resizeContourBuffer(
        allocs.contourBufferCount * sizeof(gpu::ContourData),
        gpu::ContourData::kBufferStructure);
  }

  LOG_BUFFER_RING_SIZE(virtualPatchBufferCount, sizeof(gpu::VirtualPatchData));
  if (allocs.virtualPatchBufferCount !=
          m_currentResourceAllocations.virtualPatchBufferCount ||
      forceRealloc)
  {
    m_impl->resizeVirtualPatchBuffer(
        allocs.virtualPatchBufferCount * sizeof(gpu::VirtualPatchData),
        gpu::VirtualPatchData::kBufferStructure);
  }

  LOG_BUFFER_RING_SIZE(gradSpanBufferCount, sizeof(gpu::GradientSpan));
  if (allocs.gradSpanBufferCount !=
          m_currentResourceAllocations.gradSpanBufferCount ||
      forceRealloc)
  {
    m_impl->resizeGradSpanBuffer(
        allocs.gradSpanBufferCount * sizeof(gpu::GradientSpan));
  }

  LOG_BUFFER_RING_SIZE(tessSpanBufferCount, sizeof(gpu::TessSpokeSpan));
  if (allocs.tessSpanBufferCount !=
          m_currentResourceAllocations.tessSpanBufferCount ||
      forceRealloc)
  {
    m_impl->resizeTessSpokeSpanBuffer(
        allocs.tessSpanBufferCount * sizeof(gpu::TessSpokeSpan));
  }

  LOG_BUFFER_RING_SIZE(triangleVertexBufferCount, sizeof(gpu::TriangleVertex));
  if (allocs.triangleVertexBufferCount !=
          m_currentResourceAllocations.triangleVertexBufferCount ||
      forceRealloc)
  {
    m_impl->resizeTriangleVertexBuffer(
        allocs.triangleVertexBufferCount * sizeof(gpu::TriangleVertex));
  }

  LOG_BUFFER_RING_SIZE(
      imageRectInstanceBufferCount,
      sizeof(gpu::ImageRectInstance));
  if (allocs.imageRectInstanceBufferCount !=
          m_currentResourceAllocations.imageRectInstanceBufferCount ||
      forceRealloc)
  {
    m_impl->resizeImageRectInstanceBuffer(
        allocs.imageRectInstanceBufferCount * sizeof(gpu::ImageRectInstance));
  }

  LOG_BUFFER_RING_SIZE(
      imageMeshInstanceBufferCount,
      sizeof(gpu::ImageMeshInstance));
  if (allocs.imageMeshInstanceBufferCount !=
          m_currentResourceAllocations.imageMeshInstanceBufferCount ||
      forceRealloc)
  {
    m_impl->resizeImageMeshInstanceBuffer(
        allocs.imageMeshInstanceBufferCount * sizeof(gpu::ImageMeshInstance));
  }

  assert(allocs.gradTextureHeight <= kMaxTextureHeight);
  LOG_TEXTURE_SIZE(gradTextureHeight, gpu::kGradTextureWidth * 4);
  if (allocs.gradTextureHeight !=
          m_currentResourceAllocations.gradTextureHeight ||
      forceRealloc)
  {
    m_impl->resizeGradientTexture(
        gpu::kGradTextureWidth,
        math::lossless_numeric_cast<uint32_t>(allocs.gradTextureHeight));
  }

  assert(allocs.tessTextureHeight <= kMaxTextureHeight);
  LOG_TEXTURE_SIZE(tessTextureHeight, gpu::kTessTextureWidth * 4 * 4);
  if (allocs.tessTextureHeight !=
          m_currentResourceAllocations.tessTextureHeight ||
      forceRealloc)
  {
    m_impl->resizeTessellationStorage(math::lossless_numeric_cast<uint32_t>(
        allocs.tessTextureHeight * gpu::kTessTextureWidth));
  }

  assert(
      allocs.featherAtlasTextureWidth <= featherAtlasMaxSize() ||
      allocs.featherAtlasTextureWidth <= frameDescriptor().renderTargetWidth);
  assert(
      allocs.featherAtlasTextureHeight <= featherAtlasMaxSize() ||
      allocs.featherAtlasTextureHeight <= frameDescriptor().renderTargetHeight);
  LOG_TEXTURE_2D_SIZE(
      "featherAtlasTexture",
      featherAtlasTextureWidth,
      featherAtlasTextureHeight,
      sizeof(uint16_t));
  if (allocs.featherAtlasTextureWidth !=
          m_currentResourceAllocations.featherAtlasTextureWidth ||
      allocs.featherAtlasTextureHeight !=
          m_currentResourceAllocations.featherAtlasTextureHeight ||
      forceRealloc)
  {
    m_impl->resizeFeatherAtlasTexture(
        math::lossless_numeric_cast<uint32_t>(allocs.featherAtlasTextureWidth),
        math::lossless_numeric_cast<uint32_t>(
            allocs.featherAtlasTextureHeight));
  }

  assert(
      allocs.plsTransientBackingPlaneCount <=
      RenderContextImpl::PLS_TRANSIENT_BACKING_MAX_PLANE_COUNT);
  LOG_TEXTURE_3D_SIZE(
      "plsTransientBacking",
      plsTransientBackingWidth,
      plsTransientBackingHeight,
      plsTransientBackingPlaneCount,
      sizeof(uint32_t));
  if (allocs.plsTransientBackingWidth !=
          m_currentResourceAllocations.plsTransientBackingWidth ||
      allocs.plsTransientBackingHeight !=
          m_currentResourceAllocations.plsTransientBackingHeight ||
      allocs.plsTransientBackingPlaneCount !=
          m_currentResourceAllocations.plsTransientBackingPlaneCount ||
      forceRealloc)
  {
    m_impl->resizeTransientPLSBacking(
        math::lossless_numeric_cast<uint32_t>(allocs.plsTransientBackingWidth),
        math::lossless_numeric_cast<uint32_t>(allocs.plsTransientBackingHeight),
        math::lossless_numeric_cast<uint32_t>(
            allocs.plsTransientBackingPlaneCount));
  }

  assert(
      allocs.plsAtomicCoverageBackingWidth <= allocs.plsTransientBackingWidth);
  assert(
      allocs.plsAtomicCoverageBackingHeight <=
      allocs.plsTransientBackingHeight);
  LOG_TEXTURE_2D_SIZE(
      "plsAtomicCoverageBacking",
      plsAtomicCoverageBackingWidth,
      plsAtomicCoverageBackingHeight,
      sizeof(uint32_t));
  if (allocs.plsAtomicCoverageBackingWidth !=
          m_currentResourceAllocations.plsAtomicCoverageBackingWidth ||
      allocs.plsAtomicCoverageBackingHeight !=
          m_currentResourceAllocations.plsAtomicCoverageBackingHeight ||
      forceRealloc)
  {
    m_impl->resizeAtomicCoverageBacking(
        math::lossless_numeric_cast<uint32_t>(
            allocs.plsAtomicCoverageBackingWidth),
        math::lossless_numeric_cast<uint32_t>(
            allocs.plsAtomicCoverageBackingHeight));
  }

#if RIVE_USE_COVERAGE_BUFFER
  assert(
      allocs.coverageBufferLength <=
      platformFeatures().maxCoverageBufferLength);
  LOG_BUFFER_SIZE(coverageBufferLength, sizeof(uint32_t));
  if (allocs.coverageBufferLength !=
          m_currentResourceAllocations.coverageBufferLength ||
      forceRealloc)
  {
    m_impl->resizeCoverageBuffer(
        allocs.coverageBufferLength * sizeof(uint32_t));
    // Start the coverageBufferPrefix over at zero. This ensures the new
    // buffer gets cleared, since the only trigger for clearing it is when
    // the prefix wraps around to 0.
    m_coverageBufferPrefix = 0;
  }
#endif

  m_currentResourceAllocations = allocs;
}

bool RenderContext::mapResourceBuffers(
    const ResourceAllocationCounts& mapCounts)
{
  RIVE_PROF_SCOPE_L(1)

#define HANDLE_MAP_FAILURE(...)                                                \
  do                                                                           \
  {                                                                            \
    if (!(__VA_ARGS__))                                                        \
    {                                                                          \
      return false;                                                            \
    }                                                                          \
  } while (false)

  if (mapCounts.flushUniformBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_flushUniformData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapFlushUniformBuffer,
        mapCounts.flushUniformBufferCount));
  }
  assert(m_flushUniformData.hasRoomFor(mapCounts.flushUniformBufferCount));

  if (mapCounts.pathBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_pathData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapPathBuffer,
        mapCounts.pathBufferCount));
  }
  assert(m_pathData.hasRoomFor(mapCounts.pathBufferCount));

  if (mapCounts.contourBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_contourData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapContourBuffer,
        mapCounts.contourBufferCount));
  }
  assert(m_contourData.hasRoomFor(mapCounts.contourBufferCount));

  if (mapCounts.virtualPatchBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_virtualPatchData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapVirtualPatchBuffer,
        mapCounts.virtualPatchBufferCount));
  }
  assert(m_virtualPatchData.hasRoomFor(mapCounts.virtualPatchBufferCount));

  if (mapCounts.gradSpanBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_gradSpanData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapGradSpanBuffer,
        mapCounts.gradSpanBufferCount));
  }
  assert(m_gradSpanData.hasRoomFor(mapCounts.gradSpanBufferCount));

  if (mapCounts.tessSpanBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_tessSpanData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapTessSpokeSpanBuffer,
        mapCounts.tessSpanBufferCount));
  }
  assert(m_tessSpanData.hasRoomFor(mapCounts.tessSpanBufferCount));

  if (mapCounts.triangleVertexBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_triangleVertexData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapTriangleVertexBuffer,
        mapCounts.triangleVertexBufferCount));
  }
  assert(m_triangleVertexData.hasRoomFor(mapCounts.triangleVertexBufferCount));

  if (mapCounts.imageRectInstanceBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_imageRectInstanceData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapImageRectInstanceBuffer,
        mapCounts.imageRectInstanceBufferCount));
  }
  assert(m_imageRectInstanceData.hasRoomFor(
      mapCounts.imageRectInstanceBufferCount));

  if (mapCounts.imageMeshInstanceBufferCount > 0)
  {
    HANDLE_MAP_FAILURE(m_imageMeshInstanceData.mapElements(
        m_impl.get(),
        &RenderContextImpl::mapImageMeshInstanceBuffer,
        mapCounts.imageMeshInstanceBufferCount));
  }
  assert(m_imageMeshInstanceData.hasRoomFor(
      mapCounts.imageMeshInstanceBufferCount));

#undef HANDLE_MAP_FAILURE
  return true;
}

void RenderContext::unmapResourceBuffers(
    const ResourceAllocationCounts& mapCounts)
{
  RIVE_PROF_SCOPE_L(1)
  if (m_flushUniformData)
  {
    m_flushUniformData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapFlushUniformBuffer,
        mapCounts.flushUniformBufferCount);
  }
  if (m_pathData)
  {
    m_pathData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapPathBuffer,
        mapCounts.pathBufferCount);
  }
  if (m_contourData)
  {
    m_contourData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapContourBuffer,
        mapCounts.contourBufferCount);
  }
  if (m_virtualPatchData)
  {
    m_virtualPatchData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapVirtualPatchBuffer,
        mapCounts.virtualPatchBufferCount);
  }
  if (m_gradSpanData)
  {
    m_gradSpanData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapGradSpanBuffer,
        mapCounts.gradSpanBufferCount);
  }
  if (m_tessSpanData)
  {
    m_tessSpanData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapTessSpokeSpanBuffer,
        mapCounts.tessSpanBufferCount);
  }
  if (m_triangleVertexData)
  {
    m_triangleVertexData.zero_unwritten();
    m_triangleVertexData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapTriangleVertexBuffer,
        mapCounts.triangleVertexBufferCount);
  }
  if (m_imageRectInstanceData)
  {
    m_imageRectInstanceData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapImageRectInstanceBuffer,
        mapCounts.imageRectInstanceBufferCount);
  }
  if (m_imageMeshInstanceData)
  {
    m_imageMeshInstanceData.unmapElements(
        m_impl.get(),
        &RenderContextImpl::unmapImageMeshInstanceBuffer,
        mapCounts.imageMeshInstanceBufferCount);
  }
}

#if RIVE_USE_COVERAGE_BUFFER
uint32_t RenderContext::incrementCoverageBufferPrefix(
    bool* needsCoverageBufferClear)
{
  RIVE_PROF_SCOPE_L(1)
  assert(m_didBeginFrame);
  do
  {
    if (m_coverageBufferPrefix == 0)
    {
      // When the prefix wraps around to 0, we need to clear the coverage
      // buffer because our shaders require coverageBufferPrefix to be
      // monotonically increasing.
      *needsCoverageBufferClear = true;
    }
    m_coverageBufferPrefix += CLOCKWISE_COVERAGE_PREFIX_ONE_VALUE;
  } while (m_coverageBufferPrefix == 0);

  return m_coverageBufferPrefix;
}
#endif

uint32_t RenderContext::LogicalFlush::allocateMidpointFanTessSpokes(
    uint32_t count)
{
  uint32_t location = m_midpointFanTessSpokeIdx;
  m_midpointFanTessSpokeIdx += count;
  assert(m_midpointFanTessSpokeIdx <= m_midpointFanTessEndLocation);
  return location;
}

uint32_t RenderContext::LogicalFlush::allocateOuterCubicTessSpokes(
    uint32_t count)
{
  uint32_t location = m_outerCubicTessSpokeIdx;
  m_outerCubicTessSpokeIdx += count;
  assert(m_outerCubicTessSpokeIdx <= m_outerCubicTessEndLocation);
  return location;
}

uint32_t RenderContext::LogicalFlush::pushPath(const PathDraw* draw)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  ++m_currentPathID;
  assert(0 < m_currentPathID && m_currentPathID <= m_ctx->m_maxPathID);

  m_ctx->m_pathData.emplace_back(
      *draw,
      draw->contourPathParams(),
      m_ctx->platformFeatures(),
      m_gradTextureLayout,
      m_flushDesc.renderTarget);

  assert(
      m_flushDesc.firstPath + m_currentPathID + 1 ==
      m_ctx->m_pathData.elementsWritten());

  return m_currentPathID;
}

RenderContext::TessellationWriter::TessellationWriter(
    LogicalFlush* flush,
    uint32_t pathID,
    const gpu::ContourPathParams& pathParams,
    uint8_t inkbleedComplement,
    gpu::ContourDirections contourDirections,
    uint32_t forwardTessSpokeCount,
    uint32_t forwardTessLocation,
    uint32_t mirroredTessSpokeCount,
    uint32_t mirroredTessLocation,
    uint32_t nonEmptyContourCount,
    bool isOuterCubic,
    bool isDepthStencil)
    : m_flush(flush)
    , m_tessSpanData(m_flush->m_ctx->m_tessSpanData)
    , m_tessellationTarget(m_flush->platformFeatures().tessellationTarget)
    , m_pathID(pathID)
    , m_pathParams(pathParams)
    , m_inkbleedComplement(inkbleedComplement)
    , m_contourDirections(contourDirections)
    , m_isDepthStencil(isDepthStencil)
    , m_pathTessLocation(forwardTessLocation)
    , m_pathMirroredTessLocation(mirroredTessLocation)
{
  RIVE_PROF_SCOPE_L(2)

  assert(m_flush->m_hasDoneLayout);
  assert(m_flush->m_ctx->m_pathData.elementsWritten() > 0);
  assert(
      forwardTessSpokeCount == 0 || mirroredTessSpokeCount == 0 ||
      forwardTessSpokeCount == mirroredTessSpokeCount);
  assert(
      !gpu::ContourDirectionsAreDoubleSided(m_contourDirections) ||
      forwardTessSpokeCount == mirroredTessSpokeCount);
  assert(m_pathTessLocation >= 0);
  assert(m_pathMirroredTessLocation <= kMaxTessellationSpokeCount);

  // Reserve the contourIDs all up front. This lets us assign them in any order.
  uint32_t& nextContourID = isOuterCubic ? m_flush->m_nextOuterCubicContourID
                                         : m_flush->m_nextMidpointFanContourID;
  assert(nextContourID != 0);
  if (m_contourDirections == gpu::ContourDirections::reverse)
  {
    // Mirrored contours are written backwards to the tessellation texture.
    // Assign their IDs in reverse order, which preserves the invariant that
    // depthStencil IDs increase with tessellation spoke address.
    m_nextContourID = nextContourID + nonEmptyContourCount - 1;
    m_contourIDStep = ~0u; // -1 mod 2^32.
    RIVE_DEBUG_CODE(m_endContourID = nextContourID - 1;)
  }
  else
  {
    // Assign in ascending order.
    // NOTE: This includes double-sided paths. They never occur in depthStencil
    // mode, so order doesn't matter.
    m_nextContourID = nextContourID;
    m_contourIDStep = 1u;
    RIVE_DEBUG_CODE(m_endContourID = nextContourID + nonEmptyContourCount;)
  }
  nextContourID += nonEmptyContourCount;

  RIVE_DEBUG_CODE(m_expectedPathTessEndLocation = m_pathTessLocation +
                                                  forwardTessSpokeCount;)
  assert(m_expectedPathTessEndLocation <= kMaxTessellationSpokeCount);

  RIVE_DEBUG_CODE(
      m_expectedPathMirroredTessEndLocation = m_pathMirroredTessLocation -
                                              mirroredTessSpokeCount;)
  assert(m_expectedPathMirroredTessEndLocation >= 0);
}

RenderContext::TessellationWriter::~TessellationWriter()
{
  assert(m_nextContourID == m_endContourID);
  assert(m_contourTessSpokesRemaining == 0);
  assert(m_pathTessLocation == m_expectedPathTessEndLocation);
  assert(m_pathMirroredTessLocation == m_expectedPathMirroredTessEndLocation);
}

uint32_t RenderContext::LogicalFlush::pushContour(
    uint32_t contourID,
    uint32_t pathID,
    const gpu::ContourPathParams& pathParams,
    uint8_t inkbleedComplement,
    Vec2D midpoint,
    bool isStroke,
    bool closed,
    uint32_t spokeIndex0)
{
  RIVE_PROF_SCOPE_L(2)
  assert(pathID != 0);
  assert(isStroke || closed);
  assert(0 < contourID && contourID <= gpu::kMaxContourID);
  // Real contours never take padding IDs.
  assert(contourID < m_resourceCounts.contourCount());
  assert(contourID != m_resourceCounts.midpointFanContourCount + 1);

  m_ctx->m_contourData.emplace_at(
      m_flushDesc.firstContour + contourID - 1,
      midpoint,
      pathID,
      closed,
      isStroke,
      inkbleedComplement,
      spokeIndex0,
      pathParams);
  return contourID;
}

uint32_t RenderContext::TessellationWriter::pushContour(
    Vec2D midpoint,
    bool isStroke,
    bool closed,
    uint32_t paddingSpokeCount,
    uint32_t totalTessSpokeCount)
{
  RIVE_PROF_SCOPE_L(2)

  // The previous contour should have pushed exactly the spokes it said it
  // would.
  assert(m_contourTessSpokesRemaining == 0);

  // The first curve of the contour will be pre-padded with 'paddingSpokeCount'
  // tessellation spokes, colocated at T=0. The caller must use this argument
  // align the end of the contour on a boundary of the patch size. (See
  // math::padding_to_align_up().)
  m_nextCubicPaddingSpokeCount = paddingSpokeCount;

  // Empty contours should get discarded before reaching here.
  assert(totalTessSpokeCount != 0);
  assert(m_nextContourID != m_endContourID);
  uint32_t contourID = m_nextContourID;
  m_nextContourID += m_contourIDStep;
  m_wroteFirstCubicInContour = false;
  m_contourTessSpokesRemaining = totalTessSpokeCount;

  // A closed contour wraps back around to its record's spokeIndex0. Usually
  // that's its logical first spoke, but mirrored depthStencil contours wrap to
  // the first in memory (which is the logical last).
  uint32_t spokeIndex0 = m_isDepthStencil && m_contourDirections ==
                                                 gpu::ContourDirections::reverse
                             ? m_pathMirroredTessLocation - totalTessSpokeCount
                             : nextSpokeIndex();
  return m_flush->pushContour(
      contourID,
      m_pathID,
      m_pathParams,
      m_inkbleedComplement,
      midpoint,
      isStroke,
      closed,
      spokeIndex0);
}

void RenderContext::TessellationWriter::pushCubic(
    const Vec2D pts[4],
    gpu::ContourDirections contourDirections,
    Vec2D joinTangent,
    uint32_t parametricSegmentCount,
    uint32_t polarSegmentCount,
    uint32_t joinSegmentCount,
    uint32_t contourIDWithFlags)
{
  RIVE_PROF_SCOPE_L(3)
  assert(
      0 <= parametricSegmentCount &&
      parametricSegmentCount <= kMaxParametricSegments);
  assert(0 <= polarSegmentCount && polarSegmentCount <= kMaxPolarSegments);
  assert(joinSegmentCount > 0);
  // contourID can't be zero.
  assert((contourIDWithFlags & CONTOUR_ID_MASK) != 0);
  // contourID can't be out of range in the contour buffer. (Contour buffer
  // indices are 1-based.)
  assert(
      (contourIDWithFlags & CONTOUR_ID_MASK) <= m_flush->desc().contourCount);

  // Polar and parametric segments share the same beginning and ending spokes,
  // so the merged *spoke* count in the curve section is equal to the sum of
  // polar and parametric *segment* counts.
  uint32_t mergedSpokeCount = parametricSegmentCount + polarSegmentCount;
  // -1 because the curve and join share an ending/beginning spoke.
  mergedSpokeCount += joinSegmentCount - 1;
  // Every span has at least 2 spokes (T=0 and T=1). The tessellator never puts
  // a contour's FIRST and LAST boundary flags on the same spoke.
  assert(mergedSpokeCount >= 2);

  // Only the first curve of a contour gets padding spokes.
  uint32_t paddedSpokeCount = m_nextCubicPaddingSpokeCount + mergedSpokeCount;
  m_nextCubicPaddingSpokeCount = 0;

  assert(m_contourTessSpokesRemaining >= paddedSpokeCount);
  m_contourTessSpokesRemaining -= paddedSpokeCount;

  // Mark the spans holding a contour's first and last spokes. (The tessellator
  // narrows these flags to the single boundary spokes.)
  if (!m_wroteFirstCubicInContour)
  {
    contourIDWithFlags |= TESS_FLAG_FIRST_IN_MEMORY;
    m_wroteFirstCubicInContour = true;
  }
  if (m_contourTessSpokesRemaining == 0)
  {
    contourIDWithFlags |= TESS_FLAG_LAST_IN_MEMORY;
  }

  switch (contourDirections)
  {
    case gpu::ContourDirections::forward:
      pushTessellationSpans(
          pts,
          joinTangent,
          paddedSpokeCount,
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      break;
    case gpu::ContourDirections::reverse:
      pushMirroredTessellationSpans(
          pts,
          joinTangent,
          paddedSpokeCount,
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      break;
    case gpu::ContourDirections::reverseThenForward:
    case gpu::ContourDirections::forwardThenReverse:
      // m_pathTessLocation and m_pathMirroredTessLocation are already
      // configured, so at ths point we don't need to handle
      // reverseThenForward or forwardThenReverse differently.
      pushDoubleSidedTessellationSpans(
          pts,
          joinTangent,
          paddedSpokeCount,
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      break;
  }
}

void RenderContext::TessellationWriter::pushRetrofitCubicTriStrip(
    const Vec2D pts[],
    size_t numPts,
    gpu::ContourDirections contourDirections,
    uint32_t contourIDWithFlags)
{
  // gpu::TessSpokeSpan has 5 points into which we can retrofit strip
  // vertices (pts[4] and joinTangent), giving us a maximum of 3 triangles we
  // can shoehorn into a single patch. Due to the topology of an outer cubic
  // patch, and the structure of the tessellation shader, the strip ordering
  // has to be:
  //
  //   p0, p1, p3, p2, joinTangent
  //
  assert(3 <= numPts && numPts <= 5);
  Vec2D cubicTriangleStrip[4] =
      {pts[0], pts[1], pts[std::min<size_t>(3, numPts - 1)], pts[2]};
  pushCubic(
      cubicTriangleStrip,
      contourDirections,
      pts[std::min<size_t>(4, numPts - 1)],
      gpu::OuterCubicPatchSegmentSpan,
      1,
      1,
      contourIDWithFlags | TESS_FLAG_RETROFIT_TRI_STRIP);
}

RIVE_ALWAYS_INLINE void RenderContext::TessellationWriter::
    pushTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags)
{
  RIVE_PROF_SCOPE_L(3)
  assert(totalSpokeCount > 0);

  if (m_tessellationTarget == gpu::TessellationTarget::buffer)
  {
    m_tessSpanData.set_back(
        pts,
        joinTangent,
        gpu::TessSpokePlacement::Buffer(
            m_pathTessLocation,
            gpu::TessSpokePlacement::NoSpokes,
            totalSpokeCount),
        parametricSegmentCount,
        polarSegmentCount,
        joinSegmentCount,
        contourIDWithFlags);
  }
  else
  {
    uint32_t y = m_pathTessLocation / kTessTextureWidth;
    int32_t x0 = m_pathTessLocation % kTessTextureWidth;
    int32_t x1 = x0 + totalSpokeCount;
    for (;;)
    {
      m_tessSpanData.set_back(
          pts,
          joinTangent,
          gpu::TessSpokePlacement::Texture(static_cast<float>(y), x0, x1),
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      if (x1 > static_cast<int32_t>(kTessTextureWidth))
      {
        // The span was too long to fit on the current line. Wrap and draw
        // it again, this time behind the left edge of the texture so we
        // capture what got clipped off last time.
        ++y;
        x0 -= kTessTextureWidth;
        x1 -= kTessTextureWidth;
        continue;
      }
      break;
    }
    assert(y == (m_pathTessLocation + totalSpokeCount - 1) / kTessTextureWidth);
  }

  m_pathTessLocation += totalSpokeCount;
  assert(m_pathTessLocation <= m_expectedPathTessEndLocation);
}

RIVE_ALWAYS_INLINE void RenderContext::TessellationWriter::
    pushMirroredTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags)
{
  assert(totalSpokeCount > 0);

  if (m_tessellationTarget == gpu::TessellationTarget::buffer)
  {
    // In a buffer, the reflection is what marks spokes as mirrored, so a
    // mirrored-only span has no forward side.
    m_tessSpanData.set_back(
        pts,
        joinTangent,
        gpu::TessSpokePlacement::Buffer(
            gpu::TessSpokePlacement::NoSpokes,
            m_pathMirroredTessLocation - totalSpokeCount,
            totalSpokeCount),
        parametricSegmentCount,
        polarSegmentCount,
        joinSegmentCount,
        contourIDWithFlags);
  }
  else
  {
    uint32_t reflectionY = (m_pathMirroredTessLocation - 1) / kTessTextureWidth;
    int32_t reflectionX0 = (m_pathMirroredTessLocation - 1) %
                               kTessTextureWidth +
                           1;
    int32_t reflectionX1 = reflectionX0 - totalSpokeCount;

    for (;;)
    {
      m_tessSpanData.set_back(
          pts,
          joinTangent,
          gpu::TessSpokePlacement::Texture(
              static_cast<float>(reflectionY),
              reflectionX0,
              reflectionX1),
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      if (reflectionX1 < 0)
      {
        --reflectionY;
        reflectionX0 += kTessTextureWidth;
        reflectionX1 += kTessTextureWidth;
        continue;
      }
      break;
    }
  }

  m_pathMirroredTessLocation -= totalSpokeCount;
  assert(m_pathMirroredTessLocation >= m_expectedPathMirroredTessEndLocation);
}

RIVE_ALWAYS_INLINE void RenderContext::TessellationWriter::
    pushDoubleSidedTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags)
{
  assert(totalSpokeCount > 0);

  if (m_tessellationTarget == gpu::TessellationTarget::buffer)
  {
    m_tessSpanData.set_back(
        pts,
        joinTangent,
        gpu::TessSpokePlacement::Buffer(
            m_pathTessLocation,
            m_pathMirroredTessLocation - totalSpokeCount,
            totalSpokeCount),
        parametricSegmentCount,
        polarSegmentCount,
        joinSegmentCount,
        contourIDWithFlags);
  }
  else
  {
    int32_t y = m_pathTessLocation / kTessTextureWidth;
    int32_t x0 = m_pathTessLocation % kTessTextureWidth;
    int32_t x1 = x0 + totalSpokeCount;

    uint32_t reflectionY = (m_pathMirroredTessLocation - 1) / kTessTextureWidth;
    int32_t reflectionX0 = (m_pathMirroredTessLocation - 1) %
                               kTessTextureWidth +
                           1;
    int32_t reflectionX1 = reflectionX0 - totalSpokeCount;

    for (;;)
    {
      m_tessSpanData.set_back(
          pts,
          joinTangent,
          gpu::TessSpokePlacement::Texture(
              static_cast<float>(y),
              x0,
              x1,
              static_cast<float>(reflectionY),
              reflectionX0,
              reflectionX1),
          parametricSegmentCount,
          polarSegmentCount,
          joinSegmentCount,
          contourIDWithFlags);
      if (x1 > static_cast<int32_t>(kTessTextureWidth) || reflectionX1 < 0)
      {
        // Either the span or its reflection was too long to fit on the
        // current line. Wrap and draw both of them again, this time beyond
        // the opposite edge of the texture so we capture what got clipped
        // off last time.
        ++y;
        x0 -= kTessTextureWidth;
        x1 -= kTessTextureWidth;

        --reflectionY;
        reflectionX0 += kTessTextureWidth;
        reflectionX1 += kTessTextureWidth;
        continue;
      }
      break;
    }
  }

  m_pathTessLocation += totalSpokeCount;
  assert(m_pathTessLocation <= m_expectedPathTessEndLocation);

  m_pathMirroredTessLocation -= totalSpokeCount;
  assert(m_pathMirroredTessLocation >= m_expectedPathMirroredTessEndLocation);
}

void RenderContext::LogicalFlush::pushPaddingSpokes(
    uint32_t count,
    uint32_t tessLocation,
    uint32_t contourIDWithFlags)
{
  RIVE_PROF_SCOPE_L(3)
  assert(m_hasDoneLayout);
  assert(count > 0);

  constexpr static Vec2D kEmptyCubic[4]{};
  TessellationWriter(
      this,
      /*pathID=*/0,
      /*pathParams=*/{},
      /*inkbleedComplement=*/0,
      gpu::ContourDirections::forward,
      count,
      tessLocation)
      .pushTessellationSpans(
          kEmptyCubic,
          {0, 0},
          count,
          /*parametricSegmentCount=*/count,
          /*polarSegmentCount=*/1,
          /*joinSegmentCount=*/0,
          contourIDWithFlags);
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushMidpointFanDraw(
    const PathDraw* draw,
    gpu::DrawType drawType,
    gpu::DrawContents drawContents,
    uint32_t tessSpokeCount,
    uint32_t tessLocation,
    gpu::ShaderMiscFlags shaderMiscFlags)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  uint32_t baseInstance = math::lossless_numeric_cast<uint32_t>(
      tessLocation / kMidpointFanPatchSegmentSpan);
  // flush() is responsible for alignment.
  assert(baseInstance * kMidpointFanPatchSegmentSpan == tessLocation);

  uint32_t instanceCount = tessSpokeCount / kMidpointFanPatchSegmentSpan;
  // flush() is responsible for alignment.
  assert(instanceCount * kMidpointFanPatchSegmentSpan == tessSpokeCount);

  return pushPathDraw(
      draw,
      drawType,
      drawContents,
      shaderMiscFlags,
      instanceCount,
      baseInstance);
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushOuterCubicsDraw(
    const PathDraw* draw,
    gpu::DrawType drawType,
    gpu::DrawContents drawContents,
    uint32_t tessSpokeCount,
    uint32_t tessLocation,
    gpu::ShaderMiscFlags shaderMiscFlags)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  uint32_t baseInstance = math::lossless_numeric_cast<uint32_t>(
      tessLocation / OuterCubicPatchSegmentSpanPlusBowtie);
  // flush() is responsible for alignment.
  assert(baseInstance * OuterCubicPatchSegmentSpanPlusBowtie == tessLocation);

  uint32_t instanceCount = tessSpokeCount /
                           OuterCubicPatchSegmentSpanPlusBowtie;
  // flush() is responsible for alignment.
  assert(
      instanceCount * OuterCubicPatchSegmentSpanPlusBowtie == tessSpokeCount);

  return pushPathDraw(
      draw,
      drawType,
      drawContents,
      shaderMiscFlags,
      instanceCount,
      baseInstance);
}

gpu::DrawBatch* RenderContext::LogicalFlush::pushInteriorTriangulationDraw(
    const PathDraw* draw,
    gpu::DrawContents drawContents,
    uint32_t pathID,
    gpu::WindingFaces windingFaces,
    gpu::ShaderMiscFlags shaderMiscFlags
        RIVE_DEBUG_CODE(, size_t* vertexCounter))
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);
  assert(pathID != 0);

  uint32_t baseVertex = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_triangleVertexData.elementsWritten());
  size_t actualVertexCount = draw->triangulator()->polysToTriangles(
      pathID,
      draw->pathFillRule(),
      draw->triangulatorReverseTriangles(),
      draw->triangulatorNegateWinding(),
      windingFaces,
      &m_ctx->m_triangleVertexData);
  assert(
      baseVertex + actualVertexCount ==
      m_ctx->m_triangleVertexData.elementsWritten());
  RIVE_DEBUG_CODE(*vertexCounter += actualVertexCount;)
  if (actualVertexCount > 0)
  {
    return &pushPathDraw(
        draw,
        DrawType::interiorTriangulation,
        drawContents,
        shaderMiscFlags,
        math::lossless_numeric_cast<uint32_t>(actualVertexCount),
        baseVertex);
  }
  return nullptr;
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushFeatherAtlasBlit(
    PathDraw* draw,
    gpu::DrawContents drawContents,
    uint32_t pathID)
{
  RIVE_PROF_SCOPE_L(2)
  auto baseVertex = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_triangleVertexData.elementsWritten());
  auto [l, t, r, b] = AABB(draw->pixelBounds());
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, b}, 1, pathID);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, t}, 1, pathID);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, b}, 1, pathID);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, b}, 1, pathID);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, t}, 1, pathID);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, t}, 1, pathID);
  return pushPathDraw(
      draw,
      DrawType::featherAtlasBlit,
      drawContents,
      m_baselineShaderMiscFlags,
      6,
      baseVertex);
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushImageRectDraw(
    ImageRectDraw* draw,
    gpu::DrawContents drawContents,
    uint32_t zIndex)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  // If we support image paints for paths, the client should use pushPath()
  // with an image paint instead of calling this method.
  assert(!m_ctx->frameSupportsImagePaintForPaths());

  const uint32_t imageRectBaseInstance = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_imageRectInstanceData.elementsWritten());

  uint32_t gradientType = 0;
  Mat2D gradientMatrix;
  int32_t gradientX = 0;
  uint32_t gradientY = 0;
  if (draw->gradient() != nullptr)
  {
    // a gradientType of 0 is used to signify "no gradient" so these had
    // better not be 0
    static_assert(int(PaintType::linearGradient) != 0);
    static_assert(int(PaintType::radialGradient) != 0);
    gradientType = uint32_t(draw->gradient()->paintType());
    getGradientMatrixAndCoord(
        draw->gradient(),
        draw->rampLocation(),
        m_gradTextureLayout,
        draw->inverseGradientTransform(),
        draw->gradientMatrix(),
        m_flushDesc.renderTarget,
        m_ctx->platformFeatures(),
        gradientMatrix,
        gradientX,
        gradientY);
  }

  m_ctx->m_imageRectInstanceData.emplace_back(
      draw->viewMatrix(),
      draw->modulatedColor(),
      draw->clipRectInverseMatrix(),
      draw->clipID(),
      draw->blendMode(),
      zIndex,
      draw->imageMatrix(),
      gradientMatrix,
      gradientType,
      gradientX,
      gradientY,
      draw->additiveness());

  DrawBatch& batch = pushDraw(
      draw,
      DrawType::imageRect,
      drawContents,
      m_baselineShaderMiscFlags,
      PaintType::solidColor,
      1,
      imageRectBaseInstance);
  return batch;
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushImageMeshDraw(
    ImageMeshDraw* draw,
    gpu::DrawContents drawContents,
    uint32_t zIndex)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  const uint32_t imageMeshBaseInstance = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_imageMeshInstanceData.elementsWritten());
  m_ctx->m_imageMeshInstanceData.emplace_back(
      draw->imageMatrix(),
      draw->modulatedColor(),
      draw->clipRectInverseMatrix(),
      draw->clipID(),
      draw->blendMode(),
      zIndex,
      draw->additiveness(),
      draw->uvTranslate(),
      draw->uvScale());

  DrawBatch& batch = pushDraw(
      draw,
      DrawType::imageMesh,
      drawContents,
      m_baselineShaderMiscFlags,
      PaintType::solidColor,
      1, // one instance (the mesh)
      imageMeshBaseInstance);
  batch.indexCountPerInstance = draw->indexCount();
  batch.vertexBuffer = draw->vertexBuffer();
  batch.uvBuffer = draw->uvBuffer();
  batch.indexBuffer = draw->indexBuffer();
  return batch;
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushImageMeshInstancedDraw(
    ImageMeshInstancedDraw* draw,
    gpu::DrawContents drawContents,
    uint32_t zIndex)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  assert(!draw->instancesHaveBeenEditedSinceCreation());

  Span<const ImageMeshInstanceData> instances = draw->instances()
                                                    .instanceData();
  assert(!instances.empty());

  const uint32_t imageMeshBaseInstance = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_imageMeshInstanceData.elementsWritten());

  const Mat2D& ctm = draw->imageMatrix();
  const ColorInt modulatedColor = draw->modulatedColor();
  const float modulatedOpacity = draw->modulatedOpacity();
  for (const ImageMeshInstanceData& instance : instances)
  {
    m_ctx->m_imageMeshInstanceData.emplace_back(
        ctm * instance.transform,
        colorModulate(
            0xFFFFFFFF,
            modulatedColor,
            instance.opacity * modulatedOpacity),
        draw->clipRectInverseMatrix(),
        draw->clipID(),
        BlendMode::srcOver,
        zIndex,
        math::clamp(instance.additiveness, 0.0f, 1.0f),
        instance.uvTranslate,
        instance.uvScale);
  }

  DrawBatch& batch = pushDraw(
      draw,
      DrawType::imageMesh,
      drawContents,
      m_baselineShaderMiscFlags,
      PaintType::solidColor,
      math::lossless_numeric_cast<uint32_t>(instances.size()),
      imageMeshBaseInstance);
  batch.indexCountPerInstance = draw->indexCount();
  batch.vertexBuffer = draw->vertexBuffer();
  batch.uvBuffer = draw->uvBuffer();
  batch.indexBuffer = draw->indexBuffer();
  return batch;
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushClipResetDraw(
    ClipReset* draw,
    gpu::DrawContents drawContents,
    uint32_t zIndex)
{
  RIVE_PROF_SCOPE_L(2)
  assert(m_hasDoneLayout);

  uint32_t baseVertex = math::lossless_numeric_cast<uint32_t>(
      m_ctx->m_triangleVertexData.elementsWritten());
  auto [l, t, r, b] = AABB(getClipInfo(draw->previousClipID()).contentBounds);
  assert(AABB(l, t, r, b).round() == draw->pixelBounds());
  assert(draw->resourceCounts().maxTriangleVertexCount == 6);
  assert(m_ctx->m_triangleVertexData.hasRoomFor(6));
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, b}, 0, zIndex);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, t}, 0, zIndex);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, b}, 0, zIndex);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, b}, 0, zIndex);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{l, t}, 0, zIndex);
  m_ctx->m_triangleVertexData.emplace_back(Vec2D{r, t}, 0, zIndex);
  return pushDraw(
      draw,
      DrawType::clipReset,
      drawContents,
      gpu::ShaderMiscFlags::none,
      PaintType::clipUpdate,
      6,
      baseVertex);
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushPathDraw(
    const PathDraw* draw,
    DrawType drawType,
    gpu::DrawContents drawContents,
    gpu::ShaderMiscFlags shaderMiscFlags,
    uint32_t vertexCount,
    uint32_t baseVertex)
{
  RIVE_PROF_SCOPE_L(3)
  assert(m_hasDoneLayout);

  // Clockwise fills get their own shaders in rasterOrdering mode.
  // TODO: eventually we will use draw_clockwise_path.frag for these
  // draws in rasterOrdering mode, instead of just making a variant of
  // draw_raster_order_path.frag.
  if (m_ctx->frameInterlockMode() == gpu::InterlockMode::rasterOrdering &&
      enums::is_flag_set(drawContents, gpu::DrawContents::clockwiseFill))
  {
    shaderMiscFlags |= gpu::ShaderMiscFlags::clockwiseFill;
  }

  DrawBatch& batch = pushDraw(
      draw,
      drawType,
      drawContents,
      shaderMiscFlags,
      draw->paintType(),
      vertexCount,
      baseVertex);

  auto pathShaderFeatures = gpu::ShaderFeatures::NONE;
  if (draw->featherRadius() != 0 &&
      drawType != gpu::DrawType::interiorTriangulation &&
      drawType != gpu::DrawType::featherAtlasBlit)
  {
    pathShaderFeatures |= ShaderFeatures::ENABLE_FEATHER;
  }
  if (enums::is_flag_set(drawContents, gpu::DrawContents::evenOddFill))
  {
    assert(!enums::is_flag_set(
        batch.shaderMiscFlags,
        gpu::ShaderMiscFlags::clockwiseFill));
    pathShaderFeatures |= ShaderFeatures::ENABLE_EVEN_ODD;
  }
  constexpr static gpu::DrawContents
      NESTED_CLIP_FLAGS = gpu::DrawContents::clipUpdate |
                          gpu::DrawContents::activeClip;
  if (enums::all_flags_set(drawContents, NESTED_CLIP_FLAGS))
  {
    pathShaderFeatures |= ShaderFeatures::ENABLE_NESTED_CLIPPING;
  }
  batch.shaderFeatures |= pathShaderFeatures & m_ctx->m_frameShaderFeaturesMask;
  assert(
      (batch.shaderFeatures &
       gpu::ShaderFeaturesMaskFor(drawType, m_ctx->frameInterlockMode())) ==
      batch.shaderFeatures);
  m_combinedShaderFeatures |= batch.shaderFeatures;
  return batch;
}

// drawTypes whose impls are equipped to handle a list of ElementRanges.
static bool drawTypeSupportsElementRangeList(gpu::DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return true;

    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::imageRect:
    case DrawType::imageMesh:
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      return false;
  }
  RIVE_UNREACHABLE();
}

static bool drawTypeIsBatchable(
    gpu::DrawType drawType,
    BarrierFlags pendingBarriers)
{
  // NOTE: Generally, two nonoverlapping draws with different barriers should be
  // able to merge together and combine barriers. This is why we only check the
  // pseudo barriers "drawBatchBreak" and "elementRangeBreak" here.
  switch (drawType)
  {
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      // Depth strokes and dynamic-state fills are equipped to handle an
      // entire list of ElementRanges.
      assert(drawTypeSupportsElementRangeList(drawType));
      return !enums::is_flag_set(
          pendingBarriers,
          gpu::BarrierFlags::drawBatchBreak);

    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::clipReset:
    case DrawType::imageMesh:
      // Most drawTypes only support one ElementRange per batch.
      assert(!drawTypeSupportsElementRangeList(drawType));
      return enums::no_flags_set(
          pendingBarriers,
          gpu::BarrierFlags::drawBatchBreak |
              gpu::BarrierFlags::elementRangeBreak);

    // Image rects can't be combined for now because they each have their
    // own unique uniforms.
    case DrawType::imageRect:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      assert(!drawTypeSupportsElementRangeList(drawType));
      return false;
  }
  RIVE_UNREACHABLE();
}

static bool canCombineShaderMiscFlags(
    const gpu::DrawBatch* batch,
    gpu::DrawContents drawContents,
    gpu::ShaderMiscFlags shaderMiscFlags)
{
  // If a path doesn't have ANY_PATH_FILL bits, it means it's a stroke.
  constexpr static auto ANY_PATH_FILL = gpu::DrawContents::clockwiseFill |
                                        gpu::DrawContents::evenOddFill |
                                        gpu::DrawContents::nonZeroFill;

  gpu::ShaderMiscFlags compareMask = ~gpu::ShaderMiscFlags::none;

  // Strokes draw identically in the clockwise and legacy shaders, so strokes
  // can be combined with paths of any fill type.
  if ((enums::no_flags_set(batch->drawContents, ANY_PATH_FILL) ||
       enums::no_flags_set(drawContents, ANY_PATH_FILL)))
  {
    compareMask &= ~gpu::ShaderMiscFlags::clockwiseFill;
  }

  return (batch->shaderMiscFlags & compareMask) ==
         (shaderMiscFlags & compareMask);
}

static bool canCombineDrawImages(
    const Texture* currentDrawTexture,
    const Texture* nextDrawTexture,
    const ImageSampler currentImageSamplerKey,
    const ImageSampler nextImageSamplerKey)
{
  if (currentDrawTexture == nullptr || nextDrawTexture == nullptr)
  {
    // We can always combine two draws if one or both do not use an image
    // paint.
    return true;
  }
  // Since the image paint's texture must be bound to a specific slot, we
  // can't combine draws that use different textures.
  return (currentDrawTexture == nextDrawTexture) &&
         (currentImageSamplerKey == nextImageSamplerKey);
}

// Image meshes keep everything that varies per draw in their instance data, so
// adjacent draws of the same mesh splice into one instanced draw. They still
// need the same geometry and the same pipeline.
static bool canCombineImageMeshes(
    const gpu::DrawBatch* batch,
    const Draw* draw,
    gpu::DrawContents drawContents)
{
  const auto* meshDraw = static_cast<const ImageMeshDrawBase*>(draw);
  return batch->vertexBuffer == meshDraw->vertexBuffer() &&
         batch->uvBuffer == meshDraw->uvBuffer() &&
         batch->indexBuffer == meshDraw->indexBuffer() &&
         batch->indexCountPerInstance == meshDraw->indexCount() &&
         batch->firstBlendMode == draw->blendMode() &&
         batch->drawContents == drawContents;
}

constexpr uint32_t patchIndexCount(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::midpointFanPatches:
      return kMidpointFanPatchIndexCount;
    case DrawType::midpointFanCenterAAPatches:
      return kMidpointFanCenterAAPatchIndexCount;
    case DrawType::outerCurvePatches:
      return kOuterCurvePatchIndexCount;
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
      return DSMidpointFanFillPatchIndexCount;
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
      return DSOuterCubicFillPatchIndexCount;
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::imageRect:
    case DrawType::imageMesh:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      RIVE_UNREACHABLE();
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return DSStrokePatchIndexCount;
  }
  RIVE_UNREACHABLE();
}

constexpr uint32_t patchBaseIndex(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::midpointFanPatches:
      return kMidpointFanPatchBaseIndex;
    case DrawType::midpointFanCenterAAPatches:
      return kMidpointFanCenterAAPatchBaseIndex;
    case DrawType::outerCurvePatches:
      return kOuterCurvePatchBaseIndex;
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
      return DSMidpointFanFillBaseIndex;
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
      return DSOuterCubicFillBaseIndex;
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::imageRect:
    case DrawType::imageMesh:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      RIVE_UNREACHABLE();
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return DSStrokePatchBaseIndex;
  }
  RIVE_UNREACHABLE();
}

constexpr bool drawTypeIsDepthStencilIndexPattern(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return true;
    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::imageRect:
    case DrawType::imageMesh:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      return false;
  }
  RIVE_UNREACHABLE();
}

// Rive-specific vertex flags that a DrawType should OR into gl_VertexID.
constexpr int32_t dsPatchVertexFlags(
    DrawType drawType,
    gpu::DrawContents drawContents,
    bool colorWriteEnabled)
{
  int32_t flags = 0;
  switch (drawType)
  {
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::depthStrokes:
      flags = 0;
      break;
    case DrawType::depthAAStrokes:
      // depthAAStrokes mixes AA strokes with hairlines. Only hairlines get
      // VERTEX_FLAG_HAIRLINE_STROKE.
      flags = enums::is_flag_set(drawContents, gpu::DrawContents::stroke)
                  ? 0
                  : VERTEX_FLAG_HAIRLINE_STROKE;
      break;
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
      flags = VERTEX_FLAG_OUTER_CUBIC_FILL;
      break;
    default:
      RIVE_UNREACHABLE();
  }
  if (!colorWriteEnabled)
    flags |= VERTEX_FLAG_DISABLE_COLOR_WRITE;
  return flags;
}

static void assignDrawIndices(DrawType drawType, gpu::DrawBatch* batch)
{
  switch (drawType)
  {
    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      batch->indexCountPerInstance = patchIndexCount(drawType);
      batch->baseIndex = patchBaseIndex(drawType);
      break;
    case DrawType::imageRect:
      batch->indexCountPerInstance = std::size(kImageRectIndices);
      batch->baseIndex = 0;
      break;
    case DrawType::imageMesh:
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      batch->indexCountPerInstance = 0;
      batch->baseIndex = 0;
      break;
  }
}

gpu::DrawBatch& RenderContext::LogicalFlush::pushDraw(
    const Draw* draw,
    DrawType drawType,
    gpu::DrawContents drawContents,
    gpu::ShaderMiscFlags shaderMiscFlags,
    gpu::PaintType paintType,
    uint32_t elementCount,
    uint32_t baseElement)
{
  RIVE_PROF_SCOPE_L(3)
  assert(m_hasDoneLayout);
  assert(elementCount > 0);

  shaderMiscFlags |= m_baselineShaderMiscFlags;

  if (m_ctx->frameInterlockMode() == gpu::InterlockMode::clockwise &&
      enums::is_flag_set(drawContents, gpu::DrawContents::clipUpdate))
  {
    // Clockwise mode gives clip updates a dedicated draw by setting
    // gpu::ShaderMiscFlags::clipUpdateOnly.
    shaderMiscFlags |= gpu::ShaderMiscFlags::clipUpdateOnly;
  }

  // In depthStencil mode, individual draws can use fixedFunctionColorOutput
  // even if the render pass as a whole does not.
  if (m_ctx->frameInterlockMode() == gpu::InterlockMode::depthStencil &&
      draw->blendMode() == BlendMode::srcOver)
  {
    shaderMiscFlags |= gpu::ShaderMiscFlags::fixedFunctionColorOutput;
  }

  // DrawBatch::baseElement on a depthStencil draw means baseVertex.
  uint32_t elementIdxShift = 0;
  if (drawTypeIsDepthStencilIndexPattern(drawType))
  {
    elementIdxShift = gpu::drawTypeIsDepthStencilStroke(drawType)
                          ? DSStrokePatchIdxShift
                          : dsPatchIdxShift(drawType);
    assert(
        (baseElement + elementCount) << elementIdxShift <=
        1u << VERTEX_FLAGS_SHIFT);
    const bool colorWriteEnabled = gpu::get_color_write_enable(
        drawType,
        m_ctx->frameInterlockMode(),
        shaderMiscFlags,
        m_flushDesc.fixedFunctionColorOutput,
        drawContents);
    baseElement = (baseElement << elementIdxShift) |
                  dsPatchVertexFlags(drawType, drawContents, colorWriteEnabled);
  }

  DrawBatch* batch = nullptr;
  if (drawTypeIsBatchable(drawType, m_pendingBarriers) && !m_drawList.empty())
  {
    DrawBatch* currentBatch = m_drawList.tail();
    if (currentBatch->drawType == drawType &&
        canCombineShaderMiscFlags(
            currentBatch,
            drawContents,
            shaderMiscFlags) &&
        canCombineDrawImages(
            currentBatch->imageTexture,
            draw->imageTexture(),
            currentBatch->imageSampler,
            draw->imageSampler()) &&
        (drawType != DrawType::imageMesh ||
         canCombineImageMeshes(currentBatch, draw, drawContents)) &&
        (!m_ctx->platformFeatures().supportsClipScissor ||
         currentBatch->scissorRect == draw->scissorRect()))
    {
      auto* elementRangeTail = currentBatch->elementRangeTail;
      assert(elementRangeTail->next == nullptr);

      if (!enums::is_flag_set(
              m_pendingBarriers,
              gpu::BarrierFlags::elementRangeBreak))
      {
        if (elementRangeTail->base +
                (elementRangeTail->count << elementIdxShift) ==
            baseElement)
        {
          // Splice immediately after elementRangeTail.
          batch = currentBatch;
          elementRangeTail->count += elementCount;
        }
        else if (
            baseElement + (elementCount << elementIdxShift) ==
            elementRangeTail->base)
        {
          // Splice immediately before elementRangeTail.
          batch = currentBatch;
          elementRangeTail->count += elementCount;
          elementRangeTail->base = baseElement;
        }
      }

      if (batch == nullptr && drawTypeSupportsElementRangeList(drawType))
      {
        // In depthStencil mode, multiple subpasses reference the same
        // tessellation data (e.g., a hairline subpass reuses its fill's
        // tessellation, and an opaque fill allocates during prepasses). So
        // depthStencil can't guarantee that mergeable batches will always have
        // contiguous tessellation patches like the other modes do.
        assert(m_ctx->frameInterlockMode() == gpu::InterlockMode::depthStencil);

        // Merge this draw in by growing the ElementRange list.
        batch = currentBatch;
        elementRangeTail->next = m_ctx->m_perFrameAllocator
                                     ->make<DrawBatch::ElementRange>(
                                         elementCount,
                                         baseElement,
                                         nullptr);
        batch->elementRangeTail = elementRangeTail->next;
      }
    }
  }

  if (batch == nullptr)
  {
    // We did not combine with the previous batch. Make a new one.
    batch = m_drawList.emplace_back(
        m_ctx->perFrameAllocator(),
        drawType,
        shaderMiscFlags,
        drawContents,
        elementCount,
        baseElement,
        draw->blendMode(),
        draw->imageSampler(),
        m_pendingBarriers);
    assignDrawIndices(drawType, batch);
  }
  else
  {
    // clockwise doesn't mix regular draws and clip updates.
    assert(
        m_ctx->frameInterlockMode() != gpu::InterlockMode::clockwise ||
        (batch->drawContents & gpu::DrawContents::clipUpdate) ==
            (drawContents & gpu::DrawContents::clipUpdate));

    // Feathered fills should never combine with fills, strokes, or
    // feathered strokes because they use a different DrawType.
    assert(
        (batch->drawContents & gpu::DrawContents::featheredFill) ==
        (drawContents & gpu::DrawContents::featheredFill));

    // depthStencil can't mix drawContents in a batch. (Except depthAAStrokes,
    // which can mix AA strokes with hairlines.)
    assert(
        m_ctx->frameInterlockMode() != gpu::InterlockMode::depthStencil ||
        batch->drawContents == drawContents ||
        (drawType == DrawType::depthAAStrokes &&
         ((batch->drawContents ^ drawContents) & ~gpu::DrawContents::stroke) ==
             gpu::DrawContents::none));

    // We combined with the previous batch. Update flags after asserts.
    batch->shaderMiscFlags |= shaderMiscFlags;
    batch->drawContents |= drawContents;
    batch->barriers |= m_pendingBarriers;
  }

  m_pendingBarriers = gpu::BarrierFlags::none;

  // If the batch was merged into a previous one, this ensures it was a valid
  // merge.
  assert(batch->drawType == drawType);
  assert(canCombineDrawImages(
      batch->imageTexture,
      draw->imageTexture(),
      batch->imageSampler,
      draw->imageSampler()));
  assert(m_pendingBarriers == BarrierFlags::none);

  auto shaderFeatures = ShaderFeatures::NONE;
  if (draw->clipID() != 0)
  {
    shaderFeatures |= ShaderFeatures::ENABLE_CLIPPING;
  }
  if (draw->hasClipRect() && paintType != PaintType::clipUpdate)
  {
    shaderFeatures |= ShaderFeatures::ENABLE_CLIP_RECT;
  }

  if (frameDescriptor().ditherMode == gpu::DitherMode::interleavedGradientNoise)
  {
    shaderFeatures |= ShaderFeatures::ENABLE_DITHER;
  }

  if (paintType != PaintType::clipUpdate &&
      !enums::is_flag_set(
          shaderMiscFlags,
          gpu::ShaderMiscFlags::borrowedCoveragePass))
  {
    assert(!enums::is_flag_set(
        shaderMiscFlags,
        gpu::ShaderMiscFlags::clipUpdateOnly));
    switch (draw->blendMode())
    {
      case BlendMode::hue:
      case BlendMode::saturation:
      case BlendMode::color:
      case BlendMode::luminosity:
        shaderFeatures |= ShaderFeatures::ENABLE_HSL_BLEND_MODES;
        [[fallthrough]];
      case BlendMode::screen:
      case BlendMode::overlay:
      case BlendMode::darken:
      case BlendMode::lighten:
      case BlendMode::colorDodge:
      case BlendMode::colorBurn:
      case BlendMode::hardLight:
      case BlendMode::softLight:
      case BlendMode::difference:
      case BlendMode::exclusion:
      case BlendMode::multiply:
        shaderFeatures |= ShaderFeatures::ENABLE_ADVANCED_BLEND;
        break;
      // Additive is folded into srcOver before it gets here, and
      // additiveness needs no shader feature of its own.
      case BlendMode::additive:
      case BlendMode::srcOver:
        break;
    }
  }

  if (paintType == PaintType::angularGradient)
  {
    shaderFeatures |= ShaderFeatures::ENABLE_ANGULAR_GRADIENT;
  }

  if (draw->imageTexture() != nullptr)
  {
    if (m_ctx->frameInterlockMode() != gpu::InterlockMode::atomics &&
        drawType != DrawType::imageRect && drawType != DrawType::imageMesh)
    {
      shaderFeatures |= ShaderFeatures::ENABLE_MODULATED_IMAGE;
    }

    if (batch->imageTexture == nullptr)
    {
      // We merged in with a batch that did not already have an image so
      // we need to ensure the sampler is correct.
      batch->imageSampler = draw->imageSampler();
    }

    if (batch->imageTexture == nullptr)
    {
      batch->imageTexture = draw->imageTexture();
    }
    assert(batch->imageTexture == draw->imageTexture());
  }

  batch->shaderFeatures |= shaderFeatures & m_ctx->m_frameShaderFeaturesMask;
  assert(
      (batch->shaderFeatures &
       gpu::ShaderFeaturesMaskFor(drawType, m_ctx->frameInterlockMode())) ==
      batch->shaderFeatures);

  assert(
      draw->imageTexture() == nullptr ||
      batch->imageSampler == draw->imageSampler());

  m_combinedShaderFeatures |= batch->shaderFeatures;
  return *batch;
}
} // namespace rive::gpu
