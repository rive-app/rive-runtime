/*
 * Copyright 2022 Rive
 */

#pragma once

#include "rive/block_allocated_stack.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/renderer/gpu.hpp"
#include "rive/renderer/rive_render_factory.hpp"
#include "rive/renderer/rive_renderer_state.hpp"
#ifdef RIVE_CANVAS
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#endif
#include "rive/renderer/render_target.hpp"
#include "rive/renderer/shader_compilation_mode.hpp"
#include "rive/renderer/sk_rectanizer_skyline.hpp"
#include "rive/renderer/trivial_block_allocator.hpp"
#include "rive/renderer/triangulation_controller.hpp"
#include "rive/shapes/paint/color.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <unordered_map>

class PushRetrofitTriStripsGMDraw;
class RenderContextTest;

namespace rive
{
class RawPath;
class RiveRenderPaint;
class RiveRenderPath;
} // namespace rive

namespace rive::gpu
{
class GradientLibrary;
class IntersectionBoard;
class ImageMeshDraw;
class ImageMeshInstancedDraw;
class ImageRectDraw;
class ClipReset;
class Draw;
class Gradient;
class RenderContextImpl;
class PathDraw;

// Various types of ordered dithering we can add to reduce banding
// https://en.wikipedia.org/wiki/Ordered_dithering
// https://blog.demofox.org/2022/01/01/interleaved-gradient-noise-a-different-kind-of-low-discrepancy-sequence/
enum class DitherMode
{
  none,
  interleavedGradientNoise,
};

// Used as a key for complex gradients.
class GradientContentKey
{
public:
  inline GradientContentKey(rcp<const Gradient> gradient);
  inline GradientContentKey(GradientContentKey&& other);
  bool operator==(const GradientContentKey&) const;
  const Gradient* gradient() const { return m_gradient.get(); }

private:
  rcp<const Gradient> m_gradient;
};

// Hashes all stops and all colors in a complex gradient.
class DeepHashGradient
{
public:
  size_t operator()(const GradientContentKey&) const;
};

// Even though Draw is block-allocated, we still need to call releaseRefs() on
// each individual instance before releasing the block. This smart pointer
// guarantees we always call releaseRefs() (implementation in pls_draw.hpp).
struct DrawReleaseRefs
{
  void operator()(Draw* draw);
};
using DrawUniquePtr = std::unique_ptr<Draw, DrawReleaseRefs>;
using PathDrawUniquePtr = std::unique_ptr<PathDraw, DrawReleaseRefs>;

// Top-level, API agnostic rendering context for RiveRenderer. This class
// manages all the GPU buffers, context state, and other resources required for
// Rive's pixel local storage path rendering algorithm.
class RenderContext : public RiveRenderFactory
{
public:
  constexpr static size_t kPerFlushAllocatorInitialBlockSize = 1024 *
                                                               1024; // 1 MiB.

  RenderContext(std::unique_ptr<RenderContextImpl>);
  ~RenderContext();

  RenderContextImpl* impl() { return m_impl.get(); }
  template <typename T> T* static_impl_cast()
  {
    return static_cast<T*>(m_impl.get());
  }

  const gpu::PlatformFeatures& platformFeatures() const;

  // Options for controlling how and where a frame is rendered.
  struct FrameDescriptor
  {
    uint32_t renderTargetWidth = 0;
    uint32_t renderTargetHeight = 0;
    LoadAction loadAction = LoadAction::clear;
    ColorInt clearColor = 0;
    // If nonzero, this forces depthStencil mode and specifies the number of
    // samples to use:
    //    0 => RenderContext chooses its preferred interlockMode
    //    1 => depthStencil without antialiasing (neither MSAA nor inkbleed)
    //   >1 => MSAA via depthStencil
    uint32_t msaaSampleCount = 0;
    // Forces depthStencil mode, with paths antialiased by inkbleed. Overrides
    // msaaSampleCount to 0 and forces clockwiseFillOverride.
    bool enableInkbleed = false;
    // Use atomic mode (preferred) or depthStencil instead of rasterOrdering.
    bool disableRasterOrdering = false;
    DitherMode ditherMode = DitherMode::interleavedGradientNoise;
    TriangulationThresholds triangulationThresholds;

    // If nonzero, frames are split up into virtual tiles of this size.
    //
    // As of now, each tile gets drawn in a separate render pass. The
    // purpose of these virtual tiles, for now, is to break the frame up
    // into smaller chunks so that Rive can be pre-empted by other rendering
    // processes. This is only supported on Vulkan/non-depthStencil.
    //
    // TODO: We could also explore a different type of virtual tiling that
    // reduces barriers in atomic mode, but that is not how this feature
    // works currently.
    uint32_t virtualTileWidth = 0;
    uint32_t virtualTileHeight = 0;

    // Testing flags.
    bool wireframe = false;
    bool fillsDisabled = false;
    bool strokesDisabled = false;
    // Override all paths' fill rules (winding or even/odd) with "clockwise".
    bool clockwiseFillOverride = false;
    // Alternate minimum inkbleed amount.
    // NOTE: All inkbleed is ignored unless enableInkbleed is selected.
    uint8_t inkbleedOverride = 0;
#ifdef WITH_RIVE_TOOLS
    // Synthesize compilation failures to make sure the device handles them
    // gracefully. (e.g., by falling back on an uber shader or at least not
    // crashing.) Valid compilations may fail in the real world if the
    // device is pressed for resources or in a bad state.
    gpu::SynthesizedFailureType
        synthesizedFailureType = gpu::SynthesizedFailureType::none;
    // Draws as if the render target were this many times smaller, stretched
    // over the real one. This magnifies everything sized in pixels, including
    // AA ramps. (Only vertex positions are magnified. Paints, clips, and
    // anything else that reads the fragment coordinate won't follow.)
    float testingOnly_magnification = 1;
#endif
  };

  // Returns the interlock mode that beginFrame() will select for the given
  // FrameDescriptor.
  gpu::InterlockMode selectInterlockMode(const RenderContext::FrameDescriptor&);

  // Called at the beginning of a frame and establishes where and how it will
  // be rendered.
  //
  // All rendering related calls must be made between beginFrame() and
  // flush().
  void beginFrame(const FrameDescriptor&);

