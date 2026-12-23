/*
 * Copyright 2022 Rive
 */

#pragma once

#include "rive/enums.hpp"
#include "rive/math/aabb.hpp"
#include "rive/math/bitwise.hpp"
#include "rive/math/mat2d.hpp"
#include "rive/math/math_types.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/math/simd.hpp"
#include "rive/shapes/paint/blend_mode.hpp"
#include "rive/shapes/paint/color.hpp"
#include "rive/renderer/next_ptr_range.hpp"
#include "rive/renderer/trivial_block_allocator.hpp"
#include "rive/shapes/paint/image_sampler.hpp"

#include <algorithm>
#include <array>
#include <numeric>
#include <functional>
#include <optional>
#include <tuple>
#include <type_traits>

// Use the define to run the feather LUT code
// #define RIVE_GENERATE_FEATHER_LUT

// Enables the coverage buffer which was part of clockwiseAtomic but currently
// has no uses. This may be repurposed for clipping in the future.
#define RIVE_USE_COVERAGE_BUFFER 0

namespace rive
{
class GrInnerFanTriangulator;
class RenderBuffer;
} // namespace rive

// This header defines constants and data structures for Rive's pixel local
// storage path rendering algorithm.
//
// Main algorithm:
// https://docs.google.com/document/d/19Uk9eyFxav6dNSYsI2ZyiX9zHU1YOaJsMB2sdDFVz6s/edit
//
// Batching multiple unique paths:
// https://docs.google.com/document/d/1DLrQimS5pbNaJJ2sAW5oSOsH6_glwDPo73-mtG5_zns/edit
//
// Batching strokes as well:
// https://docs.google.com/document/d/1CRKihkFjbd1bwT08ErMCP4fwSR7D4gnHvgdw_esY9GM/edit
namespace rive::gpu
{
class Draw;
class PathDraw;
class Gradient;
class RenderContextImpl;
class RenderTarget;
class Texture;
enum class DitherMode;

// Global MipMap LOD Bias to apply to samplers. Going lower leads to sharper
// filtering at the expense of potential shimmering.
constexpr static float MIP_MAP_LOD_BIAS = -.5f;

// Tessellate in parametric space until each segment is within 1/4 pixel of the
// true curve.
constexpr static int kParametricPrecision = 4;

// Tessellate in polar space until the outset edge is within 1/8 pixel of the
// true stroke.
constexpr static int kPolarPrecision = 8;

// Maximum supported numbers of tessellated segments in a single curve.
constexpr static uint32_t kMaxParametricSegments = 1023;
constexpr static uint32_t kMaxPolarSegments = 1023;

// The Gaussian distribution is very blurry on the outer edges. Regardless of
// how wide a feather is, the polar segments never need to have a finer angle
// than this value.
constexpr static float FEATHER_POLAR_SEGMENT_MIN_ANGLE = math::PI / 16;

// cos(FEATHER_MIN_POLAR_SEGMENT_ANGLE / 2)
constexpr static float
    COS_FEATHER_POLAR_SEGMENT_MIN_ANGLE_OVER_2 = 0.99518472667f;

// We allocate all our GPU buffers in rings. This ensures the CPU can prepare
// frames in parallel while the GPU renders them.
constexpr static int kBufferRingSize = 3;

// Every coverage value in pixel local storage has an associated 16-bit path ID.
// This ID enables us to batch multiple paths together without having to clear
// the coverage buffer in between. This ID is implemented as an fp16, so the
// maximum path ID therefore cannot be NaN (or conservatively, all 5 exponent
// bits cannot be 1's). We also skip denormalized values (exp == 0) because they
// have been empirically unreliable on Android as ID values.
constexpr static int kLargestFP16BeforeExponentAll1s = (0x1f << 10) - 1;
constexpr static int kLargestDenormalizedFP16 = 1023;
constexpr static int MaxPathID(int granularity)
{
  // Floating point equality gets funky when the exponent bits are all 1's, so
  // the largest pathID we can support is kLargestFP16BeforeExponentAll1s.
  //
  // The shader converts an integer path ID to fp16 as:
  //
  //     (id + kLargestDenormalizedFP16) * granularity
  //
  // So the largest path ID we can support is as follows.
  return kLargestFP16BeforeExponentAll1s / granularity -
         kLargestDenormalizedFP16;
}

// Each contour has its own unique ID, which it uses to index a data record
// containing per-contour information. This value is currently 16 bit.
constexpr static size_t kMaxContourID = 65535;
constexpr static uint32_t kContourIDMask = 0xffff;
static_assert((kMaxContourID & kContourIDMask) == kMaxContourID);

// Where the backend writes tessellated spokes.
enum class TessellationTarget : bool
{
  // Spans are rasterized into rows of a kTessTextureWidth-wide texture.
  texture,
  // A compute shader writes the spokes to a buffer, in order.
  buffer,
};

// Width of the tessellation texture for TessellationTarget::texture.
// RenderContext sizes tessellation storage in whole multiples of this width for
// either TessellationTarget.
constexpr static size_t
    kTessTextureWidth = 2048; // GL_MAX_TEXTURE_SIZE spec minimum on ES3/WebGL2.
constexpr static size_t kTessTextureWidthLog2 = 11;
static_assert(1 << kTessTextureWidthLog2 == kTessTextureWidth);

// Gradients are implemented by sampling a horizontal ramp of pixels allocated
// in a global gradient texture.
constexpr static uint32_t kGradTextureWidth = 512;
constexpr static uint32_t kGradTextureWidthInSimpleRamps = kGradTextureWidth /
                                                           2;

// Depth/stencil parameters
constexpr static float DEPTH_MIN = 0.0f;
constexpr static float DEPTH_MAX = 1.0f;
constexpr static uint8_t STENCIL_CLEAR = 0u;

// Backend-specific capabilities/workarounds and fine tuning.
struct PlatformFeatures
{
  // Supported InterlockModes.
  // FIXME: depthStencil is implicit even though it isn't implemented on all
  // backends.
  bool supportsRasterOrderingMode = false;
  bool supportsAtomicMode = false;
  bool supportsClockwiseMode = false;
  // InterlockMode::Clockwise with fixedFunctionColorOutput and srcOver blend.
  // (Only viable for frames that don't use advanced blend.)
  bool supportsClockwiseFixedFunctionMode = false;
  // Use KHR_blend_equation_advanced in depthStencil mode?
  bool supportsBlendAdvancedKHR = false;
  bool supportsBlendAdvancedCoherentKHR = false;
  bool supportsRasterOrderDstReads = false;
  // Required for @ENABLE_CLIP_RECT in depthStencil mode.
  bool supportsClipPlanes = false;
  // The backend supports dynamic state that allows Rive to collapse multiple
  // subpasses onto a single pipeline, namely:
  //  * Depth (Vulkan 1.3)
  //  * Stencil (Vulkan 1.3)
  //  * Cull (Vulkan 1.3)
  //  * Color-write (VK_EXT_color_write_enable)
  // With this state being dynamic, we can combine multiple subpasses (e.g.,
  // borrowed coverage, fans, stencil reset) onto a single dynamic pipeline
  // with multiple draws and state updates in between.
  bool supportsPipelineDynamicState = false;
  // The backend supports compute shaders. This is fixed for some backends and
  // can vary on others (OpenGL).
  bool supportsCompute = false;
  // Where tessellated spokes go. This determines how TessSpokeSpans encode
  // their TessSpokePlacement.
  TessellationTarget tessellationTarget = TessellationTarget::texture;
  // Depth buffers are (always) fp32 rather than the preferred 24-bit unorm.
  // Shaders pack depth differently for fp32. (See packNormalizedDepth().)
  // NOTE: This exists in PlatformFeatures because every depth buffer will
  // always use the same format. Rive almost always creates its own depth
  // buffers, so we are able to enforce this invariant --
  //   * Vulkan: D24_UNORM_S8_UINT if supported else D32_SFLOAT_S8_UINT
  //   * Metal: D32F_S8
  //   * D3DXX: D24_UNORM_S8_UINT
  //   * GL: DEPTH24_STENCIL8
  //   * WebGPU: Depth24PlusStencil8. (A single probe is run once on a 1x1
  //     buffer to ascertain whether "24Plus" means fp32 or unorm24. While an
  //     implementation is not strictly required to use the same format every
  //     time for 24Plus, this is how Dawn and Firefox are known to work.
  //     And Safari is pretty safe since Apple silicon only supports fp32.)
  //   * (TODO: Unreal, which uses PF_DepthStencil)
  // When Rive is given a client-created depth buffer instead (rare; GL or
  // Wagyu-GL), the client is expected to honor this flag. (Only enforced in
  // native GL.)
  bool depthBufferIsFloat32 = false;
  bool avoidFlatVaryings = false;
  // Vivo Y21 (PowerVR Rogue GE8320; OpenGL ES 3.2 build 1.13@5776728a) seems
  // to hit some sort of reset condition that corrupts pixel local storage
  // when rendering a complex feather. Provide a workaround that allows the
  // implementation to opt in to always feathering to the feather atlas
  // instead of rendering directly to the screen.
  bool alwaysFeatherToAtlas = false;
  // clipSpaceBottomUp specifies whether the top of the viewport, in clip
  // coordinates, is at Y=+1 (OpenGL, Metal, D3D, WebGPU) or Y=-1 (Vulkan).
  //
  // framebufferBottomUp specifies whether "row 0" of the framebuffer is the
  // bottom of the image (OpenGL) or the top (Metal, D3D, WebGPU, Vulkan).
  //
  //
  //                                OpenGL
  //           (clipSpaceBottomUp=true, framebufferBottomUp=true)
  //
  //  Rive Pixel Space             Clip Space              Framebuffer
  //
  //  0 ----------->                   ^ +1                ^ height
  //  |          width                 |                   |
  //  |                         -1     |     +1            |
  //  |                 ===>    <------|------>    ===>    |
  //  |                                |                   |
  //  |                                |                   |          width
  //  v height                         v -1                0 ----------->
  //
  //
  //
  //                            Metal/D3D/WebGPU
  //           (clipSpaceBottomUp=true, framebufferBottomUp=false)
  //
  //  Rive Pixel Space             Clip Space              Framebuffer
  //
  //  0 ----------->                   ^ +1                0 ----------->
  //  |          width                 |                   |          width
  //  |                         -1     |     +1            |
  //  |                 ===>    <------|------>    ===>    |
  //  |                                |                   |
  //  |                                |                   |
  //  v height                         v -1                v height
  //
  //
  //
  //                                Vulkan
  //          (clipSpaceBottomUp=false, framebufferBottomUp=false)
  //
  //  Rive Pixel Space             Clip Space              Framebuffer
  //
  //  0 ----------->                   ^ -1                0 ----------->
  //  |          width                 |                   |          width
  //  |                         -1     |     +1            |
  //  |                 ===>    <------|------>    ===>    |
  //  |                                |                   |
  //  |                                |                   |
  //  v height                         v +1                v height
  //
  // A target can keep its rows the other way round from the framebuffer
  // through RenderTarget::bottomUp(). GL canvases do, so their textures
  // match every other backend.
  bool clipSpaceBottomUp = false;
  bool framebufferBottomUp = false;
  // Backend cannot initialize PLS with typical clear/load APIs in atomic
  // mode. Issue a "DrawType::renderPassInitialize" draw instead.
  bool atomicPLSInitNeedsDraw = false;
  // Backend API does not support initializing our (transient) MSAA color
  // buffer with the existing (non-MSAA) target texture at the beginning of a
  // render pass. Draw the previous renderTarget contents into it manually via
  // DrawType::renderPassInitialize when LoadAction::preserveRenderTarget is
  // specified.
  bool msaaColorPreserveNeedsDraw = false;
  // Workaround for precision issues. Determines how far apart we space unique
  // path IDs when they will be bit-casted to fp16.
  uint8_t pathIDGranularity = 1;
  // Maximum size (width or height) of a texture.
  uint32_t maxTextureSize = 2048;
#if RIVE_USE_COVERAGE_BUFFER
  // Maximum length (in 32-bit uints) of the coverage buffer. 2^27 bytes is the
  // minimum storage buffer size requirement in the Vulkan, GL, and D3D11
  // specs. Metal guarantees 256 MB.
  size_t maxCoverageBufferLength = (1 << 27) / sizeof(uint32_t);
#endif

  // True when the backend supports using the scissor rectangle for reducing
  // the draw bounds of clip reads and writes.
  // TODO: This should be possible to implement across all backends - at which
  // point this bool could go away.
  bool supportsClipScissor = false;

