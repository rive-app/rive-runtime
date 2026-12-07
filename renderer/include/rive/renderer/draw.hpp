/*
 * Copyright 2023 Rive
 */

#pragma once

#include "rive/math/raw_path.hpp"
#include "rive/renderer/gpu.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/fixed_queue.hpp"
#include "rive/shapes/paint/stroke_cap.hpp"
#include "rive/shapes/paint/stroke_join.hpp"
#include "rive/refcnt.hpp"

#include <array>

namespace rive
{
class RiveRenderPath;
class RiveRenderPaint;
struct StrokeParams;
} // namespace rive

namespace rive::gpu
{
class Draw;
class RenderContext;
class Gradient;

// High level abstraction of a single object to be drawn (path, imageRect, or
// imageMesh). These get built up for an entire frame in order to count GPU
// resource allocation sizes, and then sorted, batched, and drawn.
class Draw
{
public:
  // Use a "fullscreen" bounding box that is reasonably larger than any
  // screen, but not so big that it runs the risk of overflowing.
  constexpr static IAABB FULLSCREEN_PIXEL_BOUNDS = {0, 0, 1 << 24, 1 << 24};

  enum class Type : uint8_t
  {
    path,
    imageRect,
    imageMesh,
    stencilClipReset,
  };

  Draw(
      IAABB pixelBounds,
      const Mat2D& viewMatrix,
      const Mat2D* imageMatrix,
      BlendMode,
      float additiveness,
      rcp<Texture> imageTexture,
      ImageSampler imageSampler,
      Type);

  Texture* imageTexture() const { return m_imageTextureRef; }
  ImageSampler imageSampler() const { return m_imageSampler; }
  const IAABB& pixelBounds() const { return m_pixelBounds; }
  const IAABB& clippedPixelBounds() const { return m_clippedPixelBounds; }
  const std::optional<IAABB>& clippingPixelBounds() const
  {
    return m_clippingPixelBounds;
  }
  const Mat2D& viewMatrix() const { return m_viewMatrix; }
  const Mat2D& imageMatrix() const { return m_imageMatrix; }
  BlendMode blendMode() const { return m_blendMode; }
  float additiveness() const { return m_additiveness; }
  Type type() const { return m_type; }
  // Bitwise OR of every subpass's subpassDrawContents().
  gpu::DrawContents combinedDrawContents() const
  {
    return m_combinedDrawContents;
  }
  bool isOpaque() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::opaquePaint);
  }
  bool isClipUpdate() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::clipUpdate);
  }
  bool isNonZeroFill() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::nonZeroFill);
  }
  bool isEvenOddFill() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::evenOddFill);
  }
  bool hasActiveClip() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::activeClip);
  }
  bool hasAdvancedBlend() const
  {
    return enums::is_flag_set(
        m_combinedDrawContents,
        gpu::DrawContents::advancedBlend);
  }

  bool hasImageTexture() const { return m_imageTextureRef != nullptr; }

  uint32_t clipID() const { return m_clipID; }
  std::optional<AABBu16> scissorRect() const { return m_scissorRect; }
  bool hasClipRect() const { return m_clipRectInverseMatrix != nullptr; }
  const gpu::ClipRectInverseMatrix* clipRectInverseMatrix() const
  {
    return m_clipRectInverseMatrix;
  }
  gpu::SimplePaintValue simplePaintValue() const { return m_simplePaintValue; }

  // Clipping setup.
  void setClipID(uint32_t clipID);
  void setClipRect(
      const gpu::ClipRectInverseMatrix* m,
      IAABB clippingPixelBounds)
  {
    m_clipRectInverseMatrix = m;
    m_clippingPixelBounds = clippingPixelBounds;
    m_clippedPixelBounds = m_clippedPixelBounds.intersect(clippingPixelBounds);
  }

  void setScissorRect(AABBu16 rect) { m_scissorRect = rect; }

  // Used to allocate GPU resources for a collection of draws.
  using ResourceCounters = RenderContext::LogicalFlush::ResourceCounters;
  const ResourceCounters& resourceCounts() const { return m_resourceCounts; }

  // Combined number of low-level draws required to render this object. The
  // renderContext will call pushToRenderContext() "prepassCount() +
  // subpassCount()" times, potentially with other non-overlapping draws in
  // between.
  //
  // All prepasses from all draws are rendered first, before drawing any
  // subpasses. Prepasses are rendered in front-to-back order and subpasses
  // are drawn back-to-front.
  int prepassCount() const { return m_prepassCount; }
  int subpassCount() const { return m_subpassCount; }

  // When shaders don't have a mechanism to read the framebuffer (e.g.,
  // WebGL msaa), this is a linked list of all the draws from a single batch
  // whose bounding boxes needs to be blitted to the "dstRead" texture before
  // drawing.
  const Draw* addToDstReadList(const Draw* head) const
  {
    assert(m_nextDstRead == nullptr);
    m_nextDstRead = head;
    return this;
  };
  const Draw* nextDstRead() const { return m_nextDstRead; }

  // Finalizes m_prepassCount, m_subpassCount, and m_passDrawContents.
  virtual void countSubpasses(const gpu::PlatformFeatures&)
  {
    // The subclass must set m_prepassCount and m_subpassCount in this call
    // if they are not 0 & 1.
    assert(m_prepassCount == 0);
    assert(m_subpassCount == 1);
    m_passDrawContents[0] = m_combinedDrawContents;
  }

  // (m_prepassCount + m_subpassCount.)
  constexpr static int MaxSubpassCount = 4;

  // DrawContents for one prepass or subpass.
  //
  // signedSubpassIdx is in the range [-prepassCount(), subpassCount()).
  //
  // Not valid until after countSubpasses().
  gpu::DrawContents subpassDrawContents(int signedSubpassIdx) const
  {
    assert(
        -m_prepassCount <= signedSubpassIdx &&
        signedSubpassIdx < m_subpassCount);
    return m_passDrawContents[m_prepassCount + signedSubpassIdx];
  }

  // Allocates any remaining resources necessary for the draw (gradients,
  // coverage buffer ranges, atlas slots, etc.).
  //
  // Returns false if any allocation failed due to resource constraints, at
  // which point the caller will have to issue a logical flush and try again.
  virtual bool allocateResources(RenderContext::LogicalFlush*) { return true; }

  // Pushes the data for the given signedSubpassIdx of this draw to the
  // renderContext. Called once the GPU buffers have been counted and
  // allocated, and the draws have been sorted.
  //
  // signedSubpassIdx is in the range [-prepassCount(), subpassCount()).
  //
  // NOTE: Subpasses are not necessarily rendered one after the other.
  // Separate, non-overlapping draws may have gotten sorted between subpasses.
  virtual gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) = 0;

  // We can't have a destructor because we're block-allocated. Instead, the
  // client calls this method before clearing the drawList to release all our
  // held references.
  virtual void releaseRefs();