  // Decides which filled paths get an interior triangulation, under the
  // budget in FrameDescriptor::triangulationThresholds. It is live-tuned
  // across frames.
  TriangulationController& triangulationController()
  {
    return m_triangulationController;
  }

  const FrameDescriptor& frameDescriptor() const
  {
    assert(m_didBeginFrame);
    return m_frameDescriptor;
  }

  // True if bounds is empty or outside [0, 0, renderTargetWidth,
  // renderTargetHeight].
  bool isOutsideCurrentFrame(const IAABB& pixelBounds);

  // True if the current frame supports draws with clipRects
  // (clipRectInverseMatrix != null). If false, all clipping must be done with
  // clipPaths.
  bool frameSupportsClipRects() const;

  // If the frame doesn't support image paints, the client must draw images
  // with pushImageRect(). If it DOES support image paints, the client CANNOT
  // use pushImageRect(); it should draw images as rectangular paths with an
  // image paint.
  bool frameSupportsImagePaintForPaths() const;

  const gpu::InterlockMode frameInterlockMode() const
  {
    return m_frameInterlockMode;
  }

  // Generates a unique clip ID that is guaranteed to not exist in the current
  // clip buffer, and assigns a contentBounds to it.
  // `tightenedBounds` is the contentBounds, clipped against the render
  // target area as well as any parent clips.
  //
  // Returns 0 if a unique ID could not be generated, at which point the
  // caller must issue a logical flush and try again.

  uint32_t generateClipID(
      IAABB contentBounds,
      uint32_t parentClipID,
      AABBu16 tightenedBounds);

  // Screen-space bounding box of the region inside the given clip.
  const IAABB& getClipContentBounds(uint32_t clipID) const
  {
    assert(m_didBeginFrame);
    assert(!m_logicalFlushes.empty());
    return m_logicalFlushes.back()->getClipInfo(clipID).contentBounds;
  }

  // Screen-space bounding box of the area that covers all of the reads of the
  // given clip, clipped to the area of its parent (if there is one) and the
  // screen edges.
  const AABBu16& getTightenedClipBounds(uint32_t clipID) const
  {
    assert(m_didBeginFrame);
    assert(!m_logicalFlushes.empty());
    return m_logicalFlushes.back()->getClipInfo(clipID).tightenedBounds;
  }

  // Get/set a "clip content ID" that uniquely identifies the current contents
  // of the clip buffer. This ID is reset to 0 on every logical flush.
  void setClipContentID(uint32_t clipID)
  {
    assert(m_didBeginFrame);
    m_clipContentID = clipID;
  }

  uint32_t getClipContentID() const
  {
    assert(m_didBeginFrame);
    return m_clipContentID;
  }

  // Bumped by every logical flush and flush. Clip IDs and make() allocations
  // from an older epoch are stale.
  uint32_t clipEpoch() const { return m_clipEpoch; }

  // Appends a list of high-level Draws to the current frame.
  // Returns false if the draws don't fit within the current resource
  // constraints, at which point the caller must issue a logical flush and try
  // again.
  [[nodiscard]] bool pushDraws(DrawUniquePtr draws[], size_t drawCount);

  // Records a "logical" flush, in that it builds up commands to break up the
  // render pass and re-render the resource textures, but it won't submit any
  // command buffers or rotate/synchronize the buffer rings.
  void logicalFlush();

  // GPU resources required to execute the GPU commands for a frame.
  struct FlushResources
  {
    RenderTarget* renderTarget = nullptr;

    // Command buffer that rendering commands will be added to.
    //  - VkCommandBuffer on Vulkan.
    //  - id<MTLCommandBuffer> on Metal.
    //  - WGPUCommandEncoder on WebGPU.
    //  - Unused otherwise.
    void* externalCommandBuffer = nullptr;

    // Resource lifetime counters. Resources used during the upcoming flush
    // will belong to 'currentFrameNumber'. Resources last used on or before
    // 'safeFrameNumber' are safe to be released or recycled.
    uint64_t currentFrameNumber = 0;
    uint64_t safeFrameNumber = 0;
  };

  // Submits all GPU commands that have been built up since beginFrame().
  void flush(const FlushResources&);

  // Called when the client will stop rendering. Releases all CPU and GPU
  // resources associated with this render context.
  void releaseResources();

  // Returns the context's TrivialBlockAllocator, which is automatically reset
  // at the end of every frame. (Memory in this allocator is preserved between
  // logical flushes.)
  TrivialBlockAllocator& perFrameAllocator()
  {
    assert(m_didBeginFrame);
    return *m_perFrameAllocator;
  }

  // Allocators for intermediate path processing buffers.
  TrivialArrayAllocator<uint8_t>& numChopsAllocator()
  {
    return m_numChopsAllocator;
  }
  TrivialArrayAllocator<Vec2D>& chopVerticesAllocator()
  {
    return m_chopVerticesAllocator;
  }
  TrivialArrayAllocator<std::array<Vec2D, 2>>& tangentPairsAllocator()
  {
    return m_tangentPairsAllocator;
  }
  TrivialArrayAllocator<uint32_t, alignof(float4)>& polarSegmentCountsAllocator()
  {
    return m_polarSegmentCountsAllocator;
  }
  TrivialArrayAllocator<uint32_t, alignof(float4)>&
  parametricSegmentCountsAllocator()
  {
    return m_parametricSegmentCountsAllocator;
  }

  // Scratch space for processing a path's cubics in SIMD-width batches.
  // Unlike the allocators above, which free every block past their first at
  // the end of each frame, it keeps all its capacity from frame to frame.
  // Note that it may be worth modifying the above allocators so that they
  // only free allocated blocks that have gone unused for more than 1 frame.
  struct CubicBatch
  {
    // Blocks of four cubics, 8 float4s each, arranged as the [p0 p1] of
    // each cubic, then the [p2 p3] of each cubic.
    std::vector<float4> points;
    // Per-cubic chops, padded to a multiple of 4 cubics.
    std::vector<uint8_t> chopKeys;
    // Indices of the cubics the chop early-out can't clear, and where each
    // one gets chopped, padded to a multiple of 4 candidates. (Only the
    // first T is valid with one chop.)
    std::vector<uint32_t> chopCandidates;
    std::vector<float> chopT0;
    std::vector<float> chopT1;
    // Each stroked cubic's points in the RawPath.
    std::vector<const Vec2D*> rawPathCubicPoints;
    // Each stroked curve's slot in the path's rotation arrays.
    std::vector<uint32_t> rotationSlots;
    // The rotation slots of each cusp join across a cusp and of the pieces
    // before and after it.
    std::vector<std::array<uint32_t, 3>> cuspJoins;