  // GPU compressed texture format support (queried per backend at init).
  bool supportsTextureCompressionBC = false;   // BC1/BC2/BC3/BC7
  bool supportsTextureCompressionASTC = false; // ASTC LDR (any block size)
  bool supportsTextureCompressionETC2 = false; // ETC2 RGB8 / RGBA8
};

// Gradient color stops are implemented as a horizontal span of pixels in a
// global gradient texture. They are rendered by "GradientSpan" instances.
struct GradientSpan
{
  // x0Fixed and x1Fixed are normalized texel x coordinates, in the
  // fixed-point range 0..65535.
  RIVE_ALWAYS_INLINE void set(
      uint32_t x0Fixed,
      uint32_t x1Fixed,
      uint32_t y,
      uint32_t flags,
      ColorInt color0_,
      ColorInt color1_)
  {
    assert(x0Fixed < 65536);
    assert(x1Fixed < 65536);
    horizontalSpan = (x1Fixed << 16) | x0Fixed;
    yWithFlags = flags | y;
    color0 = color0_;
    color1 = color1_;
  }
  uint32_t horizontalSpan;
  uint32_t yWithFlags;
  uint32_t color0;
  uint32_t color1;
};
static_assert(sizeof(GradientSpan) == sizeof(uint32_t) * 4);
static_assert(256 % sizeof(GradientSpan) == 0);
// Metal requires vertex buffers to be 256-byte aligned.
constexpr static size_t kGradSpanBufferAlignmentInElements = 256 /
                                                             sizeof(
                                                                 GradientSpan);

// Gradient spans are drawn as 1px-tall triangle strips with 3 sub-rectangles.
constexpr uint32_t GRAD_SPAN_TRI_STRIP_VERTEX_COUNT = 8;

// Where a TessSpokeSpan's spokes (and reflection spokes) are written.
struct TessSpokePlacement
{
  // TessellationTarget::texture: [y, reflectionY, x0x1, reflectionX0X1].
  // - y/reflectionY: the row index
  // - x0x1/reflectionX0X1: packed signed 16-bit ints. For reflections, x1 < x0.
  RIVE_ALWAYS_INLINE static TessSpokePlacement Texture(
      float y,
      int32_t x0,
      int32_t x1,
      float reflectionY,
      int32_t reflectionX0,
      int32_t reflectionX1)
  {
    TessSpokePlacement placement = {{
        math::bit_cast<uint32_t>(y),
        math::bit_cast<uint32_t>(reflectionY),
        static_cast<uint32_t>(x1 << 16 | (x0 & 0xffff)),
        static_cast<uint32_t>(reflectionX1 << 16 | (reflectionX0 & 0xffff)),
    }};
    // Ensure we didn't lose any data from packing.
    assert(static_cast<int32_t>(placement.data[2]) << 16 >> 16 == x0);
    assert(static_cast<int32_t>(placement.data[2]) >> 16 == x1);
    assert(static_cast<int32_t>(placement.data[3]) << 16 >> 16 == reflectionX0);
    assert(static_cast<int32_t>(placement.data[3]) >> 16 == reflectionX1);
    return placement;
  }

  RIVE_ALWAYS_INLINE static TessSpokePlacement Texture(
      float y,
      int32_t x0,
      int32_t x1)
  {
    return Texture(y, x0, x1, std::numeric_limits<float>::quiet_NaN(), -1, -1);
  }

  // TessellationTarget::buffer: [firstSpoke, reflectionFirstSpoke, spokeCount,
  //   0].
  // - firstSpoke/reflectionFirstSpoke: spoke index within the buffer.
  // - spokeCount: number of spokes (reflection spokes are written in reverse).
  constexpr static uint32_t NoSpokes = ~0u;

  RIVE_ALWAYS_INLINE static TessSpokePlacement Buffer(
      uint32_t firstSpoke,
      uint32_t reflectionFirstSpoke,
      uint32_t spokeCount)
  {
    return {{firstSpoke, reflectionFirstSpoke, spokeCount, 0}};
  }

  uint32_t data[4];
};

// Each curve gets tessellated into spokes. TessSpokeSpan holds one curve and
// join, and where to write its spokes (see TessellationTarget).
//
// Each span has an optional reflection with the same spokes in reverse order.
// These are used to draw mirrored patches with negative coverage when we have
// back-face culling enabled. This emits every triangle twice, once clockwise
// and once counterclockwise, and back-face culling naturally selects the
// triangle with the appropriately signed coverage (discarding the other). This
// is only used in legacy rendering modes (rasterOrdering, atomics, etc.) and
// can be removed once those modes are no longer present.
struct TessSpokeSpan
{
  RIVE_ALWAYS_INLINE void set(
      const Vec2D pts_[4],
      Vec2D joinTangent_,
      const TessSpokePlacement& spokePlacement_,
      uint32_t parametricSegmentCount,
      uint32_t polarSegmentCount,
      uint32_t joinSegmentCount,
      uint32_t contourIDWithFlags_)
  {
#ifndef NDEBUG
    // Write to an intermediate local object in debug mode, so we can check
    // its values. (Otherwise we can't read it because mapped memory is
    // write-only.)
    TessSpokeSpan localCopy;
#define LOCAL(VAR) localCopy.VAR
#else
#define LOCAL(VAR) VAR
#endif
    RIVE_INLINE_MEMCPY(LOCAL(pts), pts_, sizeof(LOCAL(pts)));
    LOCAL(joinTangent) = joinTangent_;
    LOCAL(spokePlacement) = spokePlacement_;
    LOCAL(segmentCounts) = (joinSegmentCount << 20) |
                           (polarSegmentCount << 10) | parametricSegmentCount;
    LOCAL(contourIDWithFlags) = contourIDWithFlags_;
#undef LOCAL

    // Ensure we didn't lose any data from packing.
    assert((localCopy.segmentCounts & 0x3ff) == parametricSegmentCount);
    assert(((localCopy.segmentCounts >> 10) & 0x3ff) == polarSegmentCount);
    assert(localCopy.segmentCounts >> 20 == joinSegmentCount);

#ifndef NDEBUG
    memcpy(this, &localCopy, sizeof(*this));
#endif
  }

  // Cubic bezier curve.
  Vec2D pts[4];
  // Strokes & feathers: Ending tangent of the join that follows the cubic.
  // Shrinkbleed fills: Arriving & departing tans (manhattan-encoded in x & y).
  // Retrofit tri strips: 5th point of the strip.
  Vec2D joinTangent;
  TessSpokePlacement spokePlacement;
  // [joinSegmentCount, polarSegmentCount, parametricSegmentCount]
  uint32_t segmentCounts;
  // TESS_FLAG_* | contourID
  uint32_t contourIDWithFlags;
};
static_assert(sizeof(TessSpokeSpan) == sizeof(float) * 16);

// Each tessellated spoke is one uint4, produced and consumed only by shaders.
// It occupies one texel of the tessellation texture, or one element of the
// tessellation buffer.
constexpr static uint32_t TessSpokeSizeInBytes = sizeof(uint32_t) * 4;
// The tessellation span buffer's alignment requirement is due to:
// - Metal, where the shader reads the spans through a "constant" pointer, and
//   macOS requires the offset passed to setBuffer:offset: for those to be a
//   multiple of 256 bytes.
// - Compute on Vulkan, where some devices require storage buffer offsets to be
//   256-byte aligned.
// - TODO(ben) Add notes for other backends as they're implemented
constexpr static size_t TessSpanBufferAlignmentInBytes = 256;
static_assert(TessSpanBufferAlignmentInBytes % sizeof(TessSpokeSpan) == 0);
constexpr static size_t
    TessSpanBufferAlignmentInElements = TessSpanBufferAlignmentInBytes /
                                        sizeof(TessSpokeSpan);

// D3D allows at most 65535 workgroups per dimension in a dispatch. Vulkan,
// OpenGL, and WebGPU allow at least that many.
constexpr static uint32_t MaxComputeWorkgroupCountPerDimension = 65535;

// Since each workgroup dimension can't exceed
// MaxComputeWorkgroupCountPerDimension, we use a 2D grid to get around this
// limit. This function computes the 2D grid's x/y size (the grid can have up to
// y - 1 extra workgroups which perform no work).
std::tuple<uint32_t, uint32_t> tessComputeWorkgroupGrid(
    uint32_t tessSpokeSpanCount);

// Tessellation spans are drawn as two distinct, 1px-tall rectangles: the span
// and its reflection.
constexpr uint16_t kTessSpanIndices[4 * 3] =
    {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};

// ImageRects are a special type of non-overlapping antialiased draw that we
// only have to use in atomic mode. They allow us to bind a texture and draw it
// in its entirety in a single pass.
struct ImageRectVertex
{
  float x;
  float y;
  float aaOffsetX;
  float aaOffsetY;
};

constexpr ImageRectVertex kImageRectVertices[12] = {
    {0, 0, .0, -1},
    {1, 0, .0, -1},
    {1, 0, +1, .0},
    {1, 1, +1, .0},
    {1, 1, .0, +1},
    {0, 1, .0, +1},
    {0, 1, -1, .0},
    {0, 0, -1, .0},
    {0, 0, +1, +1},
    {1, 0, -1, +1},
    {1, 1, -1, -1},
    {0, 1, +1, -1},
};

constexpr uint16_t kImageRectIndices[14 * 3] = {
    8,  0, 9, 9, 0, 1,  1,  2, 9, 9, 2, 10, 10, 2, 3, 3, 4,  10, 10, 4, 11,
    11, 4, 5, 5, 6, 11, 11, 6, 8, 8, 6, 7,  7,  0, 8, 9, 10, 8,  10, 8, 11,
};

enum class PaintType : uint32_t
{
  clipUpdate, // Update the clip buffer instead of drawing to the framebuffer.
  solidColor,
  linearGradient,
  radialGradient,
  angularGradient,
};

// Specifies the location of a simple or complex horizontal color ramp within
// the gradient texture. A simple color ramp is two texels wide, beginning at
// the specified row and column. A complex color ramp spans the entire width of
// the gradient texture, on the row:
//     "GradTextureLayout::complexOffsetY + ColorRampLocation::row".
struct ColorRampLocation
{
  constexpr static uint16_t kComplexGradientMarker = 0xffff;
  bool isComplex() const { return col == kComplexGradientMarker; }
  uint16_t row;
  uint16_t col;
};

// Most of a paint's information can be described in a single value. Gradients
// and images reference an additional Gradient* and Texture* respectively.
union SimplePaintValue
{
  ColorInt color = 0xff000000;         // PaintType::solidColor
  ColorRampLocation colorRampLocation; // PainTtype::linear/radialGradient
  uint32_t outerClipID;                // PainTtype::clipUpdate
};
static_assert(sizeof(SimplePaintValue) == 4);

// This class encapsulates a matrix that maps from _fragCoord to a space where
// the clipRect is the normalized rectangle: [-1, -1, +1, +1]
class ClipRectInverseMatrix
{
public:
  // When the clipRect inverse matrix is singular (e.g., all 0 in scale and
  // skew), the shader uses tx and ty as fixed clip coverage values instead of
  // finding edge distances.
  constexpr static ClipRectInverseMatrix WideOpen()
  {
    return Mat2D{0, 0, 0, 0, 1, 1};
  }
  constexpr static ClipRectInverseMatrix Empty()
  {
    return Mat2D{0, 0, 0, 0, 0, 0};
  }

  ClipRectInverseMatrix() = default;

  ClipRectInverseMatrix(const Mat2D& clipMatrix, const AABB& clipRect)
  {
    reset(clipMatrix, clipRect);
  }

  void reset(const Mat2D& clipMatrix, const AABB& clipRect);

  const Mat2D& inverseMatrix() const { return m_inverseMatrix; }

private:
  constexpr ClipRectInverseMatrix(const Mat2D& inverseMatrix)
      : m_inverseMatrix(inverseMatrix)
  {}
  Mat2D m_inverseMatrix;
};

// Specifies the height of the gradient texture, and the row at which we
// transition from simple color ramps to complex.
//
// This information is computed at flush time, once we know exactly how many
// color ramps of each type will be in the gradient texture.
struct GradTextureLayout
{
  uint32_t complexOffsetY; // Row of the first complex gradient.
  float inverseHeight;     // 1 / textureHeight
};

// Once all curves in a contour have been tessellated, we render the tessellated
// spokes in "patches" (aka specific instanced geometry).
//
// See:
// https://docs.google.com/document/d/19Uk9eyFxav6dNSYsI2ZyiX9zHU1YOaJsMB2sdDFVz6s/edit#heading=h.fa4kubk3vimk
//
// With strokes:
// https://docs.google.com/document/d/1CRKihkFjbd1bwT08ErMCP4fwSR7D4gnHvgdw_esY9GM/edit#heading=h.dcd0c58pxfs5
//
// A single patch spans N tessellation segments, connecting N + 1 tessellation
// spokes. It is composed of a an AA border and fan triangles. The specifics
// of the fan triangles depend on the PatchType.
enum class PatchType
{
  // Patches fan around the contour midpoint. Outer edges are inset by ~1px,
  // followed by a ~1px AA ramp.
  midpointFan,

  // Similar to midpointFan, except AA ramps are split down the center and
  // drawn with a ~1/2px outset AA ramp and a ~1/2px inset AA ramp that
  // overlaps the inner tessellation and has negative coverage.
  midpointFanCenterAA,

  // Patches only cover the AA ramps and interiors of bezier curves. The
  // interior path triangles that connect the outer curves are triangulated on
  // the CPU to eliminate overlap, and are drawn in a separate call. AA ramps
  // are split down the center (on the same lines as the interior
  // triangulation), and drawn with a ~1/2px outset AA ramp and a ~1/2px inset
  // AA ramp that overlaps the inner tessellation and has negative coverage. A
  // lone bowtie join is emitted at the end of the patch to tie the outer
  // curves together.
  outerCurves,
};

// When tessellating path spokes, we have the ability to generate the
// triangles wound in forward or reverse order. Depending on the path and the
// rendering algorithm, we will either want the triangles wound forward,
// reverse, or BOTH.
enum class ContourDirections
{
  forward,
  reverse,
  // Generate two tessellations of the contour: reverse first, then forward.
  reverseThenForward,
  // Generate two tessellations of the contour: forward first, then reverse.
  forwardThenReverse,
};
constexpr static bool ContourDirectionsAreDoubleSided(
    ContourDirections contourDirections)
{
  return contourDirections >= ContourDirections::reverseThenForward;
}

struct PatchVertex
{
  void set(
      float localSpokeID_,
      float outset_,
      float fillCoverage_,
      float params_)
  {
    localSpokeID = localSpokeID_;
    outset = outset_;
    fillCoverage = fillCoverage_;
    params = params_;
    setMirroredPosition(localSpokeID_, outset_, fillCoverage_);
  }