protected:
  Texture* const m_imageTextureRef;
  const ImageSampler m_imageSampler;
  const IAABB m_pixelBounds;
  // Transforms this draw's geometry to screen space. Usually the renderer's
  // matrix at draw time, but may include a local transform (image rects,
  // mesh instances), or be the matrix a clip was recorded with.
  const Mat2D m_viewMatrix;
  const Mat2D m_imageMatrix;
  const BlendMode m_blendMode;
  const float m_additiveness;
  const Type m_type;
  IAABB m_clippedPixelBounds;
  std::optional<IAABB> m_clippingPixelBounds;

  uint32_t m_clipID = 0;
  const gpu::ClipRectInverseMatrix* m_clipRectInverseMatrix = nullptr;
  std::optional<AABBu16> m_scissorRect;

  gpu::DrawContents m_combinedDrawContents = gpu::DrawContents::none;
  // Indexed in the range "m_prepassCount + [-prepassCount(), subpassCount())"
  std::array<gpu::DrawContents, MaxSubpassCount> m_passDrawContents{};

  // Filled in by the subclass constructor.
  ResourceCounters m_resourceCounts;

  // Before issuing the main draws, the renderContext may do a front-to-back
  // pass. Any draw who wants to participate in front-to-back rendering can
  // register a positive prepass count during countSubpasses().
  //
  // For prepasses, pushToRenderContext() gets called with signedSubpassIdx
  // values: [-m_prepassCount, .., -1].
  int m_prepassCount = 0;

  // This is the number of low-level draws that the draw requires during main
  // (back-to-front) rendering. A draw can register the number of subpasses it
  // requires during countSubpasses().
  //
  // For subpasses, pushToRenderContext() gets called with signedSubpassIdx
  // values: [0, .., m_subpassCount - 1].
  int m_subpassCount = 1;

  gpu::SimplePaintValue m_simplePaintValue;

  // When shaders don't have a mechanism to read the framebuffer (e.g.,
  // WebGL msaa), this is a linked list of all the draws from a single batch
  // whose bounding boxes needs to be blitted to the "dstRead" texture before
  // drawing.