    // Reserves space for a path's cubics using worst-case chopping
    // assumptions.
    void resize(size_t cubicCount, size_t maxCurveCount, bool isStroke)
    {
      size_t blockFloat4Count = (maxCurveCount + 3) / 4 * 8;
      if (points.size() < blockFloat4Count)
      {
        points.resize(blockFloat4Count);
      }
      if (isStroke && rotationSlots.size() < maxCurveCount)
      {
        rotationSlots.resize(maxCurveCount);
      }
      if (isStroke && rawPathCubicPoints.size() < cubicCount)
      {
        rawPathCubicPoints.resize(cubicCount);
      }
    }
  };
  CubicBatch& cubicBatch() { return m_cubicBatch; }

  // Allocates a trivially destructible object that will be automatically
  // dropped at the end of the current frame.
  template <typename T, typename... Args> T* make(Args&&... args)
  {
    assert(m_didBeginFrame);
    return m_perFrameAllocator->make<T>(std::forward<Args>(args)...);
  }

  // Backend-specific RiveRenderFactory implementation.
  rcp<RenderBuffer> makeRenderBuffer(
      RenderBufferType,
      RenderBufferFlags,
      size_t) override;
  rcp<RenderImage> decodeImage(Span<const uint8_t>) override;

#ifdef RIVE_CANVAS
  // Creates a RenderCanvas: a GPU texture usable as both a render target
  // (for rendering into) and a render image (for compositing into draws).
  rcp<RenderCanvas> makeRenderCanvas(uint32_t width, uint32_t height);

  // Like makeRenderCanvas, but allocates nothing: whichever context ends up
  // replaying the recording owns the pixels and backs it there.
  rcp<RenderCanvas> makeDeferredRenderCanvas(uint32_t width, uint32_t height);

  rive::ore::Context* ore() override;
  rive::ore::Context* getOreContext() { return ore(); }
  // Null until ore() makes it.
  rive::ore::Context* existingOre() const { return m_oreContext.get(); }
  // Shared with the Ore context ore() makes, so a host notes a loss with or
  // without one, from any thread.
  const std::shared_ptr<rive::ore::DeviceLoss>& deviceLoss() const
  {
    return m_deviceLoss;
  }
#endif

  std::shared_ptr<detail::RiveRendererStatePoolAllocator>
  riveRendererStatePoolAllocator()
  {
    return m_riveRendererStatePoolAllocator;
  }

  // Importing straight through a render context routes scripts to it.
  Factory* renderContext() override { return this; }

private:
  rcp<RenderImage> onMakeImageFromPixels(
      uint32_t width,
      uint32_t height,
      Span<const uint8_t> rgbaPremul) override;

  friend class Draw;
  friend class PathDraw;
  friend class ImageRectDraw;
  friend class ImageMeshDraw;
  friend class ImageMeshInstancedDraw;
  friend class ClipReset;
  friend class ::PushRetrofitTriStripsGMDraw; // For testing.
  friend class ::RenderContextTest;           // For testing.

  // Resets the CPU-side STL containers so they don't have unbounded growth.
  void resetContainers();

  // Throttled width/height of the atlas texture. If drawing to a render
  // target larger than this, we may create a larger atlas anyway.
  uint32_t featherAtlasMaxSize() const
  {
    constexpr static uint32_t FeatherAtlasMaxSize = 4096;
    return std::min(platformFeatures().maxTextureSize, FeatherAtlasMaxSize);
  }

  // Defines the exact size of each of our GPU resources. Computed during
  // flush(), based on LogicalFlush::ResourceCounters and
  // LogicalFlush::LayoutCounters.
  struct ResourceAllocationCounts
  {
#if RIVE_USE_COVERAGE_BUFFER
    constexpr static int NUM_ELEMENTS = 19;
#else
    constexpr static int NUM_ELEMENTS = 18;
#endif
    using VecType = simd::gvec<size_t, NUM_ELEMENTS>;

    RIVE_ALWAYS_INLINE VecType toVec() const
    {
      static_assert(sizeof(*this) == sizeof(size_t) * NUM_ELEMENTS);
      static_assert(sizeof(VecType) >= sizeof(*this));
      VecType vec;
      RIVE_INLINE_MEMCPY(&vec, this, sizeof(*this));
      return vec;
    }

    static RIVE_ALWAYS_INLINE ResourceAllocationCounts
    FromVec(const VecType& vec)
    {
      ResourceAllocationCounts allocs;
      static_assert(sizeof(allocs) == sizeof(size_t) * NUM_ELEMENTS);
      static_assert(sizeof(VecType) >= sizeof(allocs));
      RIVE_INLINE_MEMCPY(&allocs, &vec, sizeof(allocs));
      return allocs;
    }

    size_t flushUniformBufferCount = 0;
    size_t pathBufferCount = 0;
    size_t contourBufferCount = 0;
    size_t virtualPatchBufferCount = 0;
    size_t gradSpanBufferCount = 0;
    size_t tessSpanBufferCount = 0;
    size_t triangleVertexBufferCount = 0;
    size_t imageRectInstanceBufferCount = 0;
    size_t imageMeshInstanceBufferCount = 0;
    size_t gradTextureHeight = 0;
    size_t tessTextureHeight = 0;
    size_t featherAtlasTextureWidth = 0;
    size_t featherAtlasTextureHeight = 0;
    size_t plsTransientBackingWidth = 0;
    size_t plsTransientBackingHeight = 0;
    size_t plsTransientBackingPlaneCount = 0;
    size_t plsAtomicCoverageBackingWidth = 0;  // atomic mode only.
    size_t plsAtomicCoverageBackingHeight = 0; // atomic mode only.
#if RIVE_USE_COVERAGE_BUFFER
    size_t coverageBufferLength = 0;
#endif
  };