  // Patch vertices can have an optional, alternate position when mirrored.
  // This is so we can ensure the diagonals inside the stroke line up on both
  // versions of the patch (mirrored and not).
  void setMirroredPosition(
      float localSpokeID_,
      float outset_,
      float fillCoverage_)
  {
    mirroredSpokeID = localSpokeID_;
    mirroredOutset = outset_;
    mirroredFillCoverage = fillCoverage_;
  }

  float localSpokeID; // Which tessellation spoke within the patch this
                      // vertex attaches to.
  float outset; // Outset from the tessellated position, in the direction of
                // the normal.
  float fillCoverage; // 0..1 for the stroke. 1 all around for the triangles.
                      // (Coverage will be negated later for counterclockwise
                      // triangles.)
  int32_t params;     // "(patchSize << 2) | [flags::kStrokeVertex,
                      //                      flags::kFanVertex,
                      //                      flags::kFanMidpointVertex]"
  float mirroredSpokeID;
  float mirroredOutset;
  float mirroredFillCoverage;
  int32_t padding = 0;
};
static_assert(sizeof(PatchVertex) == sizeof(float) * 8);

// # of tessellation segments spanned by the midpoint fan patch.
constexpr static uint32_t kMidpointFanPatchSegmentSpan = 8;

// # of tessellation segments spanned by the outer cubic patch, NOT counting the
// additional bowtie-join segment (zero length, no fan triangle) that is just
// part of the AA border. Use OuterCubicPatchSegmentSpanPlusBowtie where the
// join segment is included.
constexpr static uint32_t OuterCubicPatchSegmentSpan = 16;

// Full tessellation stride of an outer cubic patch: the curve segments plus the
// trailing zero-length bowtie-join segment.
constexpr static uint32_t
    OuterCubicPatchSegmentSpanPlusBowtie = OuterCubicPatchSegmentSpan + 1;

// Define vertex and index buffers that contain all the triangles in every
// PatchType.
constexpr static uint32_t
    kMidpointFanPatchVertexCount = kMidpointFanPatchSegmentSpan *
                                       4 /*Stroke and/or AA outer ramp*/
                                   + (kMidpointFanPatchSegmentSpan +
                                      1) /*Curve fan*/
                                   + 1 /*Triangle from path midpoint*/;
constexpr static uint32_t
    kMidpointFanPatchBorderIndexCount = kMidpointFanPatchSegmentSpan *
                                        6 /*Stroke and/or AA outer ramp*/;
constexpr static uint32_t
    kMidpointFanPatchIndexCount = kMidpointFanPatchBorderIndexCount /*Stroke
                                                                       and/or AA
                                                                       outer
                                                                       ramp*/
                                  + (kMidpointFanPatchSegmentSpan - 1) *
                                        3 /*Curve fan*/
                                  + 3 /*Triangle from path midpoint*/;
constexpr static uint32_t kMidpointFanPatchBaseIndex = 0;
static_assert((kMidpointFanPatchBaseIndex * sizeof(uint16_t)) % 4 == 0);

constexpr static uint32_t
    kMidpointFanCenterAAPatchVertexCount = kMidpointFanPatchSegmentSpan * 4 *
                                               2 /*Stroke and/or AA outer ramp*/
                                           + (kMidpointFanPatchSegmentSpan +
                                              1) /*Curve fan*/
                                           + 1 /*Triangle from path midpoint*/;
constexpr static uint32_t
    kMidpointFanCenterAAPatchBorderIndexCount = kMidpointFanPatchSegmentSpan *
                                                12 /*Stroke and/or AA outer
                                                      ramp*/
    ;
constexpr static uint32_t kMidpointFanCenterAAPatchIndexCount =
    kMidpointFanCenterAAPatchBorderIndexCount /*Stroke and/or AA outer ramp*/ +
    (kMidpointFanPatchSegmentSpan - 1) * 3 /*Curve fan*/ +
    3 /*Triangle from path midpoint*/;
constexpr static uint32_t
    kMidpointFanCenterAAPatchBaseIndex = kMidpointFanPatchBaseIndex +
                                         kMidpointFanPatchIndexCount;
static_assert((kMidpointFanCenterAAPatchBaseIndex * sizeof(uint16_t)) % 4 == 0);

constexpr static uint32_t
    kOuterCurvePatchVertexCount = OuterCubicPatchSegmentSpanPlusBowtie *
                                      8 /*AA center ramp with bowtie*/
                                  +
                                  OuterCubicPatchSegmentSpanPlusBowtie /*Curve
                                                                          fan*/
    ;
constexpr static uint32_t
    kOuterCurvePatchBorderIndexCount = OuterCubicPatchSegmentSpanPlusBowtie *
                                       12 /*AA center ramp with bowtie*/;
constexpr static uint32_t
    kOuterCurvePatchIndexCount = kOuterCurvePatchBorderIndexCount /*AA center
                                                                     ramp with
                                                                     bowtie*/
                                 + (OuterCubicPatchSegmentSpan - 1) *
                                       3 /*Curve fan*/;
constexpr static uint32_t
    kOuterCurvePatchBaseIndex = kMidpointFanCenterAAPatchBaseIndex +
                                kMidpointFanCenterAAPatchIndexCount;
static_assert((kOuterCurvePatchBaseIndex * sizeof(uint16_t)) % 4 == 0);

// Repeating middle-out index pattern for depthStencil midpointFans.
constexpr static uint32_t
    DSMidpointFanFillPatchIndexCount = kMidpointFanPatchIndexCount -
                                       kMidpointFanPatchBorderIndexCount;
// A single midpointFan patch is repeated multiple times in the index buffer,
// with increasing vertex IDs.
constexpr static uint32_t DSMidpointFanFillPatchMaxReps = 4096;
// depthStencil draws may bind the index buffer at an offset rather than using
// baseIndex, and Metal's indexBufferOffset has to be a multiple of 4 bytes.
constexpr static uint32_t DSMidpointFanFillBaseIndex = math::
    round_up_to_multiple_of<4 / sizeof(uint16_t)>(
        kOuterCurvePatchBaseIndex + kOuterCurvePatchIndexCount);
// Metal's indexBufferOffset has to be a multiple of 4 bytes.
static_assert((DSMidpointFanFillBaseIndex * sizeof(uint16_t)) % 4 == 0);

// Repeating middle-out index pattern for depthStencil outerCubics.
constexpr static uint32_t
    DSOuterCubicFillPatchIndexCount = kOuterCurvePatchIndexCount -
                                      kOuterCurvePatchBorderIndexCount;
// A single outerCubic patch is repeated multiple times in the index buffer,
// with increasing vertex IDs.
constexpr static uint32_t DSOuterCubicFillPatchMaxReps = 2048;
// depthStencil draws may bind the index buffer at an offset rather than using
// baseIndex, and Metal's indexBufferOffset has to be a multiple of 4 bytes.
constexpr static uint32_t DSOuterCubicFillBaseIndex = math::
    round_up_to_multiple_of<4 / sizeof(uint16_t)>(
        DSMidpointFanFillBaseIndex +
        DSMidpointFanFillPatchMaxReps * DSMidpointFanFillPatchIndexCount);
// Metal's indexBufferOffset has to be a multiple of 4 bytes.
static_assert((DSOuterCubicFillBaseIndex * sizeof(uint16_t)) % 4 == 0);

// Repeating triangle strip index pattern for DrawType::depthStrokes.
constexpr static uint32_t
    DSStrokePatchIndexCount = kMidpointFanPatchSegmentSpan * 6 /*2 triangles*/;
constexpr static uint32_t DSStrokePatchMaxReps = 2048;
constexpr static uint32_t
    DSStrokePatchBaseIndex = DSOuterCubicFillBaseIndex +
                             DSOuterCubicFillPatchIndexCount *
                                 DSOuterCubicFillPatchMaxReps;
// Metal's indexBufferOffset has to be a multiple of 4 bytes.
static_assert((DSStrokePatchBaseIndex * sizeof(uint16_t)) % 4 == 0);

// C++ shadows of the depthStencil vertex ID constants in constants.glsl, for
// headers that can't include that file. (gpu.cpp static_asserts they match.)
constexpr static uint32_t DSMidpointFanFillPatchIdxShift = 4;
constexpr static uint32_t DSOuterCubicFillPatchIdxShift = 5;
constexpr static uint32_t DSStrokeBandShift = 5;
constexpr static uint32_t DSStrokePatchIdxShift = 7;
constexpr static int32_t DSVertexFlagsShift = 27;
constexpr static uint32_t DSVertexIdxMask = (1u << DSVertexFlagsShift) - 1;
constexpr static int32_t DSVertexFlag_OuterCubicFill = 0x1
                                                       << DSVertexFlagsShift;
constexpr static int32_t DSVertexFlag_DisableColorWrite = 0x2
                                                          << DSVertexFlagsShift;
constexpr static int32_t
    DSVertexFlag_StrokeDepthPass = DSVertexFlag_DisableColorWrite;
constexpr static int32_t DSVertexFlag_HairlineStroke = 0x4
                                                       << DSVertexFlagsShift;

constexpr static uint32_t
    kPatchVertexBufferCount = kMidpointFanPatchVertexCount +
                              kMidpointFanCenterAAPatchVertexCount +
                              kOuterCurvePatchVertexCount;

constexpr static uint32_t kPatchIndexBufferCount = DSStrokePatchBaseIndex +
                                                   DSStrokePatchIndexCount *
                                                       DSStrokePatchMaxReps;

void GeneratePatchBufferData(
    PatchVertex[kPatchVertexBufferCount],
    uint16_t indices[kPatchIndexBufferCount]);

enum class DrawType : uint8_t
{
  // Fills, strokes, feathered strokes.
  midpointFanPatches,

  // Feathered fills.
  midpointFanCenterAAPatches,

  // Just the outer curves of a path; the interior will be triangulated.
  outerCurvePatches,

  interiorTriangulation,
  featherAtlasBlit,
  imageRect,
  imageMesh,

  // depthStencil "fast" path: (almost) single pass rendering.
  stencilMidpointFanBorrowedCoverage,
  stencilMidpointFans,
  stencilMidpointFanReset,

  // Equivalent to stencilMidpointFanBorrowedCoverage + stencilMidpointFans +
  // stencilMidpointFanReset on a single pipeline, switching between them
  // with dynamic color/depth/stencil/cull state. Keeps the three passes on
  // one batch so the reorderer can still instance non-overlapping paths
  // together, while collapsing three pipeline binds into one.
  stencilDynamicMidpointFans,

  // Same as the midpoint-fan "fast" path, but submits outer-cubic patches
  // instead of midpoint-fan patches. These use the exact same depth/stencil
  // settings as their midpoint-fan counterparts; they just draw a different
  // patch of triangles. Used to fill paths via interior triangulation, whose
  // interior is smuggled via cubics (TESS_FLAG_RETROFIT_TRI_STRIP).
  stencilOuterCubicBorrowedCoverage,
  stencilOuterCubics,
  stencilOuterCubicReset,

  // The stencilDynamicMidpointFans equivalent for outer cubics: collapses
  // stencilOuterCubicBorrowedCoverage + stencilOuterCubics +
  // stencilOuterCubicReset onto a single pipeline, switching between them
  // with dynamic state. Same geometry as the outer-cubic passes above.
  stencilDynamicOuterCubics,

  // depthStencil "slow" path: stencil-then-cover.
  stencilMidpointFanWinding,
  stencilMidpointFanCover,

  // Same as the midpoint-fan "slow" path, but submits outer-cubic patches.
  stencilOuterCubicWinding,
  stencilOuterCubicCover,

  // Strokes that use the depth buffer to reject double hits.
  depthStrokes,

  // Inkbleed strokes (and/or hairlines) that use the depth buffer to work out
  // analytic coverage.
  depthAAStrokes,

  // Clear or intersect (based on DrawContents) the clip value.
  clipReset,

  // Clear/init render pass data with a fullscreen draw when we can't do it
  // with existing clear/load APIs. (e.g., for pixel local storage in buffers
  // that don't have copy/clear commands, or preserving existing color data in
  // a transient MSAA arrachment).
  renderPassInitialize,

  // Resolve render pass data (e.g., by applying the final deferred color in
  // atomic mode, or copying an offscreen attachment to the final
  // renderTarget).
  renderPassResolve,
};

// True for drawTypes that switch dynamic state on a single pipeline and issue
// multiple draws, rather than baking multiple pipelines.
constexpr static bool drawTypeHasPipelineDynamicState(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilDynamicOuterCubics:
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
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return false;
  }
  RIVE_UNREACHABLE();
}