public:
  const Draw mutable* m_nextDstRead = nullptr;
};

// Implement DrawReleaseRefs (defined in pls_render_context.hpp) now that Draw
// is defined.
inline void DrawReleaseRefs::operator()(Draw* draw) { draw->releaseRefs(); }

// High level abstraction of a single path to be drawn (midpoint fan or interior
// triangulation).
class PathDraw : public Draw
{
public:
  // Creates either a normal path draw or an interior triangulation if the
  // path is large enough.
  static DrawUniquePtr Make(
      RenderContext*,
      const Mat2D& viewMatrix,
      const Mat2D* imageMatrix,
      rcp<const RiveRenderPath>,
      FillRule,
      const RiveRenderPaint*,
      float modulatedOpacity,
      ColorInt modulatedColor,
      std::optional<IAABB> pixelBounds = {});

  // True if a path can (and must) be discarded because it tessellates to zero
  // spokes. (The tessellator does not allow zero-spoke paths.)
  static bool tessellatesEmpty(const RiveRenderPath*, const RiveRenderPaint*);
  static bool strokeTessellatesEmpty(
      const RawPath&,
      const StrokeParams&,
      bool forceClosed = false);
  static bool strokeTessellatesEmpty(
      const RawPath&,
      StrokeJoin,
      StrokeCap,
      bool forcedClosed);
  static bool fillTessellatesEmpty(const RawPath& rawPath)
  {
    return !rawPath.hasSegments();
  }

  // The pixels a draw of `path` with `paint` can touch, before any clipping.
  static IAABB calculatePixelBounds(
      const Mat2D& viewMatrix,
      const RiveRenderPath* path,
      const RiveRenderPaint* paint,
      uint8_t inkbleed = 0); // 0xff => 1/2px.

  // Determines how coverage is calculated for antialiasing and feathers.
  // CoverageType is mostly decided by the InterlockMode, but we keep these
  // concepts separate because atlas coverage may be used with any
  // InterlockMode.
  enum class CoverageType
  {
    pixelLocalStorage, // InterlockMode::rasterOrdering and atomics
    clockwise,         // InterlockMode::clockwise
    clockwiseAtomic,   // InterlockMode::clockwiseAtomic
    depthStencil,      // InterlockMode::depthStencil
    inkbleed,          // (InterlockMode::depthStencil && msaaSampleCount == 0)
    featherAtlas,      // Any InterlockMode may opt to use atlas coverage for
                       // large feathers; depthStencil always has to use an
                       // atlas for feathers.
  };

  constexpr static bool usesDepthStencil(CoverageType coverageType)
  {
    switch (coverageType)
    {
      case CoverageType::depthStencil:
      case CoverageType::inkbleed:
        return true;
      case CoverageType::pixelLocalStorage:
      case CoverageType::clockwise:
      case CoverageType::clockwiseAtomic:
      case CoverageType::featherAtlas:
        return false;
    }
    RIVE_UNREACHABLE();
  }
  bool usesDepthStencil() const { return usesDepthStencil(m_coverageType); }

  PathDraw(
      IAABB pixelBounds,
      const Mat2D& viewMatrix,
      const Mat2D* imageMatrix,
      rcp<const RiveRenderPath>,
      FillRule,
      const RiveRenderPaint*,
      float modulatedOpacity,
      ColorInt modulatedColor,
      CoverageType,
      const RenderContext::FrameDescriptor&);

  CoverageType coverageType() const { return m_coverageType; }