  // Reallocates GPU resources and updates m_currentResourceAllocations.
  // If forceRealloc is true, every GPU resource is allocated, even if the
  // size would not change.
  void setResourceSizes(ResourceAllocationCounts, bool forceRealloc = false);

  [[nodiscard]] bool mapResourceBuffers(const ResourceAllocationCounts&);
  void unmapResourceBuffers(const ResourceAllocationCounts&);

#if RIVE_USE_COVERAGE_BUFFER
  // Returns the next coverage buffer prefix to use in a logical flush.
  // Sets needsCoverageBufferClear if the coverage buffer must be cleared in
  // order to support the returned coverage buffer prefix.
  uint32_t incrementCoverageBufferPrefix(bool* needsCoverageBufferClear);
#endif

  const std::unique_ptr<RenderContextImpl> m_impl;
  const size_t m_maxPathID;

#ifdef RIVE_CANVAS
  std::unique_ptr<rive::ore::Context> m_oreContext = nullptr;
  const std::shared_ptr<rive::ore::DeviceLoss>
      m_deviceLoss = std::make_shared<rive::ore::DeviceLoss>();
#endif

  ResourceAllocationCounts m_currentResourceAllocations;
  ResourceAllocationCounts m_maxRecentResourceRequirements;
  double m_lastResourceTrimTimeInSeconds;

  TriangulationController m_triangulationController;

  // Per-frame state.
  FrameDescriptor m_frameDescriptor;
  gpu::InterlockMode m_frameInterlockMode = gpu::InterlockMode::rasterOrdering;
  gpu::ShaderFeatures m_frameShaderFeaturesMask;
  RIVE_DEBUG_CODE(bool m_didBeginFrame = false;)

  // Clipping state.
  uint32_t m_clipContentID = 0;
  uint32_t m_clipEpoch = 0;

#if RIVE_USE_COVERAGE_BUFFER
  // Monotonically increasing prefix that gets appended to the most
  // significant "32 - CLOCKWISE_COVERAGE_BIT_COUNT" bits of coverage buffer
  // values.
  //
  // Increasing this prefix implicitly clears the entire coverage buffer to
  // zero.
  uint32_t m_coverageBufferPrefix = 0;
#endif

  struct DrawSortEntry
  {
    int64_t sortKey;
    // Negated for prepasses, like sortKey.
    // This is the tiebreaker when sortKeys are equal, so signing it makes
    // (opaque) prepasses go front-to-back as intended.
    int16_t signedDrawIndex;
  };

  // A simple class to allow std::unordered_map to use the scissor AABB as a
  // key.
  struct ScissorAABBHasher
  {
    size_t operator()(AABBu16 aabb) const
    {
      // Hash the AABB as a single 64-bit int value.
      return std::hash<uint64_t>{}(math::bit_cast<uint64_t>(aabb));
    }
  };

  // Used by LogicalFlushes for re-ordering high level draws.
  std::vector<DrawSortEntry> m_indirectDrawList;
  std::unique_ptr<IntersectionBoard> m_intersectionBoard;
  std::vector<DrawContents> m_baseDrawGroupContents;
  std::unordered_map<AABBu16, int16_t, ScissorAABBHasher> m_scissorIDLookup;
  int16_t m_prevScissorID = 0;

  WriteOnlyMappedMemory<gpu::FlushUniforms> m_flushUniformData;
  WriteOnlyMappedMemory<gpu::PathData> m_pathData;
  WriteOnlyMappedMemory<gpu::ContourData> m_contourData;
  WriteOnlyMappedMemory<gpu::VirtualPatchData> m_virtualPatchData;
  WriteOnlyMappedMemory<gpu::GradientSpan> m_gradSpanData;
  WriteOnlyMappedMemory<gpu::TessSpokeSpan> m_tessSpanData;
  WriteOnlyMappedMemory<gpu::TriangleVertex> m_triangleVertexData;
  WriteOnlyMappedMemory<gpu::ImageRectInstance> m_imageRectInstanceData;
  WriteOnlyMappedMemory<gpu::ImageMeshInstance> m_imageMeshInstanceData;

  // Simple allocator for trivially-destructible data that needs to persist
  // until the current frame has completed. All memory in this allocator is
  // dropped at the end of the every frame.
  std::unique_ptr<TrivialBlockAllocator>
      m_perFrameAllocator = std::make_unique<TrivialBlockAllocator>(
          kPerFlushAllocatorInitialBlockSize);

  // Allocators for intermediate path processing buffers.
  constexpr static size_t
      kIntermediateDataInitialStrokes = 8192; // * 84 == 688 KiB.
  constexpr static size_t
      kIntermediateDataInitialFillCurves = 32768; // * 4 == 128 KiB.
  TrivialArrayAllocator<uint8_t> m_numChopsAllocator{
      kIntermediateDataInitialStrokes * 4}; // 4 byte per stroke curve.
  TrivialArrayAllocator<Vec2D> m_chopVerticesAllocator{
      kIntermediateDataInitialStrokes * 4}; // 32 bytes per stroke curve.
  TrivialArrayAllocator<std::array<Vec2D, 2>> m_tangentPairsAllocator{
      kIntermediateDataInitialStrokes * 2}; // 32 bytes per stroke curve.
  TrivialArrayAllocator<uint32_t, alignof(float4)>
      m_polarSegmentCountsAllocator{
          kIntermediateDataInitialStrokes * 4}; // 16 bytes per stroke curve.
  TrivialArrayAllocator<uint32_t, alignof(float4)>
      m_parametricSegmentCountsAllocator{
          kIntermediateDataInitialFillCurves}; // 4 bytes per fill curve.
  CubicBatch m_cubicBatch;

  // Allocator used by the RiveRenderer class to allocate its render states
  // for the stack, here so that we can easily reuse heap allocations.
  std::shared_ptr<detail::RiveRendererStatePoolAllocator>
      m_riveRendererStatePoolAllocator;

  class TessellationWriter;

  // Manages a list of high-level Draws and their required resources.
  //
  // Since textures have hard size limits, we can't always fit an entire frame
  // into one flush. It's rare for us to require more than one flush in a
  // single frame, but for the times that we do, this flush logic is
  // encapsulated in a nested class that can be built up into a list and
  // executed the end of a frame.
  class LogicalFlush
  {
  public:
    LogicalFlush(RenderContext* parent);