// depthStencil draws use repeating index patterns instead of instancing, with
// runs of distinct index repetitions laid out in different regions of the
// patchIndexBuffer. (And there are no vertex attribs; the vertex shader derives
// all its attributes from gl_VertexID.)
constexpr static uint32_t dsPatchMaxReps(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
      return DSMidpointFanFillPatchMaxReps;
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
      return DSOuterCubicFillPatchMaxReps;
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return DSStrokePatchMaxReps;
    default:
      RIVE_UNREACHABLE();
  }
}

constexpr static uint32_t dsPatchIdxShift(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
      return DSMidpointFanFillPatchIdxShift;
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
      return DSOuterCubicFillPatchIdxShift;
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return DSStrokeBandShift;
    default:
      RIVE_UNREACHABLE();
  }
}

// Draws whose shader is specialized with @DS_STROKE.
constexpr static bool drawTypeIsDepthStencilStroke(DrawType drawType)
{
  switch (drawType)
  {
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
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      return false;
  }
  RIVE_UNREACHABLE();
}

// Draws that get their baseVertex indirectly via the virtual patch buffer. The
// indirection allows us to batch multiple overlapping ranges and subpass flags
// together in a single draw command.
constexpr static bool drawTypeUsesVirtualPatches(DrawType drawType)
{
  return drawTypeIsDepthStencilStroke(drawType);
}

// depthStencil draws whose analytic AA renders in two passes: depth only, then
// color.
constexpr static bool drawTypeIsDepthAAStroke(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::depthAAStrokes:
      return true;
    case DrawType::depthStrokes:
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
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::clipReset:
    case DrawType::renderPassInitialize:
    case DrawType::renderPassResolve:
      return false;
  }
  RIVE_UNREACHABLE();
}

constexpr static bool DrawTypeIsImageDraw(DrawType drawType)
{
  switch (drawType)
  {
    case DrawType::imageRect:
    case DrawType::imageMesh:
      return true;
    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::interiorTriangulation:
    case DrawType::featherAtlasBlit:
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilDynamicOuterCubics:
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
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      return false;
  }
  RIVE_UNREACHABLE();
}

// Specifies what to do with the render target at the beginning of a flush.
enum class LoadAction
{
  clear,
  preserveRenderTarget,
  dontCare,
};

// Synchronization method for pixel local storage with overlapping fragments.
enum class InterlockMode
{
  rasterOrdering,
  atomics,
  // Overrides every path's fill rule with clockwise, and implements the
  // clockwise algorithm using raster ordering hardware.
  // TODO: Once polished, this mode can be mixed into "rasterOrdering" and
  // used selectively for clockwise paths.
  clockwise,
  depthStencil,
};
constexpr static size_t INTERLOCK_MODE_COUNT = 4;
// # of bits required to contain an InterlockMode.
constexpr static size_t InterlockModeBitCount = 2;
static_assert(INTERLOCK_MODE_COUNT <= (1 << InterlockModeBitCount));
static_assert(INTERLOCK_MODE_COUNT > (1 << (InterlockModeBitCount - 1)));

// Low-level batch of scissored geometry for rendering to the offscreen atlas.
struct AtlasDrawBatch
{
  AABBu16 scissor;
  uint32_t patchCount;
  uint32_t basePatch;
};

// "Uber shader" features that can be #defined in a draw shader.
// This set is strictly limited to switches that don't *change* the behavior of
// the shader, i.e., turning them all on will enable all types Rive content, but
// simple content will still draw identically; we can turn a feature off if we
// know a batch doesn't need it for better performance.
enum class ShaderFeatures
{
  NONE = 0,

  // Whole program features.
  ENABLE_CLIPPING = 1 << 0,
  ENABLE_CLIP_RECT = 1 << 1,
  ENABLE_ADVANCED_BLEND = 1 << 2,
  ENABLE_FEATHER = 1 << 3,
  ENABLE_MODULATED_IMAGE = 1 << 4,

  // Fragment-only features.
  ENABLE_EVEN_ODD = 1 << 5,
  ENABLE_NESTED_CLIPPING = 1 << 6,
  ENABLE_HSL_BLEND_MODES = 1 << 7,
  ENABLE_DITHER = 1 << 8,
  ENABLE_ANGULAR_GRADIENT = 1 << 9,
};

constexpr static size_t ShaderFeatureCount = 10;
constexpr static ShaderFeatures
    kAllShaderFeatures = static_cast<gpu::ShaderFeatures>(
        (1 << ShaderFeatureCount) - 1);
constexpr static ShaderFeatures
    kVertexShaderFeaturesMask = ShaderFeatures::ENABLE_CLIPPING |
                                ShaderFeatures::ENABLE_CLIP_RECT |
                                ShaderFeatures::ENABLE_ADVANCED_BLEND |
                                ShaderFeatures::ENABLE_FEATHER |
                                ShaderFeatures::ENABLE_MODULATED_IMAGE;

// These shader features change the way atomic pipelines are set up (or cause
//  validation failures when enabled but not used)
constexpr static ShaderFeatures
    kExclusiveAtomicUbershaderFeaturesMask = ShaderFeatures::
        ENABLE_ADVANCED_BLEND;

constexpr static ShaderFeatures ShaderFeaturesMaskFor(
    InterlockMode interlockMode)
{
  switch (interlockMode)
  {
    case InterlockMode::rasterOrdering:
      return kAllShaderFeatures;
    case InterlockMode::atomics:
      return kAllShaderFeatures & ~(ShaderFeatures::ENABLE_NESTED_CLIPPING |
                                    ShaderFeatures::ENABLE_MODULATED_IMAGE);
    case InterlockMode::clockwise:
      return kAllShaderFeatures & ~ShaderFeatures::ENABLE_EVEN_ODD;
    case InterlockMode::depthStencil:
      return ShaderFeatures::ENABLE_CLIP_RECT |
             ShaderFeatures::ENABLE_ADVANCED_BLEND |
             ShaderFeatures::ENABLE_HSL_BLEND_MODES |
             ShaderFeatures::ENABLE_DITHER |
             ShaderFeatures::ENABLE_MODULATED_IMAGE |
             ShaderFeatures::ENABLE_ANGULAR_GRADIENT;
  }
  RIVE_UNREACHABLE();
}

// Miscellaneous switches that *do* affect the behavior of the shaders. The
// renderContext may add some of these, and a backend may also add them to a
// shader key if it wants to implement the behavior. So far these only affect
// the fragment shader.
enum class ShaderMiscFlags : uint32_t
{
  none = 0,

  // Render to a standard color attachment with pure hardware blending (no dst
  // reads or in-shader blending). The draw pipeline sets the appropriate
  // fixed-function hardware blend state.
  // NOTE: This can be a whole-flush decision (atomics, clockwise), or
  // decided per draw (depthStencil).
  fixedFunctionColorOutput = 1 << 0,

  // Override all paths' fill rules (winding or even/odd) with an experimental
  // "clockwise" fill rule, where only regions with a positive winding number
  // get filled.
  clockwiseFill = 1 << 1,

  // InterlockMode::clockwise only: This is a specialized shader that only
  // renders to the clip buffer. It doesn't output color.
  clipUpdateOnly = 1 << 2,

  // InterlockMode::clockwise only. This shader renders a pass that only
  // subtracts (counterclockwise) borrowed coverage from the coverage buffer.
  // It doesn't output color or clip.
  // If drawing interior triangulations, every fragment will be the first of
  // the path at its pixel, so it can blindly overwrite coverage without
  // reading the buffer and subtracting.
  borrowedCoveragePass = 1 << 3,

  // InterlockMode::depthStencil only. The shader determines dstColor for
  // advanced blend by fetching every sample the fragment covers and
  // averaging them.
  msaaDstRead = 1 << 4,

  // InterlockMode::atomics, DrawType::renderPassInitialize only. Also store
  // the color clear value to PLS when drawing a clear, in addition to
  // clearing the other PLS planes.
  storeColorClear = 1 << 5,

  // InterlockMode::atomics, DrawType::renderPassInitialize only. Seed the
  // color PLS plane by sampling the framebuffer contents (previously copied
  // into a dst color texture bound at IMAGE_TEXTURE_IDX). Used for
  // LoadAction::preserveRenderTarget on backends that can't directly copy
  // a texture into a storage buffer (e.g. WebGPU).
  loadColorFromDstTexture = 1 << 6,

  // InterlockMode::atomics, DrawType::renderPassInitialize only. Swizzle the
  // existing framebuffer contents from BGRA to RGBA. (For when this data had
  // to get copied from a BGRA target.)
  swizzleColorBGRAToRGBA = 1 << 7,

  // InterlockMode::atomics, DrawType::renderPassResolve only. Optimization
  // for when rendering to an offscreen texture.
  //
  // It renders the final "resolve" operation directly to the renderTarget in
  // a single pass, instead of (1) resolving the offscreen texture, and then
  // (2) copying the offscreen texture to back the renderTarget.
  coalescedResolveAndTransfer = 1 << 8,
};

constexpr static size_t ShaderMiscFlagCount = 9;
static_assert(
    static_cast<uint32_t>(ShaderMiscFlags::coalescedResolveAndTransfer) ==
    1 << (ShaderMiscFlagCount - 1));

// Since shader keys also pack the interlockMode and drawType, they don't have
// to pack the entire ShaderMiscFlags mask -- only the bits that are relevant to
// the interlockMode. This is a much smaller set than the entire enum.
constexpr static size_t ShaderMiscFlagKeyBitCount = 5;

constexpr static ShaderFeatures ShaderFeaturesMaskFor(
    DrawType drawType,
    InterlockMode interlockMode)
{
  ShaderFeatures mask = ShaderFeatures::NONE;
  switch (drawType)
  {
    case DrawType::imageRect:
    case DrawType::imageMesh:
    case DrawType::featherAtlasBlit:
      if (interlockMode != InterlockMode::atomics)
      {
        mask = ShaderFeatures::ENABLE_CLIPPING |
               ShaderFeatures::ENABLE_CLIP_RECT |
               ShaderFeatures::ENABLE_ADVANCED_BLEND |
               ShaderFeatures::ENABLE_HSL_BLEND_MODES |
               ShaderFeatures::ENABLE_DITHER;

        if (drawType != DrawType::imageMesh)
        {
          mask |= ShaderFeatures::ENABLE_ANGULAR_GRADIENT;
        }
        if (drawType == DrawType::featherAtlasBlit)
        {
          mask |= ShaderFeatures::ENABLE_MODULATED_IMAGE;
        }
        break;
      }
      // Since atomic mode has to resolve previous draws, images need to
      // consider the same shader features for path draws.
      [[fallthrough]];
    case DrawType::midpointFanPatches:
    case DrawType::midpointFanCenterAAPatches:
    case DrawType::outerCurvePatches:
    case DrawType::interiorTriangulation:
    case DrawType::stencilMidpointFanBorrowedCoverage:
    case DrawType::stencilDynamicMidpointFans:
    case DrawType::stencilDynamicOuterCubics:
    case DrawType::stencilMidpointFans:
    case DrawType::stencilMidpointFanReset:
    case DrawType::stencilMidpointFanWinding:
    case DrawType::stencilMidpointFanCover:
    case DrawType::stencilOuterCubicBorrowedCoverage:
    case DrawType::stencilOuterCubics:
    case DrawType::stencilOuterCubicReset:
    case DrawType::stencilOuterCubicWinding:
    case DrawType::stencilOuterCubicCover:
    case DrawType::depthStrokes:
    case DrawType::depthAAStrokes:
      mask = kAllShaderFeatures;
      break;
    case DrawType::clipReset:
      mask = ShaderFeatures::ENABLE_DITHER;
      break;
    case DrawType::renderPassInitialize:
      if (interlockMode == InterlockMode::atomics)
      {
        // Atomic mode initializes clipping and color (when advanced
        // blend is active).
        mask = ShaderFeatures::ENABLE_CLIPPING |
               ShaderFeatures::ENABLE_ADVANCED_BLEND |
               ShaderFeatures::ENABLE_DITHER;
      }
      else
      {
        // depthStencil mode only needs to initialize color, and only
        // when preserving the render target but using a transient MSAA
        // attachment.
        assert(interlockMode == InterlockMode::depthStencil);
        mask = ShaderFeatures::ENABLE_DITHER;
      }
      break;
    case DrawType::renderPassResolve:
      if (interlockMode == InterlockMode::atomics)
      {
        mask = kAllShaderFeatures;
      }
      else
      {
        assert(
            interlockMode == InterlockMode::rasterOrdering ||
            interlockMode == InterlockMode::depthStencil);
        mask = ShaderFeatures::ENABLE_DITHER;
      }
      break;
  }
  return mask & ShaderFeaturesMaskFor(interlockMode);
}