  FillRule pathFillRule() const { return m_pathFillRule; }
  const Gradient* gradient() const { return m_gradientRef; }
  const Mat2D& inverseGradientTransform() const
  {
    return m_inverseGradientTransform;
  }
  gpu::PaintType paintType() const { return m_paintType; }
  bool isFeatheredFill() const
  {
    return m_featherRadius != 0 && m_strokeRadius == 0;
  }
  bool isStrokeOrFeather() const
  {
    return (math::bit_cast<uint32_t>(m_featherRadius) |
            math::bit_cast<uint32_t>(m_strokeRadius)) != 0;
  }
  bool isStroke() const { return m_strokeRadius != 0; }
  float strokeRadius() const { return m_strokeRadius; }
  float featherRadius() const { return m_featherRadius; }
  float additionalOutset() const { return m_additionalOutset; }
  gpu::ContourDirections contourDirections() const
  {
    return m_contourDirections;
  }

  // Is the draw an "outermost" (i.e., non-nested) clip update?
  // Outermost clip updates reset the clip buffer entirely, rather than
  // subtracting coverage from what's already there.
  bool isOutermostClipUpdate() const
  {
    return (m_combinedDrawContents &
            (gpu::DrawContents::clipUpdate | gpu::DrawContents::activeClip)) ==
           gpu::DrawContents::clipUpdate;
  }

  // Only used when rendering coverage via the atlas.
  const gpu::AtlasTransform& featherAtlasTransform() const
  {
    return m_featherAtlasTransform;
  }
  const AABBu16& featherAtlasScissor() const { return m_featherAtlasScissor; }
  bool featherAtlasScissorEnabled() const
  {
    return m_featherAtlasScissorEnabled;
  }

  // clockwiseAtomic only.
  const gpu::CoverageBufferRange& coverageBufferRange() const
  {
    return m_coverageBufferRange;
  }
  // Returns true if this path will need borrowed coverage prepass(es) in
  // clockwiseAtomic mode.
  // NOTE: Since the interlock mode isn't known at this level, the
  // responsibility is on the caller to only use this method in
  // clockwiseAtomic mode. Otherwise, there are never borrowed coverage
  // prepasses.
  bool needsBorrowedCoveragePrepass() const
  {
    assert(m_coverageType == CoverageType::clockwiseAtomic);
    return !isStroke() &&            // Strokes don't have negative coverage.
           !isOutermostClipUpdate(); // Outermost (i.e., non-nested)
                                     // clockwiseAtomic clips render
                                     // directly to the clip buffer in a
                                     // single pass.
  }

  GrInnerFanTriangulator* triangulator() const { return m_triangulator; }

  // True if the path has 0 triangles (regardless of triangulation mode).
  // NOTE: "outerCubicTessVertexCount != 0" is a valid proxy for interior
  // triangles as well: In non-MSAA, flat edges always get an outerCubic patch
  // for AA, and in MSAA, interior triangles go through outerCubic patches.
  bool isEmpty() const
  {
    return (m_resourceCounts.midpointFanTessVertexCount |
            m_resourceCounts.outerCubicTessVertexCount) == 0;
  }
  // True if we should output the triangulator's triangles in the opposite
  // winding direction because the view matrix is left-handed.
  bool triangulatorReverseTriangles() const
  {
    return m_triangulatorReverseTriangles;
  }
  // True if the triangulator should negate the Rive winding number when
  // outputting triangle vertices (because of a left-handed view matrix or
  // TESS_FLAG_NEGATE_FILL_COVERAGE).
  bool triangulatorNegateWinding() const { return m_triangulatorNegateWinding; }
  const gpu::ContourPathParams& contourPathParams() const
  {
    return m_contourPathParams;
  }

  bool allocateResources(RenderContext::LogicalFlush*) override;
  void countSubpasses(const gpu::PlatformFeatures&) override;

  gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) override;

  // Called after pushToRenderContext(), and only when this draw uses an atlas
  // for tessellation. In the CoverageType::atlas case, pushToRenderContext()
  // is where we emit the rectangle that reads the atlas (and writes to the
  // main render target). So this method is where we push the tessellation
  // that gets rendered separately to the offscreen atlas.
  void pushFeatherAtlasTessellation(
      RenderContext::LogicalFlush*,
      uint32_t* tessVertexCount,
      uint32_t* tessBaseVertex);

  void releaseRefs() override;