    // Rewinds this flush object back to an empty state without shrinking
    // any internal allocations held by CPU-side STL containers.
    void rewind();

#ifndef NDEBUG
    void validatePerFrameMemoryFreed();
#endif

    const FrameDescriptor& frameDescriptor() const
    {
      return m_ctx->frameDescriptor();
    }
    gpu::InterlockMode interlockMode() const
    {
      return m_ctx->frameInterlockMode();
    }
    const gpu::PlatformFeatures& platformFeatures() const
    {
      return m_ctx->platformFeatures();
    }

    // Access this flush's gpu::FlushDescriptor (which is not valid until
    // layoutResources()). NOTE: Some fields in the FlushDescriptor
    // (tessSpokeSpanCount, hasTriangleVertices, drawList, and
    // combinedShaderFeatures) do not become valid until after writeResources().
    const gpu::FlushDescriptor& desc()
    {
      assert(m_hasDoneLayout);
      return m_flushDesc;
    }

    // Generates a unique clip ID that is guaranteed to not exist in the
    // current clip buffer.
    //
    // Returns 0 if a unique ID could not be generated, at which point the
    // caller must issue a logical flush and try again.
    uint32_t generateClipID(
        IAABB contentBounds,
        uint32_t parentClipID,
        AABBu16 tightenedBounds);

    struct ClipInfo
    {
      ClipInfo(
          IAABB contentBounds_,
          uint32_t parentClipID_,
          AABBu16 tightenedBounds_)
          : parentClipID(parentClipID_)
          , contentBounds(contentBounds_)
          , tightenedBounds(tightenedBounds_)
      {}

      const uint32_t parentClipID = 0;

      // Screen-space bounding box of the region inside the clip
      const IAABB contentBounds;

      // The minimally necessary write bounds, which will ultimately take
      // into account the content bounds, the screen dimensions, any
      // parent clips, and where all of the reads of this clip are.
      AABBu16 tightenedBounds;

      // Union of screen-space bounding boxes from all draws that read the
      // clip.
      //
      // (Initialized with a maximally negative rectangle whose union with
      // any other rectangle will be equal to that same rectangle.)
      AABBu16 readBounds = AABBu16::makeMaximallyNegative();

      // Highest Z index (before zIndexShift) of any draw that reads the clip
      // (including readers of clips nested inside it). Clip updates can only be
      // occluded by a solid front-to-back path if every reader will also be
      // occluded.
      int16_t maxReaderZIndex = 0;
    };

    const ClipInfo& getClipInfo(uint32_t clipID)
    {
      return getWritableClipInfo(clipID);
    }

    // Appends a list of high-level Draws to the flush.
    // Returns false if the draws don't fit within the current resource
    // constraints, at which point the context must append a new logical
    // flush and try again.
    [[nodiscard]] bool pushDraws(DrawUniquePtr draws[], size_t drawCount);

    // Running counts of data records required by Draws that need to be
    // allocated in the render context's various GPU buffers.
    struct ResourceCounters
    {
      constexpr static int NUM_ELEMENTS = 10;
      using VecType = simd::gvec<size_t, NUM_ELEMENTS>;

      VecType toVec() const
      {
        static_assert(sizeof(*this) == sizeof(size_t) * NUM_ELEMENTS);
        static_assert(sizeof(VecType) >= sizeof(*this));
        VecType vec;
        RIVE_INLINE_MEMCPY(&vec, this, sizeof(*this));
        return vec;
      }

      ResourceCounters(const VecType& vec)
      {
        static_assert(sizeof(*this) == sizeof(size_t) * NUM_ELEMENTS);
        static_assert(sizeof(VecType) >= sizeof(*this));
        RIVE_INLINE_MEMCPY(this, &vec, sizeof(*this));
      }

      ResourceCounters() = default;

      size_t contourCount() const
      {
        return midpointFanContourCount + outerCubicContourCount;
      }

      size_t midpointFanTessSpokeCount = 0;
      size_t outerCubicTessSpokeCount = 0;
      size_t pathCount = 0;
      size_t midpointFanContourCount = 0;
      size_t outerCubicContourCount = 0;
      size_t virtualPatchCount = 0;
      // lines, curves, lone joins, emulated caps, etc.
      size_t maxTessellatedSegmentCount = 0;
      size_t maxTriangleVertexCount = 0;
      size_t imageRectCount = 0;
      size_t imageMeshCount = 0;
    };

    // Additional counters for layout state that don't need to be tracked by
    // individual draws.
    struct LayoutCounters
    {
      uint32_t pathPaddingCount = 0;
      uint32_t contourPaddingCount = 0;
      uint32_t virtualPatchPaddingCount = 0;
      uint32_t gradSpanCount = 0;
      uint32_t gradSpanPaddingCount = 0;
      uint32_t maxGradTextureHeight = 0;
      uint32_t maxTessTextureHeight = 0;
      uint32_t maxFeatherAtlasWidth = 0;
      uint32_t maxFeatherAtlasHeight = 0;
      uint32_t maxPLSTransientBackingPlaneCount = 0;
#if RIVE_USE_COVERAGE_BUFFER
      size_t maxCoverageBufferLength = 0;
#endif
    };

    // Allocates a horizontal span of texels in the gradient texture and
    // schedules either a texture upload or a draw that fills it with the
    // given gradient's color ramp.
    //
    // Fills out a ColorRampLocation record that tells the shader how to
    // access the gradient.
    //
    // Returns false if the gradient texture is out of space, at which point
    // the caller must issue a logical flush and try again.
    [[nodiscard]] bool allocateGradient(
        const Gradient*,
        gpu::ColorRampLocation*);

    // Allocates a rectangular region in the atlas for this draw to use, and
    // registers a future callback to
    // PathDraw::pushFeatherAtlasTessellation() where it will render its
    // coverage data to this same region in the atlas.
    //
    // Attempts to leave a border of "desiredPadding" pixels surrounding the
    // rectangular region, but the allocation may not be padded if the path
    // is up against an edge.
    bool allocateFeatherAtlasDraw(
        PathDraw*,
        uint16_t drawWidth,
        uint16_t drawHeight,
        uint16_t desiredPadding,
        uint16_t* x,
        uint16_t* y,
        AABBu16* paddedRegion);

#if RIVE_USE_COVERAGE_BUFFER
    // Reserves a range within the coverage buffer.
    //
    // "length" is the length in pixels of this allocation and must be a
    // multiple of BUFFER_IMAGE_TILE_SIZE^2, in order to support internal
    // tiling.
    //
    // Returns the offset of the allocated range within the coverage buffer,
    // or -1 if there was not room.
    size_t allocateCoverageBufferRange(size_t length);
#endif