// Returns the flags that are valid for an ubershader version of the currently-
//  requested shader feature set. There are some shader features that change
//  how the render passes are set up in atomic mode that need to be accounted
//  for beyond just using ShaderFeaturesMaskFor.
constexpr static ShaderFeatures UbershaderFeaturesMaskFor(
    ShaderFeatures requestedFeatures,
    DrawType drawType,
    InterlockMode interlockMode,
    ShaderMiscFlags shaderMiscFlags,
    const PlatformFeatures& platformFeatures)
{
  ShaderFeatures outFeatures = ShaderFeaturesMaskFor(drawType, interlockMode);
  if (interlockMode == InterlockMode::atomics)
  {
    // Turn off the exclusive atomic features unless they're set in our
    //  requested feature flags.
    outFeatures &= (requestedFeatures | ~kExclusiveAtomicUbershaderFeaturesMask);
  }

  // Ensure that we haven't dropped features we care about somehow
  assert((requestedFeatures & outFeatures) == requestedFeatures);

  // ENABLE_CLIP_RECT shouldn't be set if we're in depthStencil mode without
  // clip plane support.
  if (interlockMode == InterlockMode::depthStencil &&
      !platformFeatures.supportsClipPlanes)
  {
    outFeatures &= ~ShaderFeatures::ENABLE_CLIP_RECT;
  }

  // Borrowed coverage and anything with fixedFunctionColorOutput cannot
  // coexist with ENABLE_ADVANCED_BLEND
  if (enums::any_flag_set(
          shaderMiscFlags,
          ShaderMiscFlags::borrowedCoveragePass |
              ShaderMiscFlags::fixedFunctionColorOutput))
  {
    outFeatures &= ~ShaderFeatures::ENABLE_ADVANCED_BLEND;
  }

  // in atomic mode, coalescedResolveAndTransfer currently implies advanced
  // blend.
  if (interlockMode == InterlockMode::atomics &&
      enums::is_flag_set(
          shaderMiscFlags,
          ShaderMiscFlags::coalescedResolveAndTransfer))
  {
    outFeatures |= ShaderFeatures::ENABLE_ADVANCED_BLEND;
  }

  return outFeatures;
}

// Returns a unique value that can be used to key a shader.
uint32_t ShaderUniqueKey(
    DrawType,
    ShaderFeatures,
    InterlockMode,
    ShaderMiscFlags);

// ShaderUniqueKey() is currently 21 bits. Be careful when adding to it because
// some backends pack their own private state into keys, and still need to fit
// in 64 bits.
constexpr static uint32_t DrawTypeKeyBitCount = 4;
constexpr static uint32_t ShaderUniqueKeyBitCount = ShaderMiscFlagKeyBitCount +
                                                    InterlockModeBitCount +
                                                    ShaderFeatureCount +
                                                    DrawTypeKeyBitCount;
static_assert(ShaderUniqueKeyBitCount == 21);

extern const char* GetShaderFeatureGLSLName(ShaderFeatures feature);

void ForEachUbershaderPermutation(
    InterlockMode,
    const PlatformFeatures&,
    const std::function<bool(DrawType, ShaderFeatures, ShaderMiscFlags)>&);

// Flags indicating the contents of a draw. These don't affect shaders, but in
// depthStencil mode they are needed to break up batching. (depthStencil needs
// different stencil/blend state, depending on the DrawContents.)
//
// These also affect the draw sort order, so we attempt associate more expensive
// shader branch misses with higher flags.
enum class DrawContents : uint16_t
{
  none = 0,
  opaquePaint = 1 << 0,
  // Put feathered fills down low because they only need to draw different
  // geometry, which isn't really a context switch at all.
  featheredFill = 1 << 1,
  stroke = 1 << 2,
  clockwiseFill = 1 << 3,
  nonZeroFill = 1 << 4,
  evenOddFill = 1 << 5,
  activeClip = 1 << 6,
  advancedBlend = 1 << 7,
  // Put clip updates last because they use an entirely different shader in
  // clockwise mode.
  clipUpdate = 1 << 8,
};

// These are the only draw contents flags that apply to the pipeline state (and
// they only matter for depthStencil)
constexpr static DrawContents
    DrawContentsForDepthStencilPipelineState = DrawContents::activeClip |
                                               DrawContents::clipUpdate |
                                               DrawContents::clockwiseFill |
                                               DrawContents::evenOddFill |
                                               DrawContents::opaquePaint;

enum class StencilType
{
  disabled,
  activeStencilClip,
  clipStroke,
  borrowedCoverage,
  forwardClippedByBackward,
  backwardTriangleCleanup,
  stencilNestedOrEvenOdd,
  evenOddDrawAndReset,
  nestedClipReset,
  clipReset,
};

constexpr uint32_t StencilTypeBitCount = 4;

struct StencilInfo
{
  StencilType stencilType;
  DrawContents drawContentsMask;
  bool areDrawContentsValid = true;
};

StencilInfo get_stencil_info(InterlockMode, DrawType, DrawContents);

// A nestedClip draw updates the clip buffer while simultaneously clipping
// against the outerClip that is currently in the clip buffer.
constexpr static gpu::DrawContents kNestedClipUpdateMask =
    (gpu::DrawContents::activeClip | gpu::DrawContents::clipUpdate);

// Types of barriers that may be required between DrawBatches.
enum class BarrierFlags : uint8_t
{
  none = 0,

  // Pixel-local dependency in the PLS planes. (Atomic mode only.) Ensure prior
  // draws complete at each pixel before beginning new ones.
  plsAtomic = 1 << 0,
  plsAtomicPreResolve = 1 << 1, // Once before the final resolve.

  // MSAA needs a special barrier (e.g., subpass transition) after manually
  // loading the render target into the transient MSAA attachment.
  msaaPostInit = 1 << 2,

  // The next DrawBatch needs to perform an advanced blend, but the current
  // hardware requires an implementation-dependent barrier before reading the
  // dstColor (pipeline barrier for input attachments, KHR blend barrier, or
  // even a full MSAA resolve & blit into a separate texture.)
  dstBlend = 1 << 3,

  // Special barrier (e.g., subpass transition) issued prior to a manual render
  // pass resolve. (Only applicable with FlushDescriptor::manuallyResolved.)
  preManualResolve = 1 << 4,

  // Only prevent future DrawBatches from being combined with the current
  // drawList. (No GPU dependencies.)
  drawBatchBreak = 1 << 5,

  // The next draw can be merged into the current DrawBatch, but only as a new
  // ElementRange. (Not by splicing elementCount/baseElement.)
  // Used for non-contiguous ranges as well as overlapping multi-pass draws,
  // which can't just splice their ranges because each range has to run all of
  // its subpasses before moving on to the next one.
  elementRangeBreak = 1 << 6,
};

// Low-level batch of geometry to submit to the GPU.
struct DrawBatch
{
  DrawBatch(
      DrawType drawType_,
      ShaderMiscFlags shaderMiscFlags_,
      DrawContents drawContents_,
      uint32_t elementCount,
      uint32_t baseElement,
      rive::BlendMode blendMode_,
      rive::ImageSampler imageSampler_,
      BarrierFlags barrierFlags_)
      : drawType(drawType_)
      , shaderMiscFlags(shaderMiscFlags_)
      , drawContents(drawContents_)
      , elementRange(elementCount, baseElement)
      , firstBlendMode(blendMode_)
      , barriers(barrierFlags_)
      , imageSampler(imageSampler_)
  {}

  const DrawType drawType;
  ShaderMiscFlags shaderMiscFlags;
  DrawContents drawContents;

  // ElementRange is the "splice axis": the range that grows when adjacent
  // batches combine. That is:
  //   * Instances for instanced draws (paths, image draws).
  //   * Vertices for non-indexed triangle runs (interiorTriangulation,
  //     featherAtlasBlit, clipReset).
  //   * For depthStencil index patterns, "Patches". (And "base" is the
  //     baseVertex.)
  //
  // In cases where we can't splice, it may still be possible to combine batches
  // by building up a list of ElementRanges instead.
  //
  // If a batch uses virtual patches, the RenderContext builds a virtual patch
  // buffer once the the drawList is complete, and rewrites the ElementRange as
  // a single run of virtual patches. (See drawTypeUsesVirtualPatches().)
  struct ElementRange
  {
    ElementRange(uint32_t count_, uint32_t base_, ElementRange* next_ = nullptr)
        : count(count_)
        , base(base_)
        , next(next_)
    {}

    uint32_t count;
    uint32_t base;
    ElementRange* next;
  };
  ElementRange elementRange;
  ElementRange* elementRangeTail = &elementRange;

  NextPtrRange<const ElementRange> elementRanges() const
  {
    return NextPtrRange<const ElementRange>(&elementRange);
  }

  // Simple getters for most draws, which only support one ElementRange.
  uint32_t elementCount() const
  {
    assert(elementRange.next == nullptr);
    return elementRange.count;
  }
  uint32_t baseElement() const
  {
    assert(elementRange.next == nullptr);
    return elementRange.base;
  }

  // Geometry parameters for indexed types (paths, including depthStencil, and
  // image draws).
  uint32_t indexCountPerInstance = 0;
  // Backends that may see Adreno should bind the index buffer at
  // "baseIndex * sizeof(uint16_t)" rather than using the draw call's
  // "baseIndex" parameter. Using baseIndex on Adreno drops the depthStencil
  // total framerate by 26%.
  uint32_t baseIndex = 0;

  rive::BlendMode firstBlendMode;
  BarrierFlags barriers; // Barriers to execute before drawing this batch.
  std::optional<AABBu16> scissorRect;

  ShaderFeatures shaderFeatures = ShaderFeatures::NONE;

  // DrawType::imageRect and DrawType::imageMesh.
  Texture* imageTexture = nullptr;
  ImageSampler imageSampler = ImageSampler::LinearClamp();

  // DrawType::imageMesh.
  RenderBuffer* vertexBuffer;
  RenderBuffer* uvBuffer;
  RenderBuffer* indexBuffer;

  // When shaders don't have a mechanism to read the framebuffer (e.g.,
  // WebGL msaa), this is a linked list of all the draws in the batch whose
  // bounding boxes needs to be blitted to the "dstRead" texture before
  // drawing.
  const Draw* dstReadList = nullptr;

  // Pointer to the next DrawBatchatch in the list that has a
  // "BarrierFlags::dstBlend" barrier.
  // When we need advanced blend but the underlying graphics API doesn't
  // support reading the framebuffer, this can be helpful for breaking up the
  // drawList into multiple render passes with framebuffer copies in between.
  const DrawBatch* nextDstBlendBarrier = nullptr;

  // Link to the next batch to render in the drawList. DrawBatch always exists
  // in a linked list.
  DrawBatch* next = nullptr;
};

// Simple gradients only have 2 texels, so we write them to mapped texture
// memory from the CPU instead of rendering them.
struct TwoTexelRamp
{
  ColorInt color0, color1;
};
static_assert(sizeof(TwoTexelRamp) == 8 * sizeof(uint8_t));

#ifdef WITH_RIVE_TOOLS

enum class SynthesizedFailureType
{
  none,
  ubershaderLoad,
  shaderCompilation,
  pipelineCreation,
};

#endif

// Detailed description of exactly how a RenderContextImpl should bind its
// buffers and draw a flush. A typical flush is done in 4 steps:
//
//  1. Render the complex gradients from the gradSpanBuffer to the gradient
//     texture (gradSpanCount, firstComplexGradSpan, complexGradRowsTop,
//     complexGradRowsHeight).
//
//  2. Transfer the simple gradient texels from the simpleColorRampsBuffer to
//     the top of the gradient texture (simpleGradTexelsWidth,
//     simpleGradTexelsHeight, simpleGradDataOffsetInBytes, tessDataHeight).
//
//  3. Render the tessellation texture from the tessSpokeSpanBuffer
//     (tessSpokeSpanCount, firstTessSpokeSpan).
//
//  4. Execute the drawList, reading from the newly rendered resource textures.
//
struct FlushDescriptor
{
  RenderTarget* renderTarget = nullptr;
  ShaderFeatures combinedShaderFeatures = ShaderFeatures::NONE;
  InterlockMode interlockMode = InterlockMode::rasterOrdering;
  uint32_t msaaSampleCount = 0; // (0 unless interlockMode is depthStencil.)
  bool enableInkbleed = false;  // (implies msaaSampleCount == 1.)

  LoadAction colorLoadAction = LoadAction::clear;
  ColorInt colorClearValue = 0; // When loadAction == LoadAction::clear.
  uint32_t coverageClearValue = 0;
  float depthClearValue = DEPTH_MIN;
  uint8_t stencilClearValue = STENCIL_CLEAR;

  IAABB renderTargetUpdateBounds; // drawBounds, or renderTargetBounds if
                                  // loadAction == LoadAction::clear.

  // If nonzero, frames are split up into virtual tiles of this size.
  //
  // As of now, each tile gets drawn in a separate render pass. The purpose of
  // these virtual tiles, for now, is to break the frame up into smaller
  // chunks so that Rive can be pre-empted by other rendering processes. This
  // is only supported on Vulkan/non-depthStencil.
  //
  // TODO: We could also explore a different type of virtual tiling that
  // reduces barriers in atomic mode, but that is not how this feature works
  // currently.
  uint32_t virtualTileWidth = 0;
  uint32_t virtualTileHeight = 0;

  // True if the drawList ends with a "renderPassResolve" draw, in which case
  // the backend may need to perform special setup for a custom resolve.
  bool manuallyResolved = false;

  // True if shaders will never read the color buffer, meaning, the render
  // pass can use a more efficient setup that renders to a standard color
  // attachment and handles all blending via built-in blend state.
  // NOTE: This may be false even if all paints use srcOver because some
  // rendering modes (e.g., rasterOrdering with evenOdd/nonZero) always read
  // the color buffer, regardless of blend mode.
  bool fixedFunctionColorOutput = false;

  // Physical size of the feather atlas texture.
  uint16_t featherAtlasTextureWidth;
  uint16_t featherAtlasTextureHeight;

