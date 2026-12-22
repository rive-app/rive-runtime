/*
 * Copyright 2022 Rive
 */

#define TESS_TEXTURE_WIDTH float(2048)
#define TESS_TEXTURE_WIDTH_LOG2 11

#define TESS_WORKGROUP_SIZE 64

// Values for @TESS_SPOKE_SOURCE:
// - TESS_SPOKE_SOURCE_TEXTURE: tessellation spokes are stored in a texture
//   filled out by the raster tessellation pipeline.
// - TESS_SPOKE_SOURCE_BUFFER: tessellation spokes are stored in a buffer
//   filled out by the compute tessellation pipeline.
#define TESS_SPOKE_SOURCE_TEXTURE 0
#define TESS_SPOKE_SOURCE_BUFFER 1

// TessSpokePlacement::NoSpokes. Marks a missing side of a span when
// tessellating to a buffer.
#define TESS_PLACEMENT_NO_SPOKES 0xffffffffu

// # of tessellation segments spanned by each patch type. Kept in sync with
// gpu::kMidpointFanPatchSegmentSpan and gpu::OuterCubicPatchSegmentSpan (see
// the static_asserts in gpu.cpp).
#define MIDPOINT_FAN_PATCH_SEGMENT_SPAN 8u
#define OUTER_CUBIC_PATCH_SEGMENT_SPAN 16u
// An outer cubic's tessellation stride also covers its trailing zero-length
// bowtie-join segment. (gpu::OuterCubicPatchSegmentSpanPlusBowtie.)
#define OUTER_CUBIC_PATCH_SEGMENT_SPAN_PLUS_BOWTIE                             \
  (OUTER_CUBIC_PATCH_SEGMENT_SPAN + 1u)

// depthStencil draws use repeating index patterns instead of instancing.
// Vertex IDs are bit-packed, with the patch idx above the patch-local vertex
// idx, specifically so the shader can decode gl_VertexID without divmods.
// (Integer division costs 10% total framerate on PowerVR and 3% on Adreno.)
// NOTE: The patches don't actually have pow2 numbers of vertices; the index
// buffers just never reference the unused local vertex IDs at the end of each
// patch.
#define DS_MIDPOINT_FAN_PATCH_IDX_SHIFT 4
#define DS_OUTER_CUBIC_PATCH_IDX_SHIFT 5
#define DS_FILL_PATCH_IDX_SHIFT(IS_OUTER_CUBIC)                                \
  ((IS_OUTER_CUBIC) ? DS_OUTER_CUBIC_PATCH_IDX_SHIFT                           \
                    : DS_MIDPOINT_FAN_PATCH_IDX_SHIFT)
// Strokes are triangle strips with 2 horizontal lanes of vertices (top/bottom).
#define DS_STROKE_SPOKE_SHIFT 1
// Inkbleed polar strokes are composed of 3 separate bands (top AA, solid body,
// bottom AA).
#define DS_STROKE_BAND_SHIFT 5
#define DS_VIRTUAL_STROKE_PATCH_IDX_SHIFT DS_STROKE_BAND_SHIFT
#define DS_STROKE_PATCH_IDX_SHIFT 7

// One vertex of the midpointFan pattern is reserved for the contour's midpoint
// rather than tessellation points.
#define DS_MIDPOINT_VERTEX_IDX (int(MIDPOINT_FAN_PATCH_SEGMENT_SPAN) + 1)

// depthStencil draws encode some attributes as flags on gl_VertexID, in order
// to avoid input attribs.
// NOTE: vertexIDs are 16-bit in the index buffer, but they get offset per draw
// by the patch idx. So these flags have to live above the largest packed
// vertex ID (virtual stroke IDs at the max tessellation size: 5 per patch).
// Hence a shift of 27 and not 16.
#define VERTEX_FLAGS_SHIFT 27
#define VERTEX_FLAG_OUTER_CUBIC_FILL (0x1 << VERTEX_FLAGS_SHIFT)
#define VERTEX_FLAG_DISABLE_COLOR_WRITE (0x2 << VERTEX_FLAGS_SHIFT)
// depthAAstrokes render in two passes: a depth-only pass followed by color.
// We select the pass by vertex flags rather than pipeline state. (Every stroke
// depth pass also disables color, so it aliases the color-write disable bit.
// Conversely, a stroke with color writes disabled, e.g. a clip update, runs all
// of its passes as depth passes.)
#define VERTEX_FLAG_STROKE_DEPTH_PASS VERTEX_FLAG_DISABLE_COLOR_WRITE
#define VERTEX_FLAG_HAIRLINE_STROKE (0x4 << VERTEX_FLAGS_SHIFT)