    // Carves out space for this specific flush within the total frame's
    // resource buffers and lays out the flush-specific resource textures.
    // Updates the total frame running conters based on layout.
    void layoutResources(
        const FlushResources&,
        size_t logicalFlushIdx,
        ResourceCounters* runningFrameResourceCounts,
        LayoutCounters* runningFrameLayoutCounts);

    // Called after all flushes in a frame have done their layout and the
    // render context has allocated and mapped its resource buffers. Writes
    // the GPU data for this flush to the context's actively mapped resource
    // buffers.
    void writeResources();

    // Reserves a span of "count" spokes from the "midpointFanPatches"
    // section of the tessellation texture.
    //
    // This method must be called for a total count of precisely
    // "m_resourceCounts.midpointFanTessSpokeCount" spokes.
    //
    // The caller must fill these spokes in with TessellationWriter.
    //
    // Returns the index of the first spoke in the newly allocated span.
    uint32_t allocateMidpointFanTessSpokes(uint32_t count);

    // Reserves a span of "count" spokes from the "outerCurvePatches"
    // section of the tessellation texture.
    //
    // This method must be called for a total count of precisely
    // "m_resourceCounts.outerCubicTessSpokeCount" spokes.
    //
    // The caller must fill these spokes in with TessellationWriter.
    //
    // Returns the index of the first spoke in the newly allocated span.
    uint32_t allocateOuterCubicTessSpokes(uint32_t count);

    // Allocates and initializes a record on the GPU for the given path.
    //
    // Returns a unique 16-bit "pathID" handle for this specific record.
    //
    // This method does not add the path to the draw list. The caller must
    // define that draw specifically with a separate call to
    // pushMidpointFanDraw() or pushOuterCubicsDraw().
    [[nodiscard]] uint32_t pushPath(const PathDraw* draw);

    // Pushes a contour record to the GPU that references the given path.
    //
    // "spokeIndex0" indexes the tessellation texture and has a different
    // meaning depending on interlockMode:
    //
    //   * non-depthStencil: Index of the contour's logical spoke zero. If the
    //     contour is mirrored, this will be the final spoke in memory rather
    //     than the first.
    //
    //   * depthStencil: Index of the first spoke in tessellation memory that
    //     belongs to the contour, regardless of whether the contour is
    //     mirrored.
    //
    // Returns a unique 16-bit "contourID" handle for this specific record.
    // This ID may be or-ed with TESS_FLAG bits from constants.glsl.
    [[nodiscard]] uint32_t pushContour(
        uint32_t contourID,
        uint32_t pathID,
        const gpu::ContourPathParams&,
        uint8_t inkbleedComplement,
        Vec2D midpoint,
        bool isStroke,
        bool closed,
        uint32_t spokeIndex0);

    // Writes padding spokes to the tessellation texture.
    // Their contour ID must be adjacent to their neighbors so that boundary
    // flags let the vertex shader find the neighbor's ID with "spokeIdx - 1".
    void pushPaddingSpokes(
        uint32_t count,
        uint32_t tessLocation,
        uint32_t contourIDWithFlags);

    // Schedules barriers that will be issued immediately before the next
    // draw.
    void pushBarriers(BarrierFlags);

    // Pushes a "midpointFanPatches" draw to the list. Path, contour, and
    // cubic data are pushed separately.
    //
    // Also adds the PathDraw to a dstRead list if one is
    // required, and if this is the path's first subpass.
    gpu::DrawBatch& pushMidpointFanDraw(
        const PathDraw*,
        gpu::DrawType,
        gpu::DrawContents,
        uint32_t tessSpokeCount,
        uint32_t tessLocation,
        gpu::ShaderMiscFlags = gpu::ShaderMiscFlags::none);

    // Pushes an "outerCurvePatches" draw to the list. Path, contour, and
    // cubic data are pushed separately.
    //
    // Also adds the PathDraw to a dstRead list if one is
    // required, and if this is the path's first subpass.
    gpu::DrawBatch& pushOuterCubicsDraw(
        const PathDraw*,
        gpu::DrawType,
        gpu::DrawContents,
        uint32_t tessSpokeCount,
        uint32_t tessLocation,
        gpu::ShaderMiscFlags = gpu::ShaderMiscFlags::none);

    // Writes out triangle verties for the desired WindingFaces and pushes
    // an "interiorTriangulation" draw to the list.
    // Returns the number of vertices actually written.
    gpu::DrawBatch* pushInteriorTriangulationDraw(
        const PathDraw*,
        gpu::DrawContents,
        uint32_t pathID,
        gpu::WindingFaces,
        gpu::ShaderMiscFlags RIVE_DEBUG_CODE(, size_t* vertexCounter));

    // Pushes a screen-space rectangle to the draw list, whose pixel
    // coverage is determined by the feather atlas region associated with
    // the given pathID.
    gpu::DrawBatch& pushFeatherAtlasBlit(
        PathDraw*,
        gpu::DrawContents,
        uint32_t pathID);

    // Pushes an "imageRect" to the draw list.
    // This should only be used when we in atomic mode. Otherwise, images
    // should be drawn as rectangular paths with an image paint.
    gpu::DrawBatch& pushImageRectDraw(
        ImageRectDraw*,
        gpu::DrawContents,
        uint32_t zIndex);

    // Pushes an "imageMesh" draw to the list.
    gpu::DrawBatch& pushImageMeshDraw(
        ImageMeshDraw*,
        gpu::DrawContents,
        uint32_t zIndex);

    // Pushes an "imageMesh" draw with one instance per entry in the
    // draw's ImageMeshInstances.
    gpu::DrawBatch& pushImageMeshInstancedDraw(
        ImageMeshInstancedDraw*,
        gpu::DrawContents,
        uint32_t zIndex);