  // Boundaries of the content for this specific flush within the feather
  // atlas texture.
  uint16_t featherAtlasContentWidth;
  uint16_t featherAtlasContentHeight;

#if RIVE_USE_COVERAGE_BUFFER
  // Monotonically increasing prefix that gets appended to the most
  // significant "32 - CLOCKWISE_COVERAGE_BIT_COUNT" bits of coverage buffer
  // values.
  //
  // Increasing this prefix implicitly clears the entire coverage buffer to
  // zero.
  uint32_t coverageBufferPrefix = 0;

  // We usually don't have to clear the coverage buffer because of
  // coverageBufferPrefix, but when this value is true, the entire coverage
  // buffer must be cleared to zero before rendering.
  bool needsCoverageBufferClear = false;
#endif

  size_t flushUniformDataOffsetInBytes = 0;
  uint32_t pathCount = 0;
  size_t firstPath = 0;
  uint32_t contourCount = 0;
  size_t firstContour = 0;
  uint32_t virtualPatchCount = 0;
  size_t firstVirtualPatch = 0;
  uint32_t gradSpanCount = 0;
  size_t firstGradSpan = 0;
  uint32_t tessSpokeSpanCount = 0;
  size_t firstTessSpokeSpan = 0;
  // How far each zIndex is shifted up to fill its field in the packed depth.
  uint32_t depthZIndexShift = 0;
  uint32_t gradDataHeight = 0;
  uint32_t gradTextureHeight = 0;
  uint32_t tessDataHeight = 0;
  uint32_t tessSpokeCount = 0;
  // Override path fill rules with "clockwise".
  bool clockwiseFillOverride = false;
  bool hasTriangleVertices = false;
  bool wireframe = false;
  DitherMode ditherMode;
#ifdef WITH_RIVE_TOOLS
  // Synthesize compilation failures to make sure the device handles them
  // gracefully. (e.g., by falling back on an uber shader or at least not
  // crashing.) Valid compilations may fail in the real world if the device is
  // pressed for resources or in a bad state.
  SynthesizedFailureType synthesizedFailureType = SynthesizedFailureType::none;
  // Draws as if the render target were this many times smaller, stretched over
  // the real one. (See RenderContext::FrameDescriptor.)
  float testingOnly_magnification = 1;
#endif

  // Command buffer that rendering commands will be added to.
  //  - VkCommandBuffer on Vulkan.
  //  - id<MTLCommandBuffer> on Metal.
  //  - Unused otherwise.
  void* externalCommandBuffer = nullptr;

  // List of feathered fills (if any) that must be rendered to the atlas
  // before the main render pass.
  const AtlasDrawBatch* featherAtlasFillBatches = nullptr;
  size_t featherAtlasFillBatchCount = 0;

  // List of feathered strokes (if any) that must be rendered to the atlas
  // before the main render pass.
  const AtlasDrawBatch* featherAtlasStrokeBatches = nullptr;
  size_t featherAtlasStrokeBatchCount = 0;

  // List of draws in the main render pass. These are rendered directly to the
  // renderTarget.
  const BlockAllocatedLinkedList<DrawBatch>* drawList = nullptr;
  const DrawBatch* firstDstBlendBarrier = nullptr;
};

// The render target pixels a dst read must copy for 'draw', from
// FlushDescriptor::dstReadList.
IAABB dstReadBounds(const FlushDescriptor&, const Draw*);

// Returns the area of the (potentially non-rectangular) quadrilateral that
// results from transforming the given bounds by the given matrix.
float find_transformed_area(const AABB& bounds, const Mat2D&);

// Convert a BlendMode to the tightly-packed range used by PLS shaders.
uint32_t ConvertBlendModeToPLSBlendMode(BlendMode riveMode);

// Swizzles the byte order of ColorInt to litte-endian RGBA (the order expected
// by GLSL).
RIVE_ALWAYS_INLINE uint32_t SwizzleRiveColorToRGBA(ColorInt riveColor)
{
  return (riveColor & 0xff00ff00) |
         (math::rotateleft32(riveColor, 16) & 0x00ff00ff);
}

// Swizzles the byte order of ColorInt to litte-endian RGBA (the order expected
// by GLSL), and premultiplies alpha.
uint32_t SwizzleRiveColorToRGBAPremul(ColorInt riveColor);

// Used for fields that are used to layout write-only mapped GPU memory.
// "volatile" to discourage the compiler from generating code that reads these
// values (e.g., don't let the compiler generate "x ^= x" instead of "x = 0").
// "RIVE_MAYBE_UNUSED" to suppress -Wunused-private-field.
#define WRITEONLY RIVE_MAYBE_UNUSED volatile

// Per-flush shared uniforms used by all shaders.
struct FlushUniforms
{
public:
  FlushUniforms(const FlushDescriptor&, const PlatformFeatures&);

  FlushUniforms(const FlushUniforms& other) { *this = other; }

  void operator=(const FlushUniforms& rhs)
  {
    memcpy(
        static_cast<void*>(this),
        &rhs,
        sizeof(*this) - sizeof(m_padTo256Bytes));
  }

  bool operator!=(const FlushUniforms& rhs) const
  {
    return memcmp(this, &rhs, sizeof(*this) - sizeof(m_padTo256Bytes)) != 0;
  }

private:
  class InverseViewports
  {
  public:
    InverseViewports() = default;

    InverseViewports(const FlushDescriptor&, const PlatformFeatures&);

  private:
    // [complexGradientsY, tessDataY, renderTargetX,  renderTargetY]
    WRITEONLY float m_vals[4];
  };

  WRITEONLY InverseViewports m_inverseViewports;
  WRITEONLY uint32_t m_renderTargetWidth;
  WRITEONLY uint32_t m_renderTargetHeight;
  // Only used if clears are implemented as draws.
  WRITEONLY uint32_t m_colorClearValue;
  // Only used if clears are implemented as draws.
  WRITEONLY uint32_t m_coverageClearValue;
  // drawBounds, or renderTargetBounds if there is a clear. (Used by the
  // "@RESOLVE_PLS" step in InterlockMode::atomics.)
  WRITEONLY IAABB m_renderTargetUpdateBounds;
  WRITEONLY Vec2D m_featherAtlasTextureInverseSize; // 1 / [atlasWidth,Height]
  WRITEONLY Vec2D
      m_featherAtlasContentInverseViewport; // 2 / atlasContentBounds
  // Monotonically increasing prefix that gets appended to the most
  // significant "32 - CLOCKWISE_COVERAGE_BIT_COUNT" bits of coverage buffer
  // values. Note: for simplicity, this field is always declared so this
  // structure stays aligned with the uniforms declared in flush_uniforms.glsl
  // without needing to pull in RIVE_USE_COVERAGE_BUFFER.
  WRITEONLY uint32_t m_coverageBufferPrefix;
  // GLSL doesn't appear to provide a lightweight, region-local barrier for
  // memory ordering outside of memoryBarrier*(), which have severe
  // consequences for tiling. When we are already relying on other API level
  // barriers and only need to guard against instruction reordering, we can
  // multiply by a tiny epsilon instead, and introduce artifical dependencies
  // that enforce ordering but don't actually have an effect on the final
  // outcome.
  WRITEONLY float m_epsilonForPseudoMemoryBarrier;
  // Spacing between adjacent path IDs (1 if IEEE compliant).
  WRITEONLY uint32_t m_pathIDGranularity;
  WRITEONLY float m_vertexDiscardValue;
  WRITEONLY float m_mipMapLODBias;
  WRITEONLY uint32_t m_maxPathId;
  WRITEONLY float m_ditherScale;
  WRITEONLY float m_ditherBias;
  // Amount by which to multiply a computed dither value when storing as
  // RGB10 (as opposed to writing it out to the framebuffer).
  WRITEONLY float m_ditherConversionToRGB10;
  WRITEONLY uint32_t m_wireframeEnabled; // Forces coverage to solid.
  // Whether _fragCoord.y counts from the visual bottom of the target.
  WRITEONLY uint32_t m_renderTargetBottomUp;
  // Scale and bias to get V coord of gradient from integral row value
  WRITEONLY float m_gradTextureYScale;
  WRITEONLY float m_gradTextureYBias;
  // Selects which mode the tessellator should operate in for non-feathers.
  //   0: Legacy -- tessellator outputs spokes and tangents in path space.
  //      Vertex shader transforms and figures out stroke outsets.
  //   1: Modern (depthStencil) -- tessellator transforms spokes by the
  //      viewMatrix and outputs complete stroke outsets, including for joins.
  //   1 | TESS_FLAG_DS_OUT_MSAA_BEVEL: Same as 1, but also inkbleed MSAA
  //                                    bevels by 1/2px to visually match other
  //                                    modes.
  WRITEONLY uint32_t m_tessellationMode;
  // Number of spans in the flush. Compute tessellation can have more threads
  // than spans, and the extra threads use this to skip their work.
  WRITEONLY uint32_t m_tessSpokeSpanCount;
  // Number of workgroups in each row of the compute tessellation grid. Used to
  // turn a 2D workgroup ID into a 1D index.
  WRITEONLY uint32_t m_tessWorkgroupGridWidth;
  // Number of tessellation spokes written by this flush, including padding.
  WRITEONLY uint32_t m_tessSpokeCount;
  // Number of virtual patches written by this flush.
  WRITEONLY uint32_t m_virtualPatchCount;
  // For a float32 depth buffer, coverage is bit-packed into the low N bits of
  // the mantissa. This is the bit representation of 1.0 ((1 << N) - 1).
  // (See packNormalizedDepth() in GLSL.)
  WRITEONLY uint32_t m_floatDepthFullCoverage;
  // Uniform blocks must be multiples of 256 bytes in size.
  WRITEONLY uint8_t m_padTo256Bytes[256 - 140];
};
static_assert(sizeof(FlushUniforms) == 256);

// Storage buffers are logically layed out as arrays of structs on the CPU, but
// the GPU shaders access them as arrays of basic types. We do it this way in
// order to be able to easily polyfill them with textures.
//
// This enum defines the underlying basic type that each storage buffer struct
// is layed on top of.
enum class StorageBufferStructure
{
  uint32x4,
  uint32x2,
  uint32x1,
  float32x4,
};

constexpr static uint32_t StorageBufferElementSizeInBytes(
    StorageBufferStructure bufferStructure)
{
  switch (bufferStructure)
  {
    case StorageBufferStructure::uint32x4:
      return sizeof(uint32_t) * 4;
    case StorageBufferStructure::uint32x2:
      return sizeof(uint32_t) * 2;
    case StorageBufferStructure::uint32x1:
      return sizeof(uint32_t);
    case StorageBufferStructure::float32x4:
      return sizeof(float) * 4;
  }
  RIVE_UNREACHABLE();
}

// Quick 32-bit value for paints, exactly how shaders read it from the buffers.
// Solid colors can get by entirely on this value without having to make chained
// fetches into the path buffer for extra paint data.
union ShaderPaintValue
{
  uint32_t color;                       // SOLID_COLOR_PAINT_TYPE
  float gradientAdditivenessComplement; // *_GRADIENT_PAINT_TYPE
  uint32_t shiftedClipReplacementID;    // CLIP_UPDATE_PAINT_TYPE
};
static_assert(sizeof(ShaderPaintValue) == 4);

// Per-path values that ride along per contour. (Packing per contour eliminates
// a chained, dependent fetch on pathID and improves performance.)
// NOTE: This info is currently duplicated in the ContourData and PathData
// records, to support legacy modes like atomic. In the future it will only live
// in ContourData.
struct ContourPathParams
{
  static ContourPathParams Make(
      const PathDraw&,
      uint32_t zIndex,
      InterlockMode,
      const PlatformFeatures&);

  uint32_t params = 0; // [clipID|zIndex, flags, blendMode, paintType]
  ShaderPaintValue paint = {};
  float additionalOutset = 0;
  float featherRadius = 0;
};
static_assert(sizeof(ContourPathParams) == 16);

// Defines a transform from screen space into a region of an atlas.
// The atlas may have a different scale factor than the screen.
struct AtlasTransform
{
  float scaleFactor;
  float translateX;
  float translateY;
};

#if RIVE_USE_COVERAGE_BUFFER
// Defines a sub-allocation for a path's coverage data within the
// renderContext's coverage buffer.
struct CoverageBufferRange
{
  // Index of the first pixel of this allocation within the coverage buffer.
  // Must be a multiple of 32*32.
  uint32_t offset;
  // Line width in pixels of the image in this coverage allocation.
  // Must be a multiple of 32.
  uint32_t pitch;
  // Offset from screen space to image coords within the coverage allocation.
  float offsetX;
  float offsetY;
};
#endif

// High level structure of the "path" storage buffer. Each path has a unique
// data record on the GPU that is accessed from the vertex shader.
struct PathData
{
public:
  constexpr static StorageBufferStructure
      kBufferStructure = StorageBufferStructure::uint32x4;

  PathData(
      const PathDraw&,
      const ContourPathParams&,
      const PlatformFeatures&,
      GradTextureLayout,
      const RenderTarget*);