#define GRAD_TEXTURE_WIDTH float(512)
#define GRAD_TEXTURE_INVERSE_WIDTH float(0.001953125)

// Number of standard deviations on either side of the middle of the feather
// texture. The gaussian integral texture integrates the normal distribution
// from -GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS to +GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS
// in the domain x=0..1.
#define GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS float(3)

// Indices of function tables in the gaussian integral texture1d array.
// NOTE: This will be a texture2d if texture1d isn't supported.
#define FEATHER_FUNCTION_ARRAY_INDEX 0
#define FEATHER_INVERSE_FUNCTION_ARRAY_INDEX 1
#define GAUSSIAN_INTEGRAL_TEXTURE_1D_ARRAY_LENGTH 2

// Number of additional tessellation "helper" spokes that need to be allocated
// for a feather join.
#define FEATHER_JOIN_HELPER_SPOKE_COUNT 3u

// Amount to increase "joinSegmentCount" in a feather join so the number of
// literal spokes allocated increases by FEATHER_JOIN_HELPER_SPOKE_COUNT.
#define FEATHER_JOIN_HELPER_SEGMENT_COUNT (FEATHER_JOIN_HELPER_SPOKE_COUNT + 1u)

// Feather joins are split into a backward and forward section. Both sections
// need at least one segment, thus a minimum of 2 (plus helper spokes).
#define FEATHER_JOIN_MIN_SEGMENT_COUNT (2u + FEATHER_JOIN_HELPER_SEGMENT_COUNT)

#define MIN_FEATHER float(0.0)
#define MAX_FEATHER float(1.0)

// Width to use for a texture that emulates a storage buffer.
//
// We would ideally minimize width since the texture needs to be updated in
// entire rows from the resource buffer, but the virtualPatchBuffer is the
// bottleneck here and needs the full GLES min spec of 2048. A flush can write
// up to 5 records per midpointFan patch (inkbleed AA strokes), which needs the
// full width of 2048 to sit within the height, which is also 2048.
// (See the static_asserts in render_context.cpp.)
#define STORAGE_TEXTURE_WIDTH 2048
#define STORAGE_TEXTURE_SHIFT_Y 11
#define STORAGE_TEXTURE_MASK_X 0x7ffu

// Flags that state whether/how we need to render solid-color borders to the
// left and/or right side of a GradientSpan. (Borders of complex gradients
// stretch all the way to the left/right edges of the texture, whereas borders
// of simple gradients just need to stretch 1px to the left/right of the
// span.)
#define GRAD_SPAN_FLAG_LEFT_BORDER 0x80000000u
#define GRAD_SPAN_FLAG_RIGHT_BORDER 0x40000000u
#define GRAD_SPAN_FLAG_COMPLEX_BORDER 0x20000000u
#define GRAD_SPAN_FLAGS_MASK                                                   \
  (GRAD_SPAN_FLAG_LEFT_BORDER | GRAD_SPAN_FLAG_RIGHT_BORDER |                  \
   GRAD_SPAN_FLAG_COMPLEX_BORDER)

// Tells shaders that a cubic should actually be drawn as a non-AA triangle
// strip of up to 5 points: [p0, p1, p3, p2, joinTangent]. This is used to
// reduce draws and pipeline transitions by squeezing in triangles that don't
// otherwise need special state or shading logic.
#define TESS_FLAG_RETROFIT_TRI_STRIP (1u << 31u)

// These mark boundaries between contours in the tessellation texture. The CPU
// sets them coarsely on entire boundary segments; the tessellator narrows them
// to the single boundary spoke, and swaps them in the case of mirrored
// contours.
#define TESS_FLAG_FIRST_IN_MEMORY (1u << 30u)
#define TESS_FLAG_LAST_IN_MEMORY (1u << 29u)