    // Pushes a "clipReset" draw to the list.
    gpu::DrawBatch& pushClipResetDraw(
        ClipReset*,
        gpu::DrawContents,
        uint32_t zIndex);

  private:
    friend class TessellationWriter;

    ClipInfo& getWritableClipInfo(uint32_t clipID);

    // Either appends a new drawBatch to m_drawList or merges into
    // m_drawList.tail(). Updates the batch's ShaderFeatures according to
    // the passed parameters.
    DrawBatch& pushPathDraw(
        const PathDraw*,
        DrawType,
        gpu::DrawContents,
        gpu::ShaderMiscFlags,
        uint32_t vertexCount,
        uint32_t baseVertex);
    DrawBatch& pushDraw(
        const Draw*,
        DrawType,
        gpu::DrawContents,
        gpu::ShaderMiscFlags,
        gpu::PaintType,
        uint32_t elementCount,
        uint32_t baseElement);

    void ensurePerFrameContainers();

    // Do a bottom-up pass on the draws in the list, computing bounds for
    // each clip update to be the intersection of the clip update itself and
    // any reads that use it.
    void tightenClipBounds();

    // Adds a batch to the list of draws that use a dstBarrier.
    void addBatchToDstBarrierList(DrawBatch* batch)
    {
      assert(m_dstBlendBarrierListTail != nullptr);
      assert(*m_dstBlendBarrierListTail == nullptr);
      assert(batch->nextDstBlendBarrier == nullptr);
      assert(enums::is_flag_set(batch->barriers, BarrierFlags::dstBlend));
      *m_dstBlendBarrierListTail = batch;
      m_dstBlendBarrierListTail = &batch->nextDstBlendBarrier;
    }

    // Instance pointer to the outer parent class.
    RenderContext* const m_ctx;

    // Running counts of GPU data records that need to be allocated for
    // draws.
    ResourceCounters m_resourceCounts;

    // Running count of combined prepasses and subpasses from every draw in
    // m_draws.
    int m_drawPassCount;

    // Using a block allocator for these maps

    using SimpleGradMapAllocator = TrivialBlockAllocatorSTLWrapper<
        std::pair<const uint64_t, uint32_t>>;
    using SimpleGradMap = std::unordered_map<
        uint64_t,
        uint32_t,
        std::hash<uint64_t>,
        std::equal_to<uint64_t>,
        SimpleGradMapAllocator>;

    using ComplexGradMapAllocator = TrivialBlockAllocatorSTLWrapper<
        std::pair<const GradientContentKey, uint16_t>>;
    using ComplexGradMap = std::unordered_map<
        GradientContentKey,
        uint16_t,
        DeepHashGradient,
        std::equal_to<GradientContentKey>,
        ComplexGradMapAllocator>;

    // Simple and complex gradients both get uploaded to the GPU as sets of
    // "GradientSpan" instances.
    size_t m_pendingGradSpanCount;

    IAABB m_combinedDrawBounds;
    gpu::DrawContents m_combinedDrawContents;

    // Wrap these in a structure that we can put in an std::optional to
    // construct/destruct every frame, so that all of the containers within can
    // use a per-frame allocator.
    struct PerFrameContainers
    {
      PerFrameContainers(TrivialBlockAllocator&);

      // Simple gradients have one stop at t=0 and one stop at t=1. They're
      // implemented with 2 texels.
      SimpleGradMap m_simpleGradients;
      static constexpr size_t SimpleGradientCountPerBlock = 128;
      BlockAllocatedStack<
          gpu::TwoTexelRamp,
          SimpleGradientCountPerBlock,
          TrivialBlockAllocatorSTLWrapper<gpu::TwoTexelRamp>>
          m_pendingSimpleGradDraws;

      // Complex gradients have stop(s) between t=0 and t=1. In theory they
      // should be scaled to a ramp where every stop lands exactly on a pixel
      // center, but for now we just always scale them to the entire gradient
      // texture width.
      ComplexGradMap m_complexGradients;
      static constexpr size_t ComplexGradientCountPerBlock = 128;
      BlockAllocatedStack<
          const Gradient*,
          ComplexGradientCountPerBlock,
          TrivialBlockAllocatorSTLWrapper<const Gradient*>>
          m_pendingComplexGradDraws;
      std::vector<ClipInfo, TrivialBlockAllocatorSTLWrapper<ClipInfo>> m_clips;
      std::vector<DrawUniquePtr, TrivialBlockAllocatorSTLWrapper<DrawUniquePtr>>
          m_draws;

      static constexpr size_t FeatherAtlasDrawCountPerBlock = 32;
      BlockAllocatedStack<
          PathDraw*,
          FeatherAtlasDrawCountPerBlock,
          TrivialBlockAllocatorSTLWrapper<PathDraw*>>
          m_pendingFeatherAtlasDraws;
    };

    std::optional<PerFrameContainers> m_perFrame;

    // State computed during layout.
    uint32_t m_pathPaddingCount;
    uint32_t m_contourPaddingCount;
    uint32_t m_virtualPatchPaddingCount;
    uint32_t m_gradSpanPaddingCount;
    uint32_t m_midpointFanTessEndLocation;
    uint32_t m_outerCubicTessEndLocation;
    uint32_t m_outerCubicTessSpokeIdx;
    uint32_t m_midpointFanTessSpokeIdx;
    gpu::GradTextureLayout m_gradTextureLayout;
    gpu::ShaderMiscFlags m_baselineShaderMiscFlags;

    gpu::FlushDescriptor m_flushDesc;

    BlockAllocatedLinkedList<DrawBatch> m_drawList;
    const DrawBatch* m_firstDstBlendBarrier;
    // Final "next" pointer in the list of DrawBatches that have dstBlend
    // barriers.
    const DrawBatch** m_dstBlendBarrierListTail;

    gpu::ShaderFeatures m_combinedShaderFeatures;

    // Most recent path and contour state.
    uint32_t m_currentPathID;

    // Contour IDs for an entire flush are reserved up front and then pulled
    // from here.
    uint32_t m_nextMidpointFanContourID;
    uint32_t m_nextOuterCubicContourID;