  // clearColor pseudo-path (pathID 0 in atomic mode). The shader only reads the
  // paint, so most of the record stays uninitialized.
  explicit PathData(ColorInt clearColor);

private:
  // First & second uint32x4s.
  WRITEONLY float m_matrix[6];
  // NOTE: We don't store a literal ContourPathParams here so legacy modes get
  // more efficient fetching. Eventually, ContourPathParams will not exist in
  // this struct at all.
  WRITEONLY uint32_t m_params; // ContourPathParams::params.
  WRITEONLY uint32_t m_shaderPaintValue;

#if RIVE_USE_COVERAGE_BUFFER
  // Third uint32x4. Only loaded for @FEATHER_ATLAS_BLIT or by draws that use
  // the coverage buffer.
  union
  {
    WRITEONLY AtlasTransform m_featherAtlasTransform;
    WRITEONLY CoverageBufferRange m_coverageBufferRange;
  };
#else
  // Third uint32x4. Only loaded for @FEATHER_ATLAS_BLIT.
  WRITEONLY AtlasTransform m_featherAtlasTransform;
  WRITEONLY float m_featherAtlasTransformPadding;
#endif

  // Paint data, starting at the fourth uint32x4.
  WRITEONLY float m_paintMatrix[6]; // Maps _fragCoord to paint coordinates.
  WRITEONLY float m_gradTextureX;   // Paintype::*Gradient, negative for a
                                    // complex gradient
  WRITEONLY float m_gradTextureY;   // Paintype::*Gradient
  WRITEONLY float m_clipRectInverseMatrix[6]; // Maps _fragCoord to normalized
                                              // clipRect coords.
  WRITEONLY Vec2D m_inverseFwidth;  // -1 / fwidth(matrix * _fragCoord) -- for
                                    // antialiasing.
  WRITEONLY float m_imageMatrix[6]; // Maps _fragCoord to image coordinates.
  WRITEONLY float m_imageTextureLOD;

  // Padding out to a whole uint32x4.
  WRITEONLY float m_padding[1];
};
static_assert(
    sizeof(PathData) %
        StorageBufferElementSizeInBytes(PathData::kBufferStructure) ==
    0);
// PathData doesn't have to divide into 256 in order to align flush boundaries
// on 256 bytes (as required by buffer binding offsets). If it's 144 bytes,
// we can align at 16 * 144 == 9 * 256 bytes.
constexpr static size_t kPathBufferAlignmentInElements = 256 /
                                                         std::gcd<size_t>(
                                                             256,
                                                             sizeof(PathData));
static_assert(kPathBufferAlignmentInElements * sizeof(PathData) % 256 == 0);

// High level structure of the "contour" storage buffer. Each contour of every
// path has a data record describing its info.
struct ContourData
{
public:
  constexpr static StorageBufferStructure
      kBufferStructure = StorageBufferStructure::uint32x4;

  // Mirrors of CONTOUR_PATH_ID_MASK, CONTOUR_FLAG_CLOSED,
  // CONTOUR_FLAG_STROKE, CONTOUR_FLAG_HAS_OUTSET_OR_FEATHER, and
  // CONTOUR_INKBLEED_COMPLEMENT_SHIFT from constants.glsl.
  constexpr static uint32_t PathIDMask = 0xffff;
  constexpr static uint32_t FlagClosed = 1u << 16;
  constexpr static uint32_t FlagStroke = 1u << 17;
  constexpr static uint32_t FlagHasOutsetOrFeather = 1u << 18;
  constexpr static uint32_t InkbleedComplementShift = 24;

  ContourData(
      Vec2D midpoint,
      uint32_t pathID,
      bool closed,
      bool isStroke,
      uint8_t inkbleedComplement,
      uint32_t spokeIndex0,
      const ContourPathParams& pathParams = {})
      : m_midpoint(midpoint)
      , m_pathIDAndFlags([&]() {
        uint32_t pathIDAndFlags = pathID;
        if (closed)
          pathIDAndFlags |= FlagClosed;
        if (isStroke)
          pathIDAndFlags |= FlagStroke;
        if (pathParams.additionalOutset != 0 || pathParams.featherRadius != 0)
          pathIDAndFlags |= FlagHasOutsetOrFeather;
        pathIDAndFlags |= static_cast<uint32_t>(inkbleedComplement)
                          << InkbleedComplementShift;
        return pathIDAndFlags;
      }())
      , m_spokeIndex0(spokeIndex0)
      , m_pathParams(pathParams)
  {
    assert(pathID <= PathIDMask);
  }

private:
  // First uint4.
  //
  // Holds different values depending on what's being drawn:
  //   - Fills: midpoint of all segment endpoints (transformed to screen space
  //     in depthStencil)
  //   - Legacy strokes: [unused, strokeRadius]
  //   - depthStencil strokes: [1/matrixMaxScale, strokeRadius * matrixMaxScale]
  WRITEONLY Vec2D m_midpoint;
  // [inkbleedComplement (8 bits) | unused (5 bits) | outset/feather | stroke |
  //  closed | pathID (16 bits)].
  // (See CONTOUR_PATH_ID_MASK and CONTOUR_FLAG_*.)
  WRITEONLY uint32_t m_pathIDAndFlags;
  // Indexes the tessellation texture and has a different meaning depending on
  // interlockMode:
  //   - non-depthStencil: Index of the contour's logical spoke zero. If the
  //     contour is mirrored, this will be the final spoke in memory rather than
  //     the first.
  //   - depthStencil: Index of the first spoke in tessellation memory that
  //     belongs to the contour, regardless of whether the contour is mirrored.
  WRITEONLY uint32_t m_spokeIndex0;

  // Second uint4: the path's ContourPathParams, so the contour's readers don't
  // have to follow the pathID.
  WRITEONLY ContourPathParams m_pathParams;
};
static_assert(
    sizeof(ContourData) ==
    StorageBufferElementSizeInBytes(ContourData::kBufferStructure) * 2);
static_assert(256 % sizeof(ContourData) == 0);
constexpr static size_t kContourBufferAlignmentInElements = 256 /
                                                            sizeof(ContourData);

// Structure of the "virtualPatch" storage buffer. For draws that get their
// baseVertex indirectly. See drawTypeUsesVirtualPatches().
struct VirtualPatchData
{
public:
  constexpr static StorageBufferStructure
      kBufferStructure = StorageBufferStructure::uint32x1;

  explicit VirtualPatchData(uint32_t baseVertex_) : baseVertex(baseVertex_) {}

  // The real patch's baseVertex, which also includes vertex flags.
  WRITEONLY uint32_t baseVertex;
};
static_assert(
    sizeof(VirtualPatchData) ==
    StorageBufferElementSizeInBytes(VirtualPatchData::kBufferStructure));
static_assert(256 % sizeof(VirtualPatchData) == 0);
constexpr static size_t
    VirtualPatchBufferAlignmentInElements = 256 / sizeof(VirtualPatchData);

// Per-vertex data for shaders that draw triangles.
struct TriangleVertex
{
public:
  TriangleVertex() = default;
  TriangleVertex(Vec2D point, int16_t weight, uint16_t pathID)
      : m_point(point)
      , m_weight_pathID((static_cast<int32_t>(weight) << 16) | pathID)
  {}

#ifdef TESTING
  Vec2D testing_point() const { return {m_point.x, m_point.y}; }
  int32_t testing_weight_pathID() const { return m_weight_pathID; }
#endif

private:
  WRITEONLY Vec2D m_point;
  WRITEONLY int32_t m_weight_pathID; // [(weight << 16 | pathID]
};
static_assert(sizeof(TriangleVertex) == sizeof(float) * 3);

// Mali shades vertices in index aligned groups of this size, loads included, so
// a draw also runs up to 3 vertices on either side of its range.
constexpr static size_t kTriangleVertexGroupSize = 4;

enum class BoundVertexInstanceType
{
  none,
  imageRect,
  imageMesh,
};

// TODO: This was intentionally made identical to the VertexFormat enum in Ore,
// and they could/should be merged.
enum class VertexElementFormat : uint8_t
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

// NOTE: This would ideally contain the semantic names that D3D wants as well
// (like "GLSL_a_imageDrawViewMatrix"), but we don't want to include that
// generated header here, and having the attributes be constexpr is really
// convenient (and is taken advantage of in the Vulkan renderer), so for now,
// the D3Ds have to handle the semantic themselves.
struct VertexAttribute
{
  VertexElementFormat format;
  uint32_t attributeIndex;
  uint32_t byteOffset;
  const char* semanticName;
};

// Per-draw instanced attributes used by imageMeshes and imageRects.
class ImageDrawInstanceBase
{
public:
  static constexpr size_t FirstAttribIdx = 2;
  static constexpr size_t AttributeCount = 7;
  static constexpr size_t LastAttribIdx = FirstAttribIdx + AttributeCount - 1;

  static const std::array<VertexAttribute, AttributeCount>& getAttributes();

  ImageDrawInstanceBase() = default;

  ImageDrawInstanceBase(
      const Mat2D&,
      ColorInt color,
      const ClipRectInverseMatrix*,
      uint32_t clipID,
      BlendMode,
      uint32_t zIndex,
      float additiveness);

private:
  WRITEONLY float m_viewMatrix[4];
  WRITEONLY float m_clipRectInverseMatrix[4];

  WRITEONLY float m_translate[2];
  WRITEONLY float m_clipRectInverseTranslate[2];

  WRITEONLY uint32_t m_modulatedColor;
  WRITEONLY uint32_t m_clipID;
  WRITEONLY uint32_t m_blendMode;
  WRITEONLY uint32_t m_zIndex;
};

class ImageRectInstance
{
public:
  constexpr static size_t
      FirstAttribIdx = ImageDrawInstanceBase::FirstAttribIdx;
  static constexpr size_t AttributeCount = 11;
  static constexpr size_t LastAttribIdx = FirstAttribIdx + AttributeCount - 1;

  static const std::array<VertexAttribute, AttributeCount>& getAttributes();

  ImageRectInstance() = default;

  ImageRectInstance(
      const Mat2D&,
      ColorInt color,
      const ClipRectInverseMatrix*,
      uint32_t clipID,
      BlendMode,
      uint32_t zIndex,
      const Mat2D& imageMatrix,
      const Mat2D& gradientMatrix,
      uint32_t gradientType,
      int32_t gradTextureX, // sign used to indicate complex gradient
      uint32_t gradTextureY,
      float additiveness);

private:
  ImageDrawInstanceBase m_commons;
  WRITEONLY float m_imageMatrix[4];
  WRITEONLY float m_gradientMatrix[4];
  WRITEONLY float m_imageTranslate[2];
  WRITEONLY float m_gradientTranslate[2];
  WRITEONLY float m_gradTextureX;
  WRITEONLY float m_gradTextureY;
  WRITEONLY uint32_t m_gradientType;
  WRITEONLY float m_padding;
};

class ImageMeshInstance
{
public:
  constexpr static size_t
      FirstAttribIdx = ImageDrawInstanceBase::FirstAttribIdx;
  static constexpr size_t AttributeCount = 8;
  static constexpr size_t LastAttribIdx = FirstAttribIdx + AttributeCount - 1;

  static const std::array<VertexAttribute, AttributeCount>& getAttributes();

  ImageMeshInstance() = default;

  ImageMeshInstance(
      const Mat2D&,
      ColorInt modulatedColor,
      const ClipRectInverseMatrix*,
      uint32_t clipID,
      BlendMode,
      uint32_t zIndex,
      float additiveness,
      Vec2D uvTranslate,
      Vec2D uvScale);

private:
  ImageDrawInstanceBase m_commons;

  // Packed: uvTranslate (x,y), uvScale (x,y)
  WRITEONLY float m_uvTransform[4];
};

#undef WRITEONLY

constexpr size_t
    MaxVertexAttributeCount = std::max(
                                  ImageMeshInstance::LastAttribIdx,
                                  ImageRectInstance::LastAttribIdx) +
                              1;
constexpr size_t
    MaxImageDrawInstanceAttributeCount = MaxVertexAttributeCount -
                                         ImageDrawInstanceBase::FirstAttribIdx;

// The maximum number of storage buffers we will ever use in a vertex or
// fragment shader (path, contour, virtualPatch).
constexpr static size_t kMaxStorageBuffers = 3;

// The tallest texture we polyfill a storage buffer with: the minimum required
// GL_MAX_TEXTURE_SIZE. A single flush never uploads more rows than this.
// (static_asserted based on tessellation texture limits.)
constexpr static uint32_t MaxStorageTextureHeight = 2048;

// Mirrors STORAGE_TEXTURE_WIDTH from constants.glsl.
constexpr static uint32_t StorageTextureWidth = 2048;

// Rows of StorageTextureWidth needed to hold elementCount elements.
constexpr uint32_t storageTextureHeight(size_t elementCount)
{
  return static_cast<uint32_t>(
      (elementCount + StorageTextureWidth - 1) / StorageTextureWidth);
}

// If the backend doesn't support "kMaxStorageBuffers" in a shader, we polyfill
// with textures. This function returns the dimensions to use for these
// textures.
std::tuple<uint32_t, uint32_t> storageTextureSize(
    size_t bufferSizeInBytes,
    StorageBufferStructure);

// Like storageTextureSize(), but for allocating the texture that services an
// entire buffer ring. The ring is sized for the whole frame (plus room to
// grow), which can be more than one flush ever uploads, so this caps the height
// at MaxStorageTextureHeight.
std::tuple<uint32_t, uint32_t> storageTextureAllocationSize(
    size_t capacityInBytes,
    StorageBufferStructure);