// Tells the tessellation shader to re-run Wang's formula on the given curve,
// figure out how many segments it actually needs, and make any excess segments
// degenerate by co-locating their spokes at T=0. (Used on the "outerCurve"
// patches that are drawn with interior triangulations.)
#define TESS_FLAG_CULL_EXCESS_TESSELLATION_SEGMENTS (1u << 28u)

// Flags for specifying the join type.
#define TESS_MASK_JOIN_TYPE (7u << 25u)
#define TESS_FLAG_MITER_CLIP_JOIN (6u << 25u)
#define TESS_FLAG_MITER_REVERT_JOIN (5u << 25u)
#define TESS_FLAG_BEVEL_JOIN (4u << 25u)
#define TESS_FLAG_ROUND_JOIN (3u << 25u)
#define TESS_FLAG_CUSP_JOIN (2u << 25u)
#define TESS_FLAG_FEATHER_JOIN (1u << 25u)

// When a join is being used to emulate a stroke cap, the shader emits
// additional spokes at T=0 and T=1 for round joins, and changes the miter
// limit to 1 for miter-clip joins.
#define TESS_FLAG_EMULATED_STROKE_CAP (1u << 24u)

// Flip the sign on interpolated fragment coverage for fills. Ignored on
// strokes. This is used when reversing the winding direction of a path.
#define TESS_FLAG_NEGATE_FILL_COVERAGE (1u << 23u)

// Internal tessellation flags.
#define TESS_FLAG_MIRRORED (1u << 22u)
#define TESS_FLAG_JOIN_TANGENT_0 (1u << 21u)
#define TESS_FLAG_JOIN_TANGENT_INNER (1u << 20u)
#define TESS_FLAG_LEFT_JOIN (1u << 19u)
#define TESS_FLAG_RIGHT_JOIN (1u << 18u)

// The draw's paint matrix is left-handed. (depthStencil strokes use this to
// flip their outset so triangles remain clockwise.)
#define TESS_FLAG_NEGATIVE_DETERMINANT (1u << 17u)

// The depthStencil TESS_FLAG inputs and outputs alias each other because we ran
// out of bits. This mask defines the input-only bits that the tessellator
// clears and reuses for the TESS_FLAG_DS_OUT outputs below.
#define TESS_MASK_DS_INPUT_ONLY                                                \
  (TESS_FLAG_CULL_EXCESS_TESSELLATION_SEGMENTS | TESS_MASK_JOIN_TYPE |         \
   TESS_FLAG_EMULATED_STROKE_CAP)

// These four bits select the screen-space direction inkbleed AA outsets into.
// A 45 degree corner sets two of them. A near axis-aligned normal outsets
// straight along its axis and only sets one.
// (Named after their input aliases. See TESS_MASK_DS_INPUT_ONLY.)
#define TESS_FLAG_DS_OUT_AA_LEFT TESS_FLAG_BEVEL_JOIN
#define TESS_FLAG_DS_OUT_AA_UP TESS_FLAG_CUSP_JOIN
#define TESS_FLAG_DS_OUT_AA_RIGHT TESS_FLAG_CULL_EXCESS_TESSELLATION_SEGMENTS
#define TESS_FLAG_DS_OUT_AA_DOWN TESS_FLAG_EMULATED_STROKE_CAP

// A screen-space normal outsets AA straight along an axis, instead of into a 45
// degree corner, when its other component is within this ratio. (~0.6 degrees.)
// Wide enough to catch axis-aligned normals that picked up float noise.
#define AA_AXIS_TOLERANCE 1e-2

// The furthest a shrinkbleed fill corner can inset from its original point, as
// a multiple of the shrink amount. (2px at the full 1/2px shrink.)
//
// NOTE: This only applies when insetting a convex corner, where we find the
// intersection with our neighbor's inset edge. Most spokes just inset directly
// by the normal in isolation.
//
// (A 1px limit fattened too much, and 4px turned sub-pixel paths into inside
// out outlines. So 2px is the compromise.)
#define SHRINKBLEED_MAX_CORNER_INSET_MULTIPLE float(4)

// Special case for MSAA bevels to bleed out by 1/2px in order to visually match
// other modes. (Named after its input alias. See TESS_MASK_DS_INPUT_ONLY.)
#define TESS_FLAG_DS_OUT_MSAA_BEVEL TESS_FLAG_FEATHER_JOIN