    // Atlas for offscreen feathering. Is a std::optional so we can control
    // its lifetime (without requiring an allocation like, say, unique_ptr
    // would).
    std::optional<rive::RectanizerSkyline> m_featherAtlasRectanizer;
    uint32_t m_featherAtlasMaxX = 0;
    uint32_t m_featherAtlasMaxY = 0;

#if RIVE_USE_COVERAGE_BUFFER
    // Total coverage allocated via allocateCoverageBufferRange().
    uint32_t m_coverageBufferLength = 0;
#endif

    // Barriers that must execute before pushing the next DrawBatch
    // (pushPathDraw()/pushDraw()). If any barriers are pending, this also
    // prevents DrawBatches from being combined with the existing drawList.
    BarrierFlags m_pendingBarriers;

    RIVE_DEBUG_CODE(bool m_hasDoneLayout = false;)
  };

  std::vector<std::unique_ptr<LogicalFlush>> m_logicalFlushes;

  // Writes out TessSpokeSpans that are used to tessellate the spokes in a path.
  class TessellationWriter
  {
  public:
    // forwardTessLocation & mirroredTessLocation are allocated by
    // allocate*TessSpokes().
    //
    // forwardTessLocation starts at the beginning of the spoke span and
    // advances forward.
    //
    // mirroredTessLocation starts at the end of the spoke span and advances
    // backward.
    //
    // If the ContourDirections are double sided, forwardTessSpokeCount &
    // mirroredTessSpokeCount must both be equal, and forwardTessLocation &
    // mirroredTessLocation must both be valid. Otherwise, one span or the other
    // may be empty.
    TessellationWriter(
        LogicalFlush* flush,
        uint32_t pathID,
        const gpu::ContourPathParams&,
        uint8_t inkbleedComplement,
        gpu::ContourDirections,
        uint32_t forwardTessSpokeCount,
        uint32_t forwardTessLocation,
        uint32_t mirroredTessSpokeCount = 0,
        uint32_t mirroredTessLocation = 0,
        uint32_t nonEmptyContourCount = 0,
        bool isOuterCubic = false,
        bool isDepthStencil = false);

    ~TessellationWriter();

    // Returns the index of the next spoke to be written.
    //
    // In the case of double-sided tessellations the next spoke gets tessellated
    // twice, and either index will be identical. So we just return the next
    // *forward* tessellation index when it's double sided.
    uint32_t nextSpokeIndex()
    {
      return m_contourDirections != gpu::ContourDirections::reverse
                 ? m_pathTessLocation
                 : m_pathMirroredTessLocation - 1;
    }

    // Wrapper around LogicalFlush::pushContour(), with an additional
    // padding option.
    //
    // The first curve of the contour will be pre-padded with
    // 'paddingSpokeCount' tessellation spokes, colocated at T=0. The caller
    // must use this argument to align the end of the contour on a boundary of
    // the patch size. (See gpu::PaddingToAlignUp().)
    [[nodiscard]] uint32_t pushContour(
        Vec2D midpoint,
        bool isStroke,
        bool closed,
        uint32_t paddingSpokeCount,
        uint32_t totalTessSpokeCount); // Including padding.

    // Writes out TessSpokeSpan(s) that tessellate a cubic curve & join at the
    // current tessellation location(s). Advances the tessellation location(s).
    //
    // The bottom 16 bits of contourIDWithFlags must match the most
    // recent contourID returned by pushContour(), but it may also have
    // extra TESS_FLAG bits from constants.glsl
    //
    // An instance consists of a cubic curve with
    // "parametricSegmentCount + polarSegmentCount" segments, followed
    // by a join with "joinSegmentCount" segments, for a grand total of
    // "parametricSegmentCount + polarSegmentCount + joinSegmentCount -
    // 1" spokes.
    //
    // If a cubic has already been pushed to the current contour, pts[0]
    // must be equal to the former cubic's pts[3].
    //
    // "joinTangent" is the ending tangent of the join that follows the
    // cubic.
    void pushCubic(
        const Vec2D pts[4],
        gpu::ContourDirections,
        Vec2D joinTangent,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags);

    void pushRetrofitCubicTriStrip(
        const Vec2D[],
        size_t numPts,
        gpu::ContourDirections,
        uint32_t contourIDWithFlags);

    // pushCubic() impl for forward tessellations.
    RIVE_ALWAYS_INLINE void pushTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags);

    // pushCubic() impl for mirrored tessellations.
    RIVE_ALWAYS_INLINE void pushMirroredTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags);

    // Functionally equivalent to "pushMirroredTessellationSpans();
    // pushTessellationSpans();", but packs each forward and mirrored
    // pair into a single gpu::TessSpokeSpan.
    RIVE_ALWAYS_INLINE void pushDoubleSidedTessellationSpans(
        const Vec2D pts[4],
        Vec2D joinTangent,
        uint32_t totalSpokeCount,
        uint32_t parametricSegmentCount,
        uint32_t polarSegmentCount,
        uint32_t joinSegmentCount,
        uint32_t contourIDWithFlags);

  private:
    LogicalFlush* const m_flush;
    WriteOnlyMappedMemory<gpu::TessSpokeSpan>& m_tessSpanData;
    const gpu::TessellationTarget m_tessellationTarget;
    const uint32_t m_pathID;
    const gpu::ContourPathParams m_pathParams;
    const uint8_t m_inkbleedComplement;
    const gpu::ContourDirections m_contourDirections;
    // depthStencil contours record their first spoke in memory, even when
    // mirrored. (See pushContour().)
    const bool m_isDepthStencil;
    uint32_t m_pathTessLocation;
    uint32_t m_pathMirroredTessLocation;
    // Padding to add to the next curve.
    uint32_t m_nextCubicPaddingSpokeCount = 0;
    // This path's contour IDs, reserved up front. (Mirrored paths step through
    // them in reverse order, which preserves the invariant that depthStencil
    // IDs increase with tessellation spoke address.)
    uint32_t m_nextContourID;
    uint32_t m_contourIDStep;
    RIVE_DEBUG_CODE(uint32_t m_endContourID;)
    bool m_wroteFirstCubicInContour = false;
    uint32_t m_contourTessSpokesRemaining = 0;
    RIVE_DEBUG_CODE(uint32_t m_expectedPathTessEndLocation;)
    RIVE_DEBUG_CODE(uint32_t m_expectedPathMirroredTessEndLocation;)
  };
};
} // namespace rive::gpu