protected:
  struct MidpointFanContourInfo
  {
    RawPath::Iter endOfContour;
    size_t endLineIdx;
    size_t firstCurveIdx;
    size_t endCurveIdx;
    size_t firstRotationIdx; // We measure rotations on both curves and
                             // round joins.
    size_t endRotationIdx;
    Vec2D midpoint;
    bool closed;
    size_t strokeJoinCount;
    size_t cuspJoinCount;   // Cusps create cusp joins (these don't contribute
                            // to strokeJoinCount)
    size_t extraCurveCount; // Curves from appendChoppedPieces()
    size_t extraRotationCount; // Rotations from appendChoppedPieces()
    uint32_t strokeCapSegmentCount;
    uint32_t paddingVertexCount;
    uint32_t tessVertexCount; // Including padding.
  };

  struct OuterCubicContourInfo
  {
    uint32_t patchCount;
  };

  static CoverageType SelectCoverageType(
      const RiveRenderPaint*,
      float matrixMaxScale,
      const gpu::PlatformFeatures&,
      gpu::InterlockMode,
      uint32_t msaaSampleCount);

  // Prepares to draw the path as a fan tessellated around the midpoint.
  void initForMidpointFan(RenderContext*, const RiveRenderPaint*);
  size_t appendChoppedPieces(
      RenderContext::CubicBatch*,
      size_t cubicCount,
      size_t contourCount,
      size_t mainRotationCount);

  // Counts the vertices a stroked or feathered contour adds for its polar
  // segments, joins and caps.
  uint32_t countStrokeContourVertices(
      MidpointFanContourInfo*,
      bool empty,
      size_t* extraRotationIdx,
      size_t* emptyStrokeCountForCaps);

  // Prepares to draw the path as a triangulated interior with tessellated
  // outer cubics. The (already-built) inner-fan triangulator is supplied by
  // the caller.
  void initForInteriorTriangulation(RenderContext*, GrInnerFanTriangulator*);

  uint32_t allocateTessellationVertices(
      RenderContext::LogicalFlush* flush,
      uint32_t tessVertexCount)
  {
    if (m_triangulator != nullptr)
      return flush->allocateOuterCubicTessVertices(tessVertexCount);
    else
      return flush->allocateMidpointFanTessVertices(tessVertexCount);
  }

  // Calls LogicalFlush::pushOuterCubicsDraw() or
  // LogicalFlush::pushMidpointFanDraw() for this PathDraw.
  gpu::DrawBatch& pushTessellationDraw(
      RenderContext::LogicalFlush*,
      uint32_t tessVertexCount,
      uint32_t tessLocation,
      gpu::ShaderMiscFlags = gpu::ShaderMiscFlags::none);

  // Pushes TessVertexSpans that will tessellate this PathDraw at the given
  // location.
  void pushTessellationData(
      RenderContext::LogicalFlush*,
      uint32_t tessVertexCount,
      uint32_t tessLocation);

  // Pushes the contours and cubics to the renderContext for a
  // "midpointFanPatches" draw.
  void pushMidpointFanTessellationData(RenderContext::TessellationWriter*);

  // Emulates a stroke cap before the given cubic by pushing a copy of the
  // cubic, reversed, with 0 tessellation segments leading up to the join
  // section, and a 180-degree join that looks like the desired stroke cap.
  void pushEmulatedStrokeCapAsJoinBeforeCubic(
      RenderContext::TessellationWriter*,
      const Vec2D cubic[],
      uint32_t strokeCapSegmentCount,
      uint32_t contourIDWithFlags);

  // Iterates the path's verbs as outer-cubic patches (the interior itself was
  // triangulated up front by the given GrInnerFanTriangulator). Runs twice
  // per path. When tessWriter is null (first pass) it fills in
  // m_resourceCounts; once resources are allocated, it runs again with a
  // non-null tessWriter and emits "outerCurvePatches" to render.
  void iterateOuterCubics(RenderContext::TessellationWriter*);

  const RiveRenderPath* const m_pathRef;
  const FillRule m_pathFillRule; // Fill rule can mutate on RenderPath.
  const Gradient* m_gradientRef; // Already modulated if opacity != 1.0
  const Mat2D m_inverseGradientTransform;
  const gpu::PaintType m_paintType;
  const CoverageType m_coverageType;
  // This fill draws its AA as a final, separate hairline stroke in its own
  // subpass. (depthStencil only).
  bool m_hasHairlinePass = false;
  // How far depthStencil insets the path: "0xff - inkbleed" for inkbleed
  // coverage, 0 otherwise. (0xff => 1/2px.)
  uint8_t m_inkbleedComplement = 0;
  float m_strokeRadius = 0;
  float m_featherRadius = 0;
  float m_additionalOutset = 0.0f;
  gpu::ContourDirections m_contourDirections;
  uint32_t m_tessFlags = 0;

  // Only used when rendering coverage via the feather atlas.
  gpu::AtlasTransform m_featherAtlasTransform;
  AABBu16 m_featherAtlasScissor; // Scissor rect when rendering to the atlas.
  bool m_featherAtlasScissorEnabled;

  // clockwiseAtomic only.
  gpu::CoverageBufferRange m_coverageBufferRange;

  GrInnerFanTriangulator* m_triangulator = nullptr;
  // Whether it is one the path keeps, which the path must not free under us.
  RIVE_DEBUG_CODE(bool m_holdsPathTriangulation = false;)
  bool m_triangulatorReverseTriangles = false;
  bool m_triangulatorNegateWinding = false;

  StrokeJoin m_strokeJoin;
  StrokeCap m_strokeCap;
  float m_strokeMatrixMaxScale;
  float m_polarSegmentsPerRadian;

  // Interior triangulation draws use m_outerCubicContours only.
  // Everything else uses m_midpointFanContours instead.
  MidpointFanContourInfo* m_midpointFanContours = nullptr;
  OuterCubicContourInfo* m_outerCubicContours = nullptr;
  FixedQueue<uint8_t> m_numChops;
  FixedQueue<Vec2D> m_chopVertices;
  std::array<Vec2D, 2>* m_tangentPairs = nullptr;
  // Where the curves and rotations from chopping begin.
  size_t m_firstExtraCurveIdx = 0;
  size_t m_firstExtraRotationIdx = 0;
  uint32_t* m_polarSegmentCounts = nullptr;
  uint32_t* m_parametricSegmentCounts = nullptr;

  // Unique ID used by shaders for the current frame.
  uint32_t m_pathID = 0;

  // Copied into each of our contour records.
  gpu::ContourPathParams m_contourPathParams;

  union
  {
    // Used in clockwiseAtomic mode. The negative triangles get rendered in
    // a separate prepass, and their tessellations need to be allocated
    // before the main subpass pushes the path to the renderContext.
    uint32_t m_prepassTessLocation = 0;

    // Used in depthStencil mode. Multiple subpasses use the same
    // tessellation data.
    uint32_t m_depthStencilTessLocation;
  };

  // Used to guarantee m_pathRef doesn't change for the entire time we hold
  // it.
  RIVE_DEBUG_CODE(uint64_t m_rawPathMutationID;)

  // Consistency checks for pushToRenderContext().
  RIVE_DEBUG_CODE(size_t m_pendingLineCount;)
  RIVE_DEBUG_CODE(size_t m_pendingCurveCount;)
  RIVE_DEBUG_CODE(size_t m_pendingRotationCount;)
  RIVE_DEBUG_CODE(size_t m_pendingStrokeJoinCount;)
  RIVE_DEBUG_CODE(size_t m_pendingStrokeCapCount;)
  // Counts how many additional curves were pushed by
  // pushEmulatedStrokeCapAsJoinBeforeCubic().
  RIVE_DEBUG_CODE(size_t m_pendingEmptyStrokeCountForCaps;)
  RIVE_DEBUG_CODE(size_t m_numInteriorTriangleVerticesPushed = 0;)
};