// The "shrinkbleed" inset for strokes collapsed this spoke onto the centerline,
// so instead of outset, the spoke's tessData (.z) has a coverage multiplier.
#define TESS_FLAG_DS_OUT_STROKE_COLLAPSED (1u << 16u)

#define CONTOUR_ID_MASK 0xffffu

// ContourData[0].z: [inkbleedComplement (8 bits) | unused (5 bits) |
// outset/feather | stroke | closed | pathID (16 bits)].
#define CONTOUR_PATH_ID_MASK 0xffffu

// Fills are always closed. Strokes are closed if they end in a close verb.
#define CONTOUR_FLAG_CLOSED (1u << 16u)

// The contour belongs to a stroke, so ContourData[0].xy holds stroke data
// instead of a midpoint.
#define CONTOUR_FLAG_STROKE (1u << 17u)

// The contour's path has a nonzero additionalOutset or featherRadius, so its
// readers need to load them from ContourData[1].
#define CONTOUR_FLAG_HAS_OUTSET_OR_FEATHER (1u << 18u)

// How far to inset an inkbleed path (aka "shrinkbleed") to counteract the
// thickening effect: (0xff - inkbleed), where 0xff => 1/2px.
#define CONTOUR_INKBLEED_COMPLEMENT_SHIFT 24u

// This is guaranteed to not collide with any path IDs being rendered.
#define INVALID_PATH_ID .0

// Says which part of the patch a vertex belongs to.
#define STROKE_VERTEX 0
#define FAN_VERTEX 1
#define FAN_MIDPOINT_VERTEX 2

// Says which part of the patch a vertex belongs to.
#define STROKE_VERTEX 0
#define FAN_VERTEX 1
#define FAN_MIDPOINT_VERTEX 2

// Mirrors pls::PaintType.
#define CLIP_UPDATE_PAINT_TYPE 0u
#define SOLID_COLOR_PAINT_TYPE 1u
#define LINEAR_GRADIENT_PAINT_TYPE 2u
#define RADIAL_GRADIENT_PAINT_TYPE 3u
#define ANGULAR_GRADIENT_PAINT_TYPE 4u

// Paint flags, found in the z-component of a path record's second uint4 (the
// paint's "params" word).
#define PAINT_FLAG_NON_ZERO_FILL 0x100u
#define PAINT_FLAG_EVEN_ODD_FILL 0x200u
#define PAINT_FLAG_HAS_CLIP_RECT 0x400u
#define PAINT_FLAG_HAS_IMAGE 0x800u

// PLS draw resources are either updated per flush or per draw. They go into set
// 0 or set 1, depending on how often they are updated.
#define PER_FLUSH_BINDINGS_SET 0
#define PER_DRAW_BINDINGS_SET 1

// Index at which we access each resource.
// (Enumerate buffers first because GLES allows a hard limit on buffer index
// bindings as low as 7.)
#define FLUSH_UNIFORM_BUFFER_IDX 0
#define DRAW_ARGUMENTS_UNIFORM_BUFFER_IDX 1
#define PATH_BUFFER_IDX 2
#define CONTOUR_BUFFER_IDX 3
// Coverage buffer, enabled by RIVE_USE_COVERAGE_BUFFER.
#define COVERAGE_BUFFER_IDX 4
#define VIRTUAL_PATCH_BUFFER_IDX 5
// TESS_SPOKE_TEXTURE_IDX and TESS_SPOKE_BUFFER_IDX share an index because
// only one of them is in use at a time.
#define TESS_SPOKE_TEXTURE_IDX 6
#define TESS_SPOKE_BUFFER_IDX 6
#define GRAD_TEXTURE_IDX 7
#define GAUSSIAN_INTEGRAL_TEXTURE_IDX 8
#define FEATHER_ATLAS_TEXTURE_IDX 9
#define IMAGE_TEXTURE_IDX 10
#define DST_COLOR_TEXTURE_IDX 11
#define DEFAULT_BINDINGS_SET_SIZE 12

// WebGPU needs image sampler index as a separate value.
#define WEBGPU_IMAGE_SAMPLER_IDX 12
#define WEBGPU_BINDINGS_SET_SIZE 13