// If the backend doesn't support "kMaxStorageBuffers" in a shader, we polyfill
// with textures. The polyfill texture needs to be updated in entire rows at a
// time, meaning, its transfer buffer might need to be larger than requested.
// This function returns a size that is large enough to service a worst-case
// texture update.
size_t storageTextureBufferSize(
    size_t bufferSizeInBytes,
    StorageBufferStructure);

// Should the triangulator emit triangles with negative winding, positive
// winding, or both?
enum class WindingFaces
{
  none = 0,
  negative = 1 << 0,
  positive = 1 << 1,
  all = negative | positive,
};

// Represents a block of mapped GPU memory. Since it can be extremely expensive
// to read mapped memory, we use this class to enforce the write-only nature of
// this memory.
template <typename T> class WriteOnlyMappedMemory
{
  // Since this class represents mapped data structures being uploaded directly
  // to the GPU, they are obviously just data and cannot run destructors.
  // (We can't assert trivially copyable as well because the volatile qualifiers
  // are successfully doing their job and making the data feel as "write-only"
  // as possible.)
  static_assert(std::is_trivially_destructible_v<T>);

public:
  WriteOnlyMappedMemory() { reset(); }
  WriteOnlyMappedMemory(T* ptr, size_t elementCount)
  {
    reset(ptr, elementCount);
  }

  void reset() { reset(nullptr, 0); }

  void reset(T* ptr, size_t elementCount)
  {
    m_mappedMemory = ptr;
    m_nextMappedItem = ptr;
    m_mappingEnd = ptr + elementCount;
  }

  using MapResourceBufferFn =
      void* (RenderContextImpl::*)(size_t mapSizeInBytes);
  [[nodiscard]] bool mapElements(
      RenderContextImpl* impl,
      MapResourceBufferFn mapFn,
      size_t elementCount)
  {
    assert(m_mappedMemory == nullptr);
    void* ptr = (impl->*mapFn)(elementCount * sizeof(T));
    if (ptr == nullptr)
    {
      return false;
    }

    reset(reinterpret_cast<T*>(ptr), elementCount);
    return true;
  }

  using UnmapResourceBufferFn =
      void (RenderContextImpl::*)(size_t mapSizeInBytes);
  void unmapElements(
      RenderContextImpl* impl,
      UnmapResourceBufferFn unmapFn,
      size_t elementCount)
  {
    if (m_mappedMemory != nullptr)
    {
      assert(m_mappingEnd - m_mappedMemory == elementCount);
      (impl->*unmapFn)(elementCount * sizeof(T));
      reset();
    }
  }

  operator bool() const { return m_mappedMemory; }

  // How many bytes have been written to the buffer?
  size_t bytesWritten() const
  {
    return reinterpret_cast<uintptr_t>(m_nextMappedItem) -
           reinterpret_cast<uintptr_t>(m_mappedMemory);
  }

  size_t elementsWritten() const { return bytesWritten() / sizeof(T); }

  // Is there room to push() itemCount items to the buffer?
  bool hasRoomFor(size_t itemCount)
  {
    return m_nextMappedItem + itemCount <= m_mappingEnd;
  }

  // Append and write a new item to the buffer. In order to enforce the
  // write-only requirement of a mapped buffer, these methods do not return
  // any pointers to the client.
  template <typename... Args>
  RIVE_ALWAYS_INLINE void emplace_back(Args&&... args)
  {
    new (&push()) T(std::forward<Args>(args)...);
  }
  template <typename... Args> RIVE_ALWAYS_INLINE void set_back(Args&&... args)
  {
    push().set(std::forward<Args>(args)...);
  }
  void push_back_n(const T* values, size_t count)
  {
    T* dst = push(count);
    if (values != nullptr)
    {
      memcpy(static_cast<void*>(dst), values, count * sizeof(T));
    }
  }
  void skip_back() { push(); }
  // Writes an item into a slot that was already reserved (e.g., by
  // push_back_n(nullptr, ...)).
  template <typename... Args>
  RIVE_ALWAYS_INLINE void emplace_at(size_t index, Args&&... args)
  {
    assert(m_mappedMemory + index < m_nextMappedItem);
    new (m_mappedMemory + index) T(std::forward<Args>(args)...);
  }
  void zero_unwritten()
  {
    memset(
        static_cast<void*>(m_nextMappedItem),
        0,
        (m_mappingEnd - m_nextMappedItem) * sizeof(T));
  }

private:
  RIVE_ALWAYS_INLINE T& push()
  {
    assert(hasRoomFor(1));
    return *m_nextMappedItem++;
  }
  RIVE_ALWAYS_INLINE T* push(size_t count)
  {
    assert(hasRoomFor(count));
    T* ret = m_nextMappedItem;
    m_nextMappedItem += count;
    return ret;
  }

  T* m_mappedMemory;
  T* m_nextMappedItem;
  const T* m_mappingEnd;
};

// Utility for tracking booleans that may be unknown (e.g., lazily computed
// values, GL state, etc.)
enum class TriState
{
  no,
  yes,
  unknown
};

enum class StencilOp : uint8_t
{
  keep,
  replace,
  zero,
  decrClamp,
  incrWrap,
  decrWrap
};

enum class StencilCompareOp : uint8_t
{
  less,
  equal,
  lessOrEqual,
  notEqual,
  always,
};

struct StencilFaceOps
{
  StencilOp stencilFailOp = StencilOp::keep;
  StencilOp depthFailOp = StencilOp::keep;
  StencilOp depthStencilPassOp = StencilOp::keep;
  StencilCompareOp compareOp = StencilCompareOp::always;
};

enum class CullFace : uint8_t
{
  none,
  clockwise,
  counterclockwise,
};

constexpr uint32_t CullFaceBitCount = 2;

// Blend equation to select for the fixed-function GPU pipeline (not our own
// in-shader blending). For now, the backend is free to decide whether it will
// use premultiplied alpha or not.
enum class BlendEquation : uint8_t
{
  // Hardware blend is disabled.
  none = 0,

  // Core hardware blend equations supported on all platforms.
  srcOver = static_cast<int>(rive::BlendMode::srcOver),
  plus = srcOver + 1,
  min = srcOver + 2,
  max = srcOver + 3,

  // "Advanced" hardware blend equations.
  // PlatformFeatures::supportsKHRBlendEquations is required.
  screen = static_cast<int>(rive::BlendMode::screen),
  overlay = static_cast<int>(rive::BlendMode::overlay),
  darken = static_cast<int>(rive::BlendMode::darken),
  lighten = static_cast<int>(rive::BlendMode::lighten),
  colorDodge = static_cast<int>(rive::BlendMode::colorDodge),
  colorBurn = static_cast<int>(rive::BlendMode::colorBurn),
  hardLight = static_cast<int>(rive::BlendMode::hardLight),
  softLight = static_cast<int>(rive::BlendMode::softLight),
  difference = static_cast<int>(rive::BlendMode::difference),
  exclusion = static_cast<int>(rive::BlendMode::exclusion),
  multiply = static_cast<int>(rive::BlendMode::multiply),
  hue = static_cast<int>(rive::BlendMode::hue),
  saturation = static_cast<int>(rive::BlendMode::saturation),
  color = static_cast<int>(rive::BlendMode::color),
  luminosity = static_cast<int>(rive::BlendMode::luminosity),
};

struct DepthState
{
  bool depthTestEnabled;
  bool depthWriteEnabled;
};

DepthState get_depth_state(
    InterlockMode interlockMode,
    DrawType drawType,
    DrawContents drawContents);

CullFace get_cull_face(DrawType drawType);
bool get_color_write_enable(
    DrawType drawType,
    InterlockMode interlockMode,
    ShaderMiscFlags shaderMiscFlags,
    bool fixedFunctionColorOutput,
    DrawContents drawContents);

// Common pipeline state that applies to every Rive draw and every backend.
struct PipelineState
{
  // Depth.
  bool depthTestEnabled = false;
  bool depthWriteEnabled = true;

  // Stencil.
  bool stencilTestEnabled = false;
  uint8_t stencilCompareMask = 0xff;
  uint8_t stencilWriteMask = 0xff;
  uint8_t stencilReference = 0;
  StencilFaceOps stencilFrontOps;
  StencilFaceOps stencilBackOps;
  bool stencilDoubleSided = false; // Use stencilFrontOps for both faces?

  CullFace cullFace = CullFace::none;
  BlendEquation blendEquation = BlendEquation::none;
  bool colorWriteEnabled = true;
};

// Returns a unique value that can be used to key a whole pipeline.
uint64_t getPipelineUniqueKey(
    DrawType,
    ShaderFeatures,
    InterlockMode,
    ShaderMiscFlags,
    DrawContents,
    bool fixedFunctionColorOutput,
    rive::BlendMode,
    const PlatformFeatures&);

// getPipelineUniqueKey() is currently 40 bits. Be careful when adding to it
// because some backends pack their own private state into keys, and still need
// to fit in 64 bits.
constexpr static uint32_t
    PipelineUniqueKeyBitCount = ShaderUniqueKeyBitCount +
                                math::count_set_bits(uint32_t(
                                    DrawContentsForDepthStencilPipelineState)) +
                                BLEND_MODE_BIT_COUNT + StencilTypeBitCount +
                                3 /*colorWrite, depthTest, depthWrite*/ +
                                CullFaceBitCount;
static_assert(PipelineUniqueKeyBitCount == 40);

PipelineState get_pipeline_state(
    DrawType,
    InterlockMode,
    ShaderMiscFlags,
    DrawContents,
    bool fixedFunctionColorOutput,
    rive::BlendMode,
    const PlatformFeatures&);

void get_pipeline_state(
    const DrawBatch&,
    const FlushDescriptor&,
    const PlatformFeatures&,
    PipelineState*);

// Ordered list of PipelineStates for each pass that a dynamic-state fill draws.
// (stencilDynamicMidpointFans or stencilDynamicOuterCubics.)
class DSDynamicFillPipelineStates
{
public:
  constexpr static DrawType PassDrawTypes[] = {
      // The outer-cubic passes use identical state to their midpoint-fan
      // counterparts, so both are driven from the midpoint-fan types.
      DrawType::stencilMidpointFanBorrowedCoverage,
      DrawType::stencilMidpointFans,
      DrawType::stencilMidpointFanReset,
  };
  constexpr static size_t PassCount = std::size(PassDrawTypes);

  DSDynamicFillPipelineStates(
      const FlushDescriptor&,
      const DrawBatch&,
      ShaderMiscFlags,
      const PlatformFeatures&);

  const PipelineState& operator[](size_t i) const { return m_states[i]; }
  const PipelineState* begin() const { return m_states; }
  const PipelineState* end() const { return m_states + PassCount; }

private:
  PipelineState m_states[PassCount];
};

// Default PipelineState values as specified in OpenGL.
constexpr static PipelineState GL_DEFAULT_PIPELINE_STATE = {};

// Helper to create PipelineState with no depth/stencil and custom blend/cull.
constexpr inline PipelineState make_flat_pipeline_state(
    CullFace cull,
    BlendEquation blend)
{
  PipelineState s{};
  s.depthTestEnabled = false;
  s.depthWriteEnabled = false;
  s.stencilTestEnabled = false;
  s.stencilWriteMask = 0;
  s.cullFace = cull;
  s.blendEquation = blend;
  s.colorWriteEnabled = true;
  return s;
}

constexpr static PipelineState
    COLOR_ONLY_PIPELINE_STATE = make_flat_pipeline_state(
        CullFace::none,
        BlendEquation::none);

constexpr static PipelineState
    FEATHER_ATLAS_FILL_PIPELINE_STATE = make_flat_pipeline_state(
        CullFace::none,
        BlendEquation::plus);

constexpr static PipelineState
    FEATHER_ATLAS_STROKE_PIPELINE_STATE = make_flat_pipeline_state(
        CullFace::counterclockwise,
        BlendEquation::max);

float4 cast_f16_to_f32(uint16x4 x);
uint16x4 cast_f32_to_f16(float4);

// These tables integrate the gaussian function, and its inverse, covering a
// spread of -GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS to
// +GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS.
constexpr static uint32_t GAUSSIAN_TABLE_SIZE = 512;
extern const uint16_t g_gaussianIntegralTableF16[GAUSSIAN_TABLE_SIZE];
extern const uint16_t g_inverseGaussianIntegralTableF16[GAUSSIAN_TABLE_SIZE];

// Code to generate g_gaussianIntegralTableF16 and
// g_inverseGaussianIntegralTableF32. This is left in the codebase but #ifdef'd
// out in case we ever want to change any parameters of the built-in tables.
#ifdef RIVE_GENERATE_FEATHER_LUT
void generate_gausian_integral_table(float (&)[GAUSSIAN_TABLE_SIZE]);
void generate_inverse_gausian_integral_table(float (&)[GAUSSIAN_TABLE_SIZE]);
#endif

// Get the paint matrix and gradient texture horizontal span for a given
// gradient.
void getGradientMatrixAndCoord(
    const Gradient*,
    ColorRampLocation,
    GradTextureLayout,
    const Mat2D& inverseGradientTransform,
    const Mat2D& viewMatrix,
    const RenderTarget*,
    const PlatformFeatures&,
    Mat2D& paintMatrixOut,
    int32_t& gradXOut,
    uint32_t& gradYOut);

float featherRadiusFromFeather(float feather);

} // namespace rive::gpu