// Pushes an imageRect to the render context.
// This should only be used in atomic mode. Otherwise, images should be drawn as
// rectangular paths with an image paint.
class ImageRectDraw : public Draw
{
public:
  ImageRectDraw(
      RenderContext*,
      IAABB pixelBounds,
      const Mat2D& renderMatrix,
      BlendMode,
      float additiveness,
      rcp<Texture>,
      rcp<const Gradient>,
      const ImageSampler imageSampler,
      ColorInt modulatedColor,
      const Mat2D& imageMatrix,
      const Mat2D& gradientMatrix,
      const Mat2D& inverseGradientTransform);

  ColorInt modulatedColor() const { return m_modulatedColor; }
  const Mat2D& gradientMatrix() const { return m_gradientMatrix; }
  const Mat2D& inverseGradientTransform() const
  {
    return m_inverseGradientTransform;
  }

  gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) override;

  bool allocateResources(RenderContext::LogicalFlush*) override;
  void releaseRefs() override;

  const Gradient* gradient() const { return m_gradientRef; }
  const ColorRampLocation& rampLocation() const { return m_rampLocation; }

protected:
  const ColorInt m_modulatedColor;
  const Mat2D m_imageMatrix;
  const Mat2D m_gradientMatrix;
  const Mat2D m_inverseGradientTransform;
  const Gradient* m_gradientRef;
  ColorRampLocation m_rampLocation;
};