// In Metal, vertex attributes just come in as buffers. Since we use up to 3
// vertex attrib buffers, offset the Rive resources by 3 so they don't alias
// with vertex attribs.
#define METAL_BUFFER_IDX(IDX) (3 + IDX)

// PLS textures are accessed at the same index as their PLS planes, so we put
// them in a separate binding set.
#define PLS_TEXTURE_BINDINGS_SET 2

// In WebGPU there needs to be an additional binding set for samplers, because
// there is no way to bind a texture and sampler to the same binding index in
// the same binding set like there is in Vulkan.
#define WEBGPU_SAMPLER_BINDINGS_SET 3

#define VULKAN_BINDINGS_SET_COUNT 3
#define WEBGPU_BINDINGS_SET_COUNT 4

// Compute tessellation uses the per-flush resources in set 0 and its own
// resources in set 1.
#define TESS_COMPUTE_BINDINGS_SET 1
// Note: this index is shared with DRAW_ARGUMENTS_UNIFORM_BUFFER_IDX but the two
// are never bound at the same time.
#define TESS_SPAN_BUFFER_IDX 1
// Note: this index is shared with COVERAGE_BUFFER_IDX but the two are never
// bound at the same time. It can't be 0 because that would collide with
// FLUSH_UNIFORM_BUFFER_IDX on Metal, where uniform and storage buffers share
// one index space.
#define TESS_SPOKE_OUTPUT_BUFFER_IDX 4

// Index of each pixel local storage plane.
#define COLOR_PLANE_IDX 0
#define CLIP_PLANE_IDX 1
#define SCRATCH_COLOR_PLANE_IDX 2
#define COVERAGE_PLANE_IDX 3
#define PLS_PLANE_COUNT 4

// This is the framebuffer attachment index of the final color output during the
// "coalesced" atomic resolve. (Currently only used by Vulkan.)
// NOTE: This attachment is still referenced as color attachment 0 by the
// resolve subpass, so the shader doesn't need to know about it.
// NOTE: Atomic mode does not use SCRATCH_COLOR_PLANE_IDX, which is why we chose
// to alias this one.
#define COALESCED_ATOMIC_RESOLVE_IDX SCRATCH_COLOR_PLANE_IDX

// Index of each instanced attribute for image draws.
// First, the common attributes:
#define IMAGE_FIRST_ATTRIB_IDX 2
#define IMAGE_VIEW_MATRIX_ATTRIB_IDX 2
#define IMAGE_CLIP_RECT_INVERSE_MATRIX_ATTRIB_IDX 3
#define IMAGE_TRANSLATES_ATTRIB_IDX 4
#define IMAGE_MODULATED_COLOR_ATTRIB_IDX 5
#define IMAGE_CLIP_ID_ATTRIB_IDX 6
#define IMAGE_BLEND_MODE_ATTRIB_IDX 7
#define IMAGE_ZINDEX_ATTRIB_IDX 8

#define IMAGE_COMMON_LAST_ATTRIB_IDX 8
#define IMAGE_COMMON_ATTRIB_COUNT                                              \
  (IMAGE_COMMON_LAST_ATTRIB_IDX + 1 - IMAGE_FIRST_ATTRIB_IDX)

#define IMAGE_RECT_IMAGE_MATRIX_ATTRIB_IDX 9
#define IMAGE_RECT_GRADIENT_MATRIX_ATTRIB_IDX 10
#define IMAGE_RECT_IMAGE_AND_GRADIENT_TRANSLATES_ATTRIB_IDX 11
#define IMAGE_RECT_PACKED_GRADIENT_DATA 12
#define IMAGE_RECT_LAST_ATTRIB_IDX IMAGE_RECT_PACKED_GRADIENT_DATA
#define IMAGE_RECT_ATTRIB_COUNT                                                \
  (IMAGE_RECT_LAST_ATTRIB_IDX + 1 - IMAGE_FIRST_ATTRIB_IDX)

#define IMAGE_MESH_UV_TRANSFORM_ATTRIB_IDX 9
#define IMAGE_MESH_LAST_ATTRIB_IDX IMAGE_MESH_UV_TRANSFORM_ATTRIB_IDX
#define IMAGE_MESH_ATTRIB_COUNT                                                \
  (IMAGE_MESH_LAST_ATTRIB_IDX + 1 - IMAGE_FIRST_ATTRIB_IDX)

// depthStencil mode attaches different resources to the framebuffer than PLS
// planes.
#define DEPTH_STENCIL_BUFFER_IDX 1u
#define DEPTH_STENCIL_FINAL_COLOR_IDX 2u
#define MSAA_COLOR_SEED_IDX 3u

// Rive has a hard-coded miter limit of 4 in the editor and all runtimes.
#define RIVE_MITER_LIMIT float(4)
// acos(1/4), because the miter limit is 4.
#define MITER_ANGLE_LIMIT float(1.318116071652817965746)

// Raw bit representation of the largest denormalized fp16 value. We offset all
// (1-based) path IDs by this value in order to avoid denorms, which have been
// empirically unreliable on Android as ID values.
#define MAX_DENORM_F16 1023u

// The minimum non-denormalized fp16 value is ~6.10e-5. So steer safely within
// this value (and outside of denormals, which may not be respected by GPUs), by
// using using 6.2e-5.
#define EPSILON_FP16_NON_DENORM 6.2e-5

// Blend modes. Mirrors rive::BlendMode, but 0-based and contiguous for tighter
// packing.
#define BLEND_SRC_OVER 0u
#define BLEND_MODE_SCREEN 1u
#define BLEND_MODE_OVERLAY 2u
#define BLEND_MODE_DARKEN 3u
#define BLEND_MODE_LIGHTEN 4u
#define BLEND_MODE_COLORDODGE 5u
#define BLEND_MODE_COLORBURN 6u
#define BLEND_MODE_HARDLIGHT 7u
#define BLEND_MODE_SOFTLIGHT 8u
#define BLEND_MODE_DIFFERENCE 9u
#define BLEND_MODE_EXCLUSION 10u
#define BLEND_MODE_MULTIPLY 11u
#define BLEND_MODE_HUE 12u
#define BLEND_MODE_SATURATION 13u
#define BLEND_MODE_COLOR 14u
#define BLEND_MODE_LUMINOSITY 15u

// Rive's depth buffer is a packed 23-bit integer:
//
//   bits [22:8] : path zIndex (larger == on top, depth-tested with GREATER)
//   bits [7:0]  : coverage
//
// Coverage sits below the zIndex, so the depth test resolves zIndex first and
// max coverage second, for free.
#define DEPTH_Z_INDEX_BIT_COUNT 15u
#define DEPTH_COVERAGE_BIT_COUNT 8u

// float32 depth buffers pack zIndex and coverage into the depth's bit pattern.
// (See packNormalizedDepth().)
//
// This is the highest we can pack zIndex into fp32 depth that fits all 2^15
// values between the denormals and 1.0.
#define DEPTH_FLOAT32_Z_INDEX_SHIFT 14u
// The bit pattern of zIndex 0 at zero coverage: the smallest depth we pack.
#define DEPTH_FLOAT32_MIN_BITS 0x1f800000u
// Flushes with fewer zIndices can give more mantissa to coverage, up to this
// many bits. If we use too much mantissa, error rates increase again
// (presumably the rasterizer's own error in interpolating that wide a range).
// 16-20 bits measured the fewest mismatches against D24_S8 on Intel Arc A370M.
#define DEPTH_FLOAT32_MAX_COVERAGE_BIT_COUNT 18u
// How much to bump coverage at each pass of a multi-pass draw.
// Too little and we get misses from both passes interpolating the same value.
// Too much and we get double hits from near-identical fragments both falling
// between the bump.
// 2 ULPs measured the fewest mismatches against D24_S8 on Intel Arc A370M.
#define DEPTH_FLOAT32_PASS_ULPS 2u

// Fixed-point coverage values for atomic mode.
// Atomic mode uses 6:11 fixed point, so the winding number breaks if a shape
// has more than 32 levels of self overlap in either winding direction at any
// point.
#define FIXED_COVERAGE_PRECISION float(2048)
#define FIXED_COVERAGE_INVERSE_PRECISION float(0.00048828125)
#define FIXED_COVERAGE_ZERO float(1 << 16)
#define FIXED_COVERAGE_ZERO_UINT (1u << 16)
#define FIXED_COVERAGE_ONE (FIXED_COVERAGE_PRECISION + FIXED_COVERAGE_ZERO)
#define FIXED_COVERAGE_BIT_COUNT 17u
#define FIXED_COVERAGE_MASK 0x1ffffu