// Pushes an imageMesh to the render context.
class ImageMeshDrawBase : public Draw
{
public:
  ImageMeshDrawBase(
      IAABB pixelBounds,
      const Mat2D&,
      BlendMode,
      float additiveness,
      rcp<Texture>,
      const ImageSampler imageSampler,
      rcp<RenderBuffer> vertexBuffer,
      rcp<RenderBuffer> uvBuffer,
      rcp<RenderBuffer> indexBuffer,
      uint32_t indexCount);

  RenderBuffer* vertexBuffer() const { return m_vertexBufferRef; }
  RenderBuffer* uvBuffer() const { return m_uvBufferRef; }
  RenderBuffer* indexBuffer() const { return m_indexBufferRef; }
  uint32_t indexCount() const { return m_indexCount; }

  void releaseRefs() override;

protected:
  RenderBuffer* const m_vertexBufferRef;
  RenderBuffer* const m_uvBufferRef;
  RenderBuffer* const m_indexBufferRef;
  const uint32_t m_indexCount;
};

// Draws one copy of a mesh.
class ImageMeshDraw : public ImageMeshDrawBase
{
public:
  ImageMeshDraw(
      IAABB pixelBounds,
      const Mat2D&,
      BlendMode,
      float additiveness,
      rcp<Texture>,
      const ImageSampler imageSampler,
      rcp<RenderBuffer> vertexBuffer,
      rcp<RenderBuffer> uvBuffer,
      rcp<RenderBuffer> indexBuffer,
      uint32_t indexCount,
      ColorInt modulatedColor,
      const Vec2D& uvTranslate,
      const Vec2D& uvScale);

  ColorInt modulatedColor() const { return m_modulatedColor; }
  Vec2D uvTranslate() const { return m_uvTranslate; }
  Vec2D uvScale() const { return m_uvScale; }

  gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) override;

private:
  const ColorInt m_modulatedColor;
  const Vec2D m_uvTranslate;
  const Vec2D m_uvScale;
};

// Draws one mesh once per entry in an ImageMeshInstances array.
class ImageMeshInstancedDraw : public ImageMeshDrawBase
{
public:
  ImageMeshInstancedDraw(
      IAABB pixelBounds,
      const Mat2D&,
      rcp<Texture>,
      const ImageSampler imageSampler,
      rcp<RenderBuffer> vertexBuffer,
      rcp<RenderBuffer> uvBuffer,
      rcp<RenderBuffer> indexBuffer,
      uint32_t indexCount,
      rcp<ImageMeshInstances> instances,
      ColorInt modulatedColor,
      float modulatedOpacity);

  const ImageMeshInstances& instances() const { return *m_instancesRef; }

  ColorInt modulatedColor() const { return m_modulatedColor; }
  float modulatedOpacity() const { return m_modulatedOpacity; }

  gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) override;

  void releaseRefs() override;

#ifdef DEBUG
  bool instancesHaveBeenEditedSinceCreation() const
  {
    return m_editCount != m_instancesRef->editCount();
  }
#endif

private:
  ImageMeshInstances* const m_instancesRef;
  const ColorInt m_modulatedColor;
  const float m_modulatedOpacity;
  RIVE_DEBUG_CODE(size_t m_editCount = 0;)
};

// Resets the clip by either entirely erasing the existing clip, or intersecting
// it with a nested clip (i.e., erasing the region outside the nested clip).
class ClipReset : public Draw
{
public:
  enum class ResetAction
  {
    clearPreviousClip,
    intersectPreviousClip,
  };

  ClipReset(
      RenderContext*,
      uint32_t previousClipID,
      gpu::DrawContents previousClipDrawContents,
      ResetAction);

  uint32_t previousClipID() const { return m_previousClipID; }

  gpu::DrawBatch* pushToRenderContext(
      RenderContext::LogicalFlush*,
      int signedSubpassIdx,
      uint32_t zIndex) override;

protected:
  const uint32_t m_previousClipID;
};
} // namespace rive::gpu