// Fixed-point coverage values in the coverage buffer.
//
// The coverage buffer is laid out as:
//
//   prefix(12) : blendColorValid(1) : coverageInt(9) : coverageFract(10)
//
// The prefix is a monotonically increasing token that instructs the shader to
// treat coverage as "cleared to zero" when it doesn't match the expectation,
// effectively allowing us to clear the coverage buffer by incrementing the
// token.
//
// The "blendColorValid" bit is used by shaders to signal once the blend color
// has become valid (and before overwriting the framebuffer), indicating that
// fragments should use that value instead of reading the framebuffer.
//
// NOTE: Coverage uses 9:10 fixed point, so the entire coverage buffer breaks if
// a shape has more than 2^8 levels of self overlap in either winding direction
// at any point. This impacts future paths as well.
#define CLOCKWISE_COVERAGE_PRECISION float(1024)
#define CLOCKWISE_COVERAGE_INVERSE_PRECISION float(0.0009765625)
#define CLOCKWISE_COVERAGE_BIT_COUNT 19u
#define CLOCKWISE_FILL_ZERO_VALUE (1u << (CLOCKWISE_COVERAGE_BIT_COUNT - 1u))
#define CLOCKWISE_COVERAGE_MASK ((1u << CLOCKWISE_COVERAGE_BIT_COUNT) - 1u)
#define BLEND_COLOR_VALID_BIT (1u << CLOCKWISE_COVERAGE_BIT_COUNT)
#define CLOCKWISE_COVERAGE_PREFIX_ONE_VALUE (BLEND_COLOR_VALID_BIT << 1u)

// Indices for SPIRV specialization constants (used in lieu of #defines in
// Vulkan.)
#define CLIPPING_SPECIALIZATION_IDX 0
#define CLIP_RECT_SPECIALIZATION_IDX 1
#define ADVANCED_BLEND_SPECIALIZATION_IDX 2
#define FEATHER_SPECIALIZATION_IDX 3
#define MODULATED_IMAGE_SPECIALIZATION_IDX 4
#define EVEN_ODD_SPECIALIZATION_IDX 5
#define NESTED_CLIPPING_SPECIALIZATION_IDX 6
#define HSL_BLEND_MODES_SPECIALIZATION_IDX 7
#define DITHER_SPECIALIZATION_IDX 8
#define ANGULAR_GRADIENT_SPECIALIZATION_IDX 9
#define CLOCKWISE_FILL_SPECIALIZATION_IDX 10
#define BORROWED_COVERAGE_PASS_SPECIALIZATION_IDX 11
#define STORE_COLOR_CLEAR_SPECIALIZATION_IDX 12
#define LOAD_COLOR_FROM_DST_TEXTURE_SPECIALIZATION_IDX 13
#define VULKAN_VENDOR_ARM_SPECIALIZATION_IDX 14
#define DS_STROKE_SPECIALIZATION_IDX 15
#define DEPTH_BUFFER_IS_FLOAT32_SPECIALIZATION_IDX 16
#define SPECIALIZATION_COUNT 17

// When rendering to an r32i feather atlas, use 16:16 fixed point.
#define ATLAS_R32I_FIXED_POINT_FACTOR 65536.

// When we have to fall back on an 8-bit color buffer to render the feather
// atlas, sacrifice precision to lessen overflows.
// Throwing away the bottom 3 bits seems to be the best tradeoff, based on our
// golden image suite.
#define ATLAS_UNORM8_COVERAGE_SCALE_FACTOR 8.

// Buffers used to back PLS images are swizzled into square tiles for better
// cache locality.
// Buffer sizes must be rounded up to a multiples of BUFFER_IMAGE_TILE_SIZE in
// both width and height.
#define BUFFER_IMAGE_TILE_SIZE 32u
#define BUFFER_IMAGE_TILE_SIZE_LOG2 5u

// PathData has a specific number of uint32x4 elements in it.
#define PATH_DATA_ELEMENT_COUNT 9u

#ifdef __cplusplus
  #if __cplusplus >= 201703
static_assert(BUFFER_IMAGE_TILE_SIZE == 1u << BUFFER_IMAGE_TILE_SIZE_LOG2);
  #endif
#endif
