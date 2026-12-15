/*
 * Copyright 2020 Google LLC.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Initial import from
 * skia:src/gpu/ganesh/tessellate/GrStrokeTessellationShader.cpp
 *
 * Copyright 2022 Rive
 */

// Functions and resources shared by the tessellation shaders.

#define MAX_PARAMETRIC_SEGMENTS_LOG2 10 // Max 1024 segments.

// Two tangents count as parallel when the sine of the angle between them is
// within this. (~0.06 degrees.) Neighbor tangents arrive manhattan-encoded, so
// they are rarely exactly parallel to ours.
#define PARALLEL_TANGENT_TOLERANCE 1e-3

INLINE void swap(INOUT(bool) a, INOUT(bool) b)
{
  bool c = a;
  a = b;
  b = c;
}

// The CPU sends TESS_FLAG_[FIRST,LAST]_IN_MEMORY with the entire first/last
// cubics of a contour. This resolves them to just the boundary spokes of those
// cubics, in memory order.
// NOTE: If there are padding spokes, they may also carry boundary flags. This
// is harmless because there is never >= one patch worth of padding, and every
// cubic has at least two real (non-padding) spokes, so no spoke will ever carry
// both boundary flags.
INLINE uint resolveContourBoundaryFlags(
    uint contourIDWithFlags,
    float vertexIdx,
    float totalVertexCount)
{
  bool isContourFirst = (contourIDWithFlags & TESS_FLAG_FIRST_IN_MEMORY) !=
                            0u &&
                        vertexIdx <= .0;
  bool isContourLast = (contourIDWithFlags & TESS_FLAG_LAST_IN_MEMORY) != 0u &&
                       vertexIdx >= totalVertexCount - 1.;

  // Mirrored contour data is rendered right to left, so swap last/first.
  if ((contourIDWithFlags & TESS_FLAG_MIRRORED) != 0u)
    swap(isContourFirst, isContourLast);

  // Clear the boundary flags first, before re-setting the applicable ones. We
  // can't just mask them off because if the contour is mirrored, we also swap
  // first/last.
  contourIDWithFlags &= ~(TESS_FLAG_FIRST_IN_MEMORY | TESS_FLAG_LAST_IN_MEMORY);
  if (isContourFirst)
    contourIDWithFlags |= TESS_FLAG_FIRST_IN_MEMORY;
  if (isContourLast)
    contourIDWithFlags |= TESS_FLAG_LAST_IN_MEMORY;
  return contourIDWithFlags;
}

// AA outsets in screen space toward one of 8 directions: a 45-degree corner,
// or straight along an axis when norm is near axis-aligned.
// Returns the signs of that direction, with 0 for an axis that doesn't outset.
INLINE float2 aaOutsetSigns(float2 norm)
{
  // Snap a near axis-aligned norm onto its axis.
  float2 absNorm = abs(norm);
  if (absNorm.x <= AA_AXIS_TOLERANCE * absNorm.y)
    norm.x = .0;
  if (absNorm.y <= AA_AXIS_TOLERANCE * absNorm.x)
    norm.y = .0;
  return sign(norm);
}

#ifdef @VERTEX
VERTEX_TEXTURE_BLOCK_BEGIN
TEXTURE_R16F_1D_ARRAY(
    PER_FLUSH_BINDINGS_SET,
    GAUSSIAN_INTEGRAL_TEXTURE_IDX,
    @gaussianIntegralTexture);
VERTEX_TEXTURE_BLOCK_END

VERTEX_STORAGE_BUFFER_BLOCK_BEGIN
STORAGE_BUFFER_U32x4(
    PER_FLUSH_BINDINGS_SET,
    PATH_BUFFER_IDX,
    PathBuffer,
    @pathBuffer);
STORAGE_BUFFER_U32x4(
    PER_FLUSH_BINDINGS_SET,
    CONTOUR_BUFFER_IDX,
    ContourBuffer,
    @contourBuffer);
VERTEX_STORAGE_BUFFER_BLOCK_END

  // Resources for tessSpanSetup(), called by both vertex and compute shaders
  #define TESS_CONTEXT_DECL VERTEX_CONTEXT_DECL
#endif

#ifdef @COMPUTE
COMPUTE_TEXTURE_BLOCK_BEGIN
TEXTURE_R16F_1D_ARRAY(
    PER_FLUSH_BINDINGS_SET,
    GAUSSIAN_INTEGRAL_TEXTURE_IDX,
    @gaussianIntegralTexture);
COMPUTE_TEXTURE_BLOCK_END

COMPUTE_STORAGE_BUFFER_BLOCK_BEGIN
STORAGE_BUFFER_U32x4(
    PER_FLUSH_BINDINGS_SET,
    PATH_BUFFER_IDX,
    PathBuffer,
    @pathBuffer);
STORAGE_BUFFER_U32x4(
    PER_FLUSH_BINDINGS_SET,
    CONTOUR_BUFFER_IDX,
    ContourBuffer,
    @contourBuffer);
// Each TessVertexSpan is 4 uint4s, in the same order as the vertex attributes.
STORAGE_BUFFER_U32x4(
    TESS_COMPUTE_BINDINGS_SET,
    TESS_SPAN_BUFFER_IDX,
    TessVertexSpanBuffer,
    @tessVertexSpanBuffer);
// The tessellated vertices, in order. The raster path stores the same order in
// a texture by wrapping it into rows of TESS_TEXTURE_WIDTH.
STORAGE_BUFFER_U32x4_WRITEONLY(
    TESS_COMPUTE_BINDINGS_SET,
    TESS_VERTEX_OUTPUT_BUFFER_IDX,
    TessVertexOutputBuffer,
    @tessVertexOutputBuffer);
COMPUTE_STORAGE_BUFFER_BLOCK_END

  // Resources for tessSpanSetup(), called by both vertex and compute shaders
  #define TESS_CONTEXT_DECL COMPUTE_CONTEXT_DECL
#endif

#if defined(@VERTEX) || defined(@COMPUTE)
SAMPLER_LINEAR(GAUSSIAN_INTEGRAL_TEXTURE_IDX, gaussianIntegralSampler)

// Inverse of manhattanEncode() from draw.cpp.
// (Manhattan-normalized: |x| + |y| == 1, not unit length.)
INLINE float2 manhattanDecode(float d)
{
  float x = abs(d) - 1.;
  float y = 1. - abs(x);
  return float2(x, d >= .0 ? y : -y);
}

// Signs of the screen-space direction that a fill edge insets away from.
INLINE float2 fillInsetSigns(float2 tangent, bool isBackwards)
{
  float2 aaDir = float2(tangent.y, -tangent.x);
  if (isBackwards)
    aaDir = -aaDir;
  return aaOutsetSigns(aaDir);
}

// Returns the inset endpoint of a shrinkbleed fill edge.
//
// If the neighboring edge's inset crosses ours (convex corner), returns the
// intersection instead (up to SHRINKBLEED_MAX_CORNER_INSET_MULTIPLE times the
// inset), so both edges weld there and the corner doesn't leave a
// counterclockwise loop for the hairline to follow.
INLINE float2 insetFillCorner(
    float2 corner,
    float2 tangent,
    float2 neighborTangent,
    bool isTan0,
    float inset,
    bool isBackwards)
{
  float2 signs = fillInsetSigns(tangent, isBackwards);
  float2 insetPoint = corner - signs * inset;
  if (dot(tangent, tangent) == .0 ||
      dot(neighborTangent, neighborTangent) == .0)
    return insetPoint;
  float2 t = normalize(tangent);
  float2 nt = normalize(neighborTangent);
  float sinTurn = determinant(float2x2(t, nt));
  // Smooth join. The inset lines are too parallel to intersect, and close
  // enough that each edge can just inset on its own.
  if (abs(sinTurn) <= AA_AXIS_TOLERANCE && dot(t, nt) > .0)
    return insetPoint;
  // Our neighbor's inset point, relative to ours. (Our neighbor's spoke at this
  // corner is on the other end of its edge.)
  float2 d = (signs - fillInsetSigns(neighborTangent, isBackwards)) * inset;
  // Very acute corners intersect arbitrarily far away. Don't let the corner
  // move further than SHRINKBLEED_MAX_CORNER_INSET_MULTIPLE times the inset.
  //
  // In this case, both edges pull the intersection back toward the corner. This
  // drags the edges off their inset lines, which fattens razor thin spikes. It
  // isn't how they're "supposed" to look, but it acts as an accidental,
  // selective inkbleed that makes them look more antialiased.
  //
  // (Keeping each edge on its own inset line and stopping short of the
  // intersection doesn't fatten them, but they look jagged instead, and the
  // leftover loop at the tip can still burr.)
  float maxCornerInset = SHRINKBLEED_MAX_CORNER_INSET_MULTIPLE * inset;
  // How far to travel along our edge to reach the neighbor's inset line.
  float travel;
  if (abs(sinTurn) > PARALLEL_TANGENT_TOLERANCE)
    travel = determinant(float2x2(d, nt)) / sinTurn;
  else
    travel = isTan0 ? maxCornerInset : -maxCornerInset; // 180 degree cusp.
  if (abs(sinTurn) <= PARALLEL_TANGENT_TOLERANCE && dot(t, nt) <= .0)
  {
    // 180 degree cusp. The tangents can't tell a tip from a reflex cusp (fill
    // all the way around) because the signs are noise at this point. So one of
    // the two has to pop relative to what it does right before the threshold.
    // Treat it as a tip. Either way, cusps are a strange real-world design
    // decision, but a reflex cusp seems even weirder.
    return corner + t * travel;
  }
  // Only travel inward. (Outward means the insets don't cross.)
  if ((isTan0 ? travel : -travel) <= .0)
    return insetPoint;
  // Both edges arrive at this same intersection. If it's too far away, they
  // both pull it back toward the corner, so the corner still welds.
  float2 reach = insetPoint + t * travel - corner;
  return corner + reach * min(maxCornerInset / length(reach), 1.);
}

// Computes the values that are the same for every vertex of a TessVertexSpan.
// For feathered fills, also softens p1 and p2 in place. For depthStencil, also
// transforms the points and join tangent in place.
// (Fills with a bisector spoke repurpose joinTangent for the bisector dir.
// Shrinkbleed fills repurpose outDSViewMatrix for inset corners at p0 & p3.)
INLINE void tessSpanSetup(
    INOUT(float2) p0,
    INOUT(float2) p1,
    INOUT(float2) p2,
    INOUT(float2) p3,
    INOUT(float2) joinTangent,
    uint segmentCounts,
    uint contourIDWithFlags,
    uint tessellationMode,
    bool isBackwards,
    OUT(uint) outTotalVertexCount,
    OUT(uint) outParametricSegmentCount,
    OUT(uint) outJoinSegmentCount,
    OUT(float) outRadsPerPolarSegment,
    OUT(float) outRadsPerJoinSegment,
    OUT(float) outDSStrokeOutsetScale,
    OUT(float4) outDSViewMatrix,
    OUT(uint) outDSInsets TESS_CONTEXT_DECL)
{
  // Unpack arguments.
  uint parametricSegmentCount = segmentCounts & 0x3ffu;
  uint polarSegmentCount = (segmentCounts >> 10) & 0x3ffu;
  uint joinSegmentCount = segmentCounts >> 20;
  uint contourID = contourIDWithFlags & CONTOUR_ID_MASK;
  // Clamp contourStartIdx at 0, even though we gate contourBuffer loads on
  // "contourID > 0u", and even though GLSL specifies short-circuit evaluation
  // for the ternary operator.
  // PowerVR (B-Series BXM-8-256, build 1.15) appears to evaluate both ternary
  // sides unconditionally, leading to a load at buffer index 0xffffffff when
  // contourID == 0, which crashes the render pass.
  uint contourStartIdx = (max(contourID, 1u) - 1u) * 2u;
  uint4 contourData = contourID > 0u ? STORAGE_BUFFER_LOAD4(
                                           @contourBuffer,
                                           contourStartIdx)
                                     : uint4(0u, 0u, 0u, 0u);
  uint pathID = contourData.z & CONTOUR_PATH_ID_MASK;
  bool isStroke = (contourData.z & CONTOUR_FLAG_STROKE) != 0u;
  float featherRadius = .0;
  // (contourData is all zeros when contourID == 0, so this also skips the
  // load for contourID 0.)
  if ((contourData.z & CONTOUR_FLAG_HAS_OUTSET_OR_FEATHER) != 0u)
  {
    featherRadius = uintBitsToFloat(
        STORAGE_BUFFER_LOAD4(@contourBuffer, contourStartIdx + 1u).w);
  }

  if (featherRadius != .0 && !isStroke)
  {
    // We're a cubic from a feathered fill. To simulate the
    // feather-softening effect that happens with curvature, reduce the
    // height of the curve proportionally.
    // Start by finding the point of maximum height on the cubic.
    float maxHeightT;
    float height = find_cubic_max_height(p0, p1, p2, p3, maxHeightT);

    // Measure curvature across one standard deviation of the feather.
    float oneStddev = featherRadius * (1. / GAUSSIAN_INTEGRAL_TEXTURE_STDDEVS);
    float curvature = measure_cubic_local_curvature(
        p0,
        p1,
        p2,
        p3,
        maxHeightT,
        oneStddev);

    // The feather gets softer with curvature. Find a dimming factor based
    // on the strength of curvature at maximum height.
    float dimming = 1. - curvature * (1. / PI);

    // It gets hard to measure curvature on short segments. Also taper down
    // to completely flat as the distance between endpoints moves from 2
    // standard deviations to 1.
    float stddevsPow2 = dot(p3 - p0, p3 - p0) / (oneStddev * oneStddev);
    float dimmingByStddevs = (stddevsPow2 - 1.) * .5;
    dimming = min(dimming, dimmingByStddevs);

    // Unfortunately, the best method we have to get rid of some final
    // speckles on cusps is to dim everything by 1%.
    dimming = min(dimming, .99);

    // Soften the feather by reducing the curve height. Find a new height
    // such that the center of the feather (currently 50% opacity) is
    // reduced to "50% * dimming".
    float desiredOpacityOnCenter = .5 * dimming;
    float x = INVERSE_FEATHER(desiredOpacityOnCenter) * -2. + 1.;
    float softness = clamped_divide(x * featherRadius, height);

    // Flatten the curve down to "softenedHeight". (Height scales linearly
    // as we lerp the control points to "flatLinePoints".)
    float4 flatLinePoints = mix(
        p0.xyxy,
        p3.xyxy,
        float4(1. / 3., 1. / 3., 2. / 3., 2. / 3.));
    p1 = mix(p1, flatLinePoints.xy, softness);
    p2 = mix(p2, flatLinePoints.zw, softness);
  }

  if ((contourIDWithFlags & TESS_FLAG_CULL_EXCESS_TESSELLATION_SEGMENTS) != 0u)
  {
    // This span may have more tessellation vertices allocated to it than
    // necessary (e.g., outerCurve patches all have a fixed patch size,
    // regardless of how many segments the curve actually needs). Re-run
    // Wang's formula to figure out how many segments we actually need, and
    // make any excess segments degenerate by co-locating their vertices at
    // T=0.
    float2x2 mat = make_float2x2(uintBitsToFloat(
        STORAGE_BUFFER_LOAD4(@pathBuffer, pathID * PATH_DATA_ELEMENT_COUNT)));
    float2 d0 = MUL(mat, -2. * p1 + p2 + p0);
    float2 d1 = MUL(mat, -2. * p2 + p3 + p1);
    float m = max(dot(d0, d0), dot(d1, d1));
    float n = max(ceil(sqrt(.75 * 4. * sqrt(m))), 1.);
    parametricSegmentCount = min(uint(n), parametricSegmentCount);
  }

  float dsStrokeOutsetScale = -1.; // -1 indicates a non-depthStencil spoke
                                   // (non-depthStencil flush or feather).
  float2x2 dsViewMatrix = float2x2(1., .0, .0, 1.);
  float dsInset = .0;
  float4 dsFillNeighborTangents = float4(.0, .0, .0, .0);
  if (tessellationMode != 0u && featherRadius == .0)
  {
    // We are a depthStencil spoke. dsStrokeOutsetScale >= 0 indicates this to
    // processTessSpoke().
    dsStrokeOutsetScale = .0;
    if (pathID != 0u) // Don't transform padding vertices.
    {
      // How far to inset, in pixels, to counteract the thickening effect of
      // inkbleed (aka "shrinkbleed"). 0xff => 1/2px.
      float inkbleedInset = float(
                                contourData.z >>
                                CONTOUR_INKBLEED_COMPLEMENT_SHIFT) *
                            (.5 / 255.);
      // depthStencil paths get transformed inside the tessellator. Transform as
      // much as we can once per span.
      float2x2 M = make_float2x2(uintBitsToFloat(
          STORAGE_BUFFER_LOAD4(@pathBuffer, pathID * PATH_DATA_ELEMENT_COUNT)));
      float2 translate = uintBitsToFloat(
          STORAGE_BUFFER_LOAD4(
              @pathBuffer,
              pathID * PATH_DATA_ELEMENT_COUNT + 1u)
              .xy);
      if (isStroke)
      {
        // In processTessSpoke(), strokes tessellate and outset in path space.
        // Apply the translate now to avoid a varying, but let
        // processTessSpoke() apply the 2x2.
        float2 pathTranslate = MUL(inverse(M), translate);
        p0 += pathTranslate;
        p1 += pathTranslate;
        p2 += pathTranslate;
        p3 += pathTranslate;
        dsViewMatrix = M;
        // Strokes repurpose "midpoint" (contourData.xy) since they don't use
        // the real midpoint.
        float oneOverMatrixMaxScale = uintBitsToFloat(contourData.x);
        // depthStencil strokeOutsets are normalized to the range:
        //
        //   [0, 0xffff] => [-RIVE_MITER_LIMIT, +RIVE_MITER_LIMIT]
        //
        // (See processTessSpoke() for details.)
        dsStrokeOutsetScale = oneOverMatrixMaxScale * (.5 / RIVE_MITER_LIMIT);
        // Strokes inset per path-space stroke radius.
        float strokeRadiusTimesMaxScale = uintBitsToFloat(contourData.y);
        dsInset = inkbleedInset /
                  (strokeRadiusTimesMaxScale * oneOverMatrixMaxScale);
      }
      else
      {
        // Fills and hairlines have no path-relative stroke width, and cubics
        // are affine invariant, so we can fully transform p0..p3 upfront.
        p0 = MUL(M, p0) + translate;
        p1 = MUL(M, p1) + translate;
        p2 = MUL(M, p2) + translate;
        p3 = MUL(M, p3) + translate;
        if (inkbleedInset != .0 || joinSegmentCount > 1u)
        {
          // Shrinkbleed fills send the manhattan-encoded tangents arriving at
          // p0 and departing p3 in joinTangent instead.
          // (So do full-inkbleed fills, which don't inset, but we only need to
          // decode theirs for a bisector spoke.)
          dsFillNeighborTangents = float4(
              MUL(M, manhattanDecode(joinTangent.x)),
              MUL(M, manhattanDecode(joinTangent.y)));
        }
        else
        {
          joinTangent = MUL(M, joinTangent);
          if ((contourIDWithFlags & TESS_FLAG_RETROFIT_TRI_STRIP) != 0u)
          {
            // Retrofit tri strips actually use joinTangent as a 5th point.
            joinTangent += translate;
          }
        }
        dsInset = inkbleedInset;
      }
    }
  }

  // Polar and parametric segments share the same beginning and ending
  // vertices, so the merged *vertex* count is equal to the sum of polar and
  // parametric *segment* counts.
  uint totalVertexCount = parametricSegmentCount + polarSegmentCount +
                          joinSegmentCount - 1u;

  float2x2 tangents = find_cubic_tangents(p0, p1, p2, p3);
  float theta = acos(cosine_between_vectors(tangents[0], tangents[1]));
  float radsPerPolarSegment = theta / float(polarSegmentCount);
  // Adjust sign of radsPerPolarSegment to match the direction the curve
  // turns.
  // NOTE: Since the curve is not allowed to inflect, we can just check
  // F'(.5) x F''(.5).
  // NOTE: F'(.5) x F''(.5) has the same sign as (p2 - p0) x (p3 - p1).
  float turn = determinant(float2x2(p2 - p0, p3 - p1));
  // This is the case for joins and cusps where points are co-located.
  if (turn == .0)
    turn = determinant(tangents);
  if (turn < .0)
    radsPerPolarSegment = -radsPerPolarSegment;

  float radsPerJoinSegment = .0;
  bool isDepthStencilFill = dsStrokeOutsetScale == .0;
  if (isDepthStencilFill && joinSegmentCount > 1u)
  {
    // depthStencil fills normally have no join spokes (a single join segment).
    // The only time there is a join spoke is when we added a bisector spoke to
    // get full AA sweep between AA edges whose outsets skip a corner.
    // Find the bisector for this spoke.
    float2 n0 = float2(tangents[1].y, -tangents[1].x);
    float2 n1 = float2(dsFillNeighborTangents.w, -dsFillNeighborTangents.z);
    if (dot(n0, n0) > .0)
      n0 = normalize(n0);
    if (dot(n1, n1) > .0)
      n1 = normalize(n1);
    float2 bisector = n0 + n1;
    if (isBackwards)
      bisector = -bisector;
    float joinTurn = determinant(float2x2(n0, n1));
    bool isCusp = abs(joinTurn) <= PARALLEL_TANGENT_TOLERANCE &&
                  dot(n0, n1) < .0;
    if (isCusp)
      bisector = tangents[1]; // 180 degree spike. AA out past the tip.
    // A fill is done with joinTangent and doesn't use radsPerJoinSegment, so
    // smuggle the bisector and reflex flag to processTessSpoke() through these
    // values instead.
    joinTangent = bisector;
    // Reflex corners don't weld. Flag them so the spoke insets along its own
    // bisector, instead of onto one edge's corner1.
    bool isReflex = !isCusp && (isBackwards ? joinTurn : -joinTurn) > .0;
    radsPerJoinSegment = isReflex ? 1. : .0;
  }
  else if (joinSegmentCount > 1u)
  {
    // We only need to compute angle per join segment if the join has multiple
    // segments (otherwise a single segment just covers the whole thing).
    float2x2 joinTangents = float2x2(tangents[1], joinTangent);
    float joinTheta = acos(
        cosine_between_vectors(joinTangents[0], joinTangents[1]));
    float joinSpan = float(joinSegmentCount);
    if ((contourIDWithFlags &
         (TESS_MASK_JOIN_TYPE | TESS_FLAG_EMULATED_STROKE_CAP)) ==
        (TESS_FLAG_ROUND_JOIN | TESS_FLAG_EMULATED_STROKE_CAP))
    {
      // Round caps emulated as joins need to emit vertices at T=0 and T=1,
      // unlike normal round joins. processTessSpoke() will handle most of
      // this, but here we need to adjust radsPerJoinSegment to account for
      // the fact that this join will be rotating around two more segments.
      joinSpan -= 2.;
    }
    radsPerJoinSegment = joinTheta / joinSpan;
    if (determinant(joinTangents) < .0)
      radsPerJoinSegment = -radsPerJoinSegment;
  }

  outTotalVertexCount = totalVertexCount;
  outParametricSegmentCount = parametricSegmentCount;
  outJoinSegmentCount = joinSegmentCount;
  outRadsPerPolarSegment = radsPerPolarSegment;
  outRadsPerJoinSegment = radsPerJoinSegment;
  outDSStrokeOutsetScale = dsStrokeOutsetScale;
  outDSViewMatrix = float4(dsViewMatrix[0], dsViewMatrix[1]);
  if (dsInset != .0 && !isStroke)
  {
    // Shrinkbleed fill. Find the corners here, once per span.
    float2 corner0 = insetFillCorner(
        p0,
        tangents[0],
        dsFillNeighborTangents.xy,
        true, // isTan0
        dsInset,
        isBackwards);
    float2 corner1 = insetFillCorner(
        p3,
        tangents[1],
        dsFillNeighborTangents.zw,
        false, // isTan0
        dsInset,
        isBackwards);
    outDSViewMatrix = float4(corner0, corner1);
  }
  outDSInsets = (floatBitsToUint(dsInset) & 0xffffff00u) |
                (contourData.z >> CONTOUR_INKBLEED_COMPLEMENT_SHIFT);
}
#endif

#if defined(@FRAGMENT) || defined(@COMPUTE)
// True if we are processing a spoke for the depthStencil shader. Those shaders
// expect different tessData than the others.
INLINE bool isDepthStencilSpoke(float dsStrokeOutsetScale)
{
  // depthStencil is indicated via sign(dsStrokeOutsetScale).
  return dsStrokeOutsetScale >= .0;
}

// True if we are processing a depthStencil *polar* stroke (not hairline), which
// finds its outsets, including joins, here in the tessellator.
INLINE bool isDepthStencilPolarStroke(float dsStrokeOutsetScale)
{
  // Fills, their hairlines, and padding set dsStrokeOutsetScale to 0.
  return dsStrokeOutsetScale > .0;
}

// Computes the tessellation spoke for one vertex of a TessVertexSpan, using the
// values that tessSpanSetup() computed.
INLINE uint4 processTessSpoke(
    float2 p0,
    float2 p1,
    float2 p2,
    float2 p3,
    float2 joinTangent,
    float vertexIdx,
    float totalVertexCount,
    float parametricSegmentCount,
    float joinSegmentCount,
    float radsPerPolarSegment,
    float radsPerJoinSegment,
    float dsStrokeOutsetScale,
    float4 dsViewMatrix,
    uint dsInsets,
    uint contourIDWithFlags,
    uint tessellationMode)
{
  float2x2 tangents = find_cubic_tangents(p0, p1, p2, p3);
  // Colocate any padding vertices at T=0.
  vertexIdx = max(vertexIdx, .0);
  contourIDWithFlags = resolveContourBoundaryFlags(
      contourIDWithFlags,
      vertexIdx,
      totalVertexCount);

  // mergedVertexID/mergedSegmentCount are relative to the sub-section of the
  // instance this vertex belongs to (either the curve section that consists
  // of merged polar and parametric segments, or the join section composed of
  // just polar segments).
  //
  // Begin with the assumption that we belong to the curve section.
  float mergedSegmentCount = totalVertexCount - joinSegmentCount;
  float mergedVertexID = vertexIdx;
  bool isDSFillBisectorSpoke = false;
  bool isReflexBisectorSpoke = false;
  if (mergedVertexID <= mergedSegmentCount)
  {
    // We do belong to the curve section. Clear out any stroke join flags.
    contourIDWithFlags &= ~TESS_MASK_JOIN_TYPE;
  }
  else if (dsStrokeOutsetScale == .0)
  {
    // depthStencil fills only have joins for a bisector spoke. It sits on the
    // same corner as the curve's final spoke, so place it there, then swap in
    // the bisector's AA direction below.
    mergedVertexID = mergedSegmentCount;
    isDSFillBisectorSpoke = true;
  }
  else
  {
    // We actually belong to the join section following the curve. Construct
    // a point-cubic with rotation.
    p0 = p1 = p2 = p3;
    tangents = float2x2(tangents[1], joinTangent);
    parametricSegmentCount = 1.;
    mergedVertexID -= mergedSegmentCount;
    mergedSegmentCount = joinSegmentCount;
    radsPerPolarSegment = radsPerJoinSegment;
    bool isEmulatedCap = (contourIDWithFlags & TESS_FLAG_EMULATED_STROKE_CAP) !=
                         0u;
    if (isEmulatedCap ||
        (contourIDWithFlags & TESS_MASK_JOIN_TYPE) == TESS_FLAG_FEATHER_JOIN)
    {
      // Unlike cubics, typical joins don't emit spokes at the beginning
      // or end of the section (they share those spokes with their
      // neighbor cubics instead.)
      //
      // BUT, caps being emulated by joins don't have a neighbor to share
      // one of their sides with, so those do emit spokes at the beginning
      // and end of the section. Feather joins also need spokes at the
      // beginning and end.
      //
      // Preserve the same number of vertices, but adjust our stepping
      // parameters so we begin at T=0 and end at T=1. (The CPU should
      // have known we were going to add vertices here and increased our
      // count to make sure the tessellation would still be smooth).
      mergedSegmentCount -= 2.;
      --mergedVertexID;
    }
    bool isCapClosingSpoke = isEmulatedCap &&
                             (mergedVertexID == 0. ||
                              mergedVertexID == mergedSegmentCount);
    if (isCapClosingSpoke)
    {
      // The tessellator and vertex shader need to treat opening and
      // closing spokes of caps emulated as joins like normal cubic spokes
      // (leave them full-width as opposed to half so we don't create a
      // T-junction with the cubic edge we're capping, don't reposition
      // miter/bevel spokes, etc.).
      //
      // The purpose of these spokes is to stand in for what normally
      // would have been a neighboring full-length cubic spoke, but is
      // absent from the neighbor-less side of a 180-degree join that is
      // standing in for a cap.
      contourIDWithFlags &= ~TESS_MASK_JOIN_TYPE;
    }
    else if ((contourIDWithFlags & TESS_MASK_JOIN_TYPE) != TESS_FLAG_CUSP_JOIN)
    {
      contourIDWithFlags |= radsPerPolarSegment < .0 ? TESS_FLAG_LEFT_JOIN
                                                     : TESS_FLAG_RIGHT_JOIN;
    }
    if ((contourIDWithFlags & TESS_MASK_JOIN_TYPE) > TESS_FLAG_ROUND_JOIN)
    {
      // We belong to a miter or bevel join.
      float halfJoin = mergedSegmentCount * .5;
      if (mergedVertexID < halfJoin)
        contourIDWithFlags |= TESS_FLAG_JOIN_TANGENT_0;
      if (mergedSegmentCount > 3. && mergedVertexID > halfJoin - 1. &&
          mergedVertexID < halfJoin + 1.)
        contourIDWithFlags |= TESS_FLAG_JOIN_TANGENT_INNER;
      // Miter and bevel spokes snap to either the beginning or end
      // of the join section, and then get placed later on.
      mergedVertexID = mergedVertexID < halfJoin ? .0 : mergedSegmentCount;
    }
  }

  float2 tessCoord;
  float theta = .0; // Unused by (non-feathered) depthStencil.
  float2 spokeTangent = float2(1., .0); // [cos(theta == 0), sin(theta == 0)]
  if (mergedVertexID == .0 || mergedVertexID == mergedSegmentCount)
  {
    // Tessellated vertices at the beginning and end of the strip use exact
    // endpoints and tangents. This ensures crack-free seaming between
    // instances.
    bool isTan0 = mergedVertexID < mergedSegmentCount * .5;
    tessCoord = isTan0 ? p0 : p3;
    spokeTangent = isTan0 ? tangents[0] : tangents[1];
    if (!isDepthStencilSpoke(dsStrokeOutsetScale))
      theta = atan2(spokeTangent);
  }
  else if ((contourIDWithFlags & TESS_FLAG_RETROFIT_TRI_STRIP) != 0u)
  {
    // This cubic should actually be drawn as a (non-AA) 5-point triangle
    // strip: [p0, p1, p3, p2, joinTangent]. This is used to reduce draws
    // and pipeline transitions by squeezing in triangles that don't
    // otherwise need special state or shading logic.
    tessCoord = p0;
    if (mergedVertexID >= float(OUTER_CUBIC_PATCH_SEGMENT_SPAN / 2u))
      tessCoord = p1;
    if (mergedVertexID >= float(OUTER_CUBIC_PATCH_SEGMENT_SPAN * 3u / 4u))
      tessCoord = p2;
    if (mergedVertexID >= float(OUTER_CUBIC_PATCH_SEGMENT_SPAN * 7u / 8u))
      tessCoord = joinTangent;
  }
  else
  {
    float T, polarT;
    if (parametricSegmentCount == mergedSegmentCount)
    {
      // There are no polar vertices. This is (probably) a fill. Vertices
      // are spaced evenly in parametric space.
      T = mergedVertexID / parametricSegmentCount;
      polarT = .0; // Set polarT != T to ensure we calculate the
                   // parametric tangent later.
    }
    else
    {
      // Compute the location and tangent direction of the tessellated
      // stroke vertex with the integral id "mergedVertexID", where
      // mergedVertexID is the sorted-order index of parametric and polar
      // vertices. Start by finding the tangent function's power basis
      // coefficients. These define a tangent direction (scaled by some
      // uniform value) as:
      //
      //                                                 |T^2|
      //     Tangent_Direction(T) = dx,dy = |A  2B  C| * |T  |
      //                                    |.   .  .|   |1  |
      float2 A, B, C = p1 - p0;
      float2 D = p3 - p0;
      float2 E = p2 - p1;
      B = E - C;
      A = -3. * E + D;
      // FIXME(crbug.com/800804,skbug.com/11268): Consider normalizing the
      // exponents in A,B,C at this point in order to prevent fp32
      // overflow.

      // Now find the coefficients that give a tangent direction from a
      // parametric vertex ID:
      //
      //  Tangent_Direction(parametricVertexID) = dx,dy =
      //
      //                     |parametricVertexID^2|
      //      |A  B_  C_| *  |parametricVertexID  |
      //      |.   .   .|    |1                   |
      //
      float2 B_ = B * (parametricSegmentCount * 2.);
      float2 C_ = C * (parametricSegmentCount * parametricSegmentCount);

      // Run a binary search to determine the highest parametric vertex
      // that is located on or before the mergedVertexID. A merged ID is
      // determined by the sum of complete parametric and polar segments
      // behind it. i.e., find the highest parametric vertex where:
      //
      //    parametricVertexID + floor(numPolarSegmentsAtParametricT) <=
      //    mergedVertexID
      //
      float lastParametricVertexID = .0;
      float maxParametricVertexID = min(
          parametricSegmentCount - 1.,
          mergedVertexID);
      // FIXME(crbug.com/800804,skbug.com/11268): This normalize() can
      // overflow.
      float2 tan0norm = normalize(tangents[0]);
      float negAbsRadsPerSegment = -abs(radsPerPolarSegment);
      float maxRotation0 = (1. + mergedVertexID) * abs(radsPerPolarSegment);
      for (int p = MAX_PARAMETRIC_SEGMENTS_LOG2 - 1; p >= 0; --p)
      {
        // Test the parametric vertex at lastParametricVertexID + 2^p.
        float testParametricID = lastParametricVertexID + exp2(float(p));
        if (testParametricID <= maxParametricVertexID)
        {
          float2 testTan = testParametricID * A + B_;
          testTan = testParametricID * testTan + C_;
          float cosRotation = dot(normalize(testTan), tan0norm);
          float maxRotation = testParametricID * negAbsRadsPerSegment +
                              maxRotation0;
          maxRotation = min(maxRotation, PI);
          // Is rotation <= maxRotation? (i.e., is the number of
          // complete polar segments behind testT, + testParametricID
          // <= mergedVertexID?)
          if (cosRotation >= cos(maxRotation))
            lastParametricVertexID = testParametricID;
        }
      }

      // Find the T value of the parametric vertex at
      // lastParametricVertexID.
      float parametricT = lastParametricVertexID / parametricSegmentCount;

      // Now that we've identified the highest parametric vertex on or
      // before the mergedVertexID, the highest polar vertex is easy:
      float lastPolarVertexID = mergedVertexID - lastParametricVertexID;

      // Find the angle of tan0, or the angle between tan0norm and the
      // positive x axis.
      float theta0 = acos(clamp(tan0norm.x, -1., 1.));
      theta0 = tan0norm.y >= .0 ? theta0 : -theta0;

      // Find the tangent vector on the vertex at lastPolarVertexID.
      theta = lastPolarVertexID * radsPerPolarSegment + theta0;
      float2 norm = float2(sin(theta), -cos(theta));
      spokeTangent = float2(-norm.y, norm.x);

      // Find the T value where the tangent is orthogonal to norm. This is
      // a quadratic:
      //
      //     dot(norm, Tangent_Direction(T)) == 0
      //
      //                         |T^2|
      //     norm * |A  2B  C| * |T  | == 0
      //            |.   .  .|   |1  |
      //
      float a = dot(norm, A), b_over_2 = dot(norm, B), c = dot(norm, C);
      float discr_over_4 = max(b_over_2 * b_over_2 - a * c, .0);
      float q = sqrt(discr_over_4);
      if (b_over_2 > .0)
        q = -q;
      q -= b_over_2;

      // Roots are q/a and c/q. Since each curve section does not inflect
      // or rotate more than 180 degrees, there can only be one tangent
      // orthogonal to "norm" inside 0..1. Pick the root nearest .5.
      float _5qa = -.5 * q * a;
      float2 root = (abs(q * q + _5qa) < abs(a * c + _5qa)) ? float2(q, a)
                                                            : float2(c, q);
      polarT = (root.t != .0) ? root.s / root.t : .0;
      polarT = clamp(polarT, .0, 1.);

      // The root finder above can become unstable when lastPolarVertexID
      // == 0 (e.g., if there are roots at exatly 0 and 1 both). polarT
      // should always == 0 in this case.
      if (lastPolarVertexID == .0)
        polarT = .0;

      // Now that we've identified the T values of the last parametric and
      // polar vertices, our final T value for mergedVertexID is whichever
      // is larger.
      T = max(parametricT, polarT);
    }

    // Evaluate the cubic at T. Use De Casteljau's for its accuracy and
    // stability.
    float2 ab = unchecked_mix(p0, p1, T);
    float2 bc = unchecked_mix(p1, p2, T);
    float2 cd = unchecked_mix(p2, p3, T);
    float2 abc = unchecked_mix(ab, bc, T);
    float2 bcd = unchecked_mix(bc, cd, T);
    tessCoord = unchecked_mix(abc, bcd, T);

    // If we went with T=parametricT, then update theta. Otherwise leave it
    // at the polar theta found previously. (In the event that
    // parametricT == polarT, we keep the polar theta.)
    if (T != polarT)
    {
      spokeTangent = bcd - abc;
      if (!isDepthStencilSpoke(dsStrokeOutsetScale))
        theta = atan2(spokeTangent);
    }
  }

  uint tessData = 0u;
  uint outContourIDWithFlags = contourIDWithFlags;
  if (!isDepthStencilSpoke(dsStrokeOutsetScale))
  {
    if ((contourIDWithFlags & TESS_MASK_JOIN_TYPE) == TESS_FLAG_FEATHER_JOIN)
    {
      // Feather joins work out their stepping in the vertex shader, so we
      // emit the original tessellation parameters instead of just the tangent
      // angle and let the vertex shader work it all out.
      // Pack these as integers instead of using packHalf2x16() because the
      // latter does not work on ARM Mali.
      tessData = (uint(mergedSegmentCount) << 16) | uint(mergedVertexID);
    }
    else
    {
      // Otherwise, provide the vertex shader with "tangentAngle:miterRatio"
      // in z, both 16-bit unorm.
      // NOTE: multiply theta by 65536 (NOT 65535) because this is a cyclic
      // function, and 0xffff is the final discrete step before wrapping back
      // to 0. This also makes "& 0xffffu" the natural modular reduction of
      // the angle without having to mod().
      uint theta16 = uint(int(round(theta * (65536. / _2PI)))) & 0xffffu;
      uint miterRatio16 = 0u;
      if ((contourIDWithFlags & TESS_MASK_JOIN_TYPE) > TESS_FLAG_ROUND_JOIN)
      {
        // This spoke belongs to a miter or bevel join, which need the
        // miterRatio.
        float cosJoinAngle = clamp(
            cosine_between_vectors(tangents[0], tangents[1]),
            -1.,
            1.);
        // miterRatio is cos(joinAngle/2). Use a trig identity to find it.
        // NOTE: multiply by 65535 here because miterRatio is 0..1.
        miterRatio16 = uint(round(sqrt((1. + cosJoinAngle) * .5) * 65535.));
      }
      tessData = (theta16 << 16) | miterRatio16;
    }
  }
  else
  {
    float2 norm = float2(.0, .0);
    if (dot(spokeTangent, spokeTangent) > .0)
      norm = normalize(float2(spokeTangent.y, -spokeTangent.x));
    else if (isDepthStencilPolarStroke(dsStrokeOutsetScale))
      norm = float2(.0, -1.); // atan2(0, 0), matching legacy modes.
    float2 aaDir = norm;
    float2x2 M = make_float2x2(dsViewMatrix);
    float dsInset = uintBitsToFloat(dsInsets & 0xffffff00u);

    // The depthStencil TESS_FLAG inputs and outputs alias each other because
    // we ran out of bits. Clear the input flags on our output variable.
    outContourIDWithFlags &= ~TESS_MASK_DS_INPUT_ONLY;

    if (isDepthStencilPolarStroke(dsStrokeOutsetScale))
    {
      // Normals go to screen space as: M^-T * norm
      float2x2 inverseM = inverse(M);
      float2 screenNorm = MUL(norm, inverseM);
      aaDir = screenNorm;

      // Inset the stroke when inkbleed isn't fully on, to counteract the
      // thickening effect. Each edge is inset proportionally to the Manhattan
      // width of its screen-space normal, which is precisely how much inkbleed
      // thickens the spoke.
      float shrink = dsInset * manhattan_width(aaDir);

      // Unlike legacy modes, depthStencil strokes compute their outsets,
      // including joins, here in the tessellator.
      float2 strokeOutset = norm;
      uint joinType = contourIDWithFlags & TESS_MASK_JOIN_TYPE;
      if (joinType > TESS_FLAG_ROUND_JOIN)
      {
        // This spoke belongs to a miter, bevel, or miterClip join.
        float cosJoinAngle = clamp(
            cosine_between_vectors(tangents[0], tangents[1]),
            -1.,
            1.);
        // miterRatio is strokeRadius/miterRadius, which comes out to
        // cos(joinAngle/2). Use the identity: cos(t/2) == sqrt((1 + cos(t))/2).
        float miterRatioPow2 = .5 * cosJoinAngle + .5;
        float miterRatio = sqrt(miterRatioPow2);
        float sinJoinAngleOver2 = sqrt(max(1. - miterRatioPow2, .0));
        if (!isExactlyOneFlagSet(
                contourIDWithFlags,
                TESS_FLAG_JOIN_TANGENT_0,
                TESS_FLAG_LEFT_JOIN))
        {
          sinJoinAngleOver2 = -sinJoinAngleOver2;
        }
        // Find the bisector by rotating norm by joinAngle/2.
        float2x2 rot = float2x2(
            miterRatio,
            sinJoinAngleOver2,
            -sinJoinAngleOver2,
            miterRatio);
        float2 bisector = MUL(rot, norm);
        // Bevels have 2 spokes (0 inner), miters have 3 (1 inner), and
        // miterClips have 4 (2 inner).
        bool isInnerJoinSpoke = (contourIDWithFlags &
                                 TESS_FLAG_JOIN_TANGENT_INNER) != 0u;
        if (joinType == TESS_FLAG_MITER_CLIP_JOIN)
        {
          // For now, square caps are the only miterClips: 180-degree joins with
          // a miter limit of 1. Every spoke sits on a corner at norm +
          // bisector. The inner pair outsets AA along the bisector, the outer
          // pair along norm.
          strokeOutset = norm + bisector;
          if (isInnerJoinSpoke)
            aaDir = MUL(bisector, inverseM); // Like bevels, don't update shrink
        }
        else if (
            joinType == TESS_FLAG_BEVEL_JOIN ||
            miterRatio < 1. / RIVE_MITER_LIMIT)
        {
          // Bevel (or a miter past the miter limit). Spokes stay on the
          // curve, except a reverted miter's center, which sits on the bevel
          // edge. They all outset AA along the bisector.
          if (isInnerJoinSpoke)
            strokeOutset = bisector * miterRatio;
          // Even though we are changing aaDir, don't recompute shrink. We are
          // one of two colocated spokes, and we have to stay welded to our
          // neighbor as we shrink.
          aaDir = MUL(bisector, inverseM);
          // The vertex shader treats MSAA bevels (and butt caps) as a special
          // case and manually inkbleeds them 1/2px. MSAA doesn't need inkbleed,
          // but every analytic AA mode inkbleeds bevels, so we do it in MSAA
          // as well, just to match.
          // NOTE: tessellationMode only carries the TESS_FLAG_DS_OUT_MSAA_BEVEL
          // bit in MSAA mode.
          outContourIDWithFlags |= TESS_FLAG_DS_OUT_MSAA_BEVEL &
                                   tessellationMode;
        }
        else
        {
          // Miter. Every join spoke sits on the miter corner; the center spoke
          // outsets AA along the bisector, the others along their own sides.
          strokeOutset = bisector * (1. / miterRatio);
          if (isInnerJoinSpoke)
            aaDir = MUL(bisector, inverseM);
          // Every miter spoke sits on the same corner, so they all shrink by
          // the average of both sides' widths. (Otherwise the corner would
          // spur.) Reflect norm across the bisector to find the other side's
          // normal.
          float2 neighborNorm = (2. * miterRatio) * bisector - norm;
          float neighborShrink = dsInset *
                                 manhattan_width(MUL(neighborNorm, inverseM));
          float averageShrink = (shrink + neighborShrink) * .5;
          // The average only lands the corner on the bisector. When the sides
          // shrink by different amounts, their shrunk edges intersect off to
          // one side of it. Slide the corner there, perpendicular to the
          // bisector, by: (difference in widths) / (2 * sin(joinAngle/2)).
          // ("norm - miterRatio * bisector" is that perpendicular, with length
          // sin(joinAngle/2).) A collapsed side stops at the centerline.
          if (averageShrink < 1.)
          {
            float clampedShrink = min(shrink, 1.);
            float clampedNeighborShrink = min(neighborShrink, 1.);
            averageShrink = (clampedShrink + clampedNeighborShrink) * .5;
            float sinJoinAngleOver2Pow2 = max(1. - miterRatioPow2, 1e-4);
            float slide = (clampedNeighborShrink - clampedShrink) /
                          (2. * sinJoinAngleOver2Pow2);
            // strokeOutset gets scaled by "1 - shrink" when we pack it.
            strokeOutset += (norm - miterRatio * bisector) *
                            (slide / (1. - averageShrink));
          }
          shrink = averageShrink;
        }
        // An axis-aligned bisector would outset straight along its axis and
        // chamfer the AA at the corner. Lean toward our own side of the join
        // instead, so the corner stays square.
        float2 absAADir = abs(aaDir);
        if (absAADir.x <= AA_AXIS_TOLERANCE * absAADir.y)
          aaDir.x = screenNorm.x;
        if (absAADir.y <= AA_AXIS_TOLERANCE * absAADir.x)
          aaDir.y = screenNorm.y;
      }

      // Now that the strokes have been outset in path space, finish
      // transforming them to screen space.
      // (p0..p3 already arrived pre-translated, so we just need the 2x2.)
      tessCoord = MUL(M, tessCoord);

      if (shrink < 1.)
      {
        // The shrink fits. Pack the strokeOutset into 32-bit tessData. Since we
        // are limited in precision, use unorm16 normalized relative to
        // "strokeRadius * matrixMaxScale". i.e.:
        //
        //   [-RIVE_MITER_LIMIT, +RIVE_MITER_LIMIT] => [0, 0xffff]
        //
        // (This works because strokeOutset is never wider than the miter
        // limit.)
        //
        // At 1000px wide, this errs by up to ~0.03px everywhere.
        // fp16 would err by up to ~0.12px on normal spokes and ~0.5px on
        // miters.
        tessData = packUnorm2x16(
            MUL(M, strokeOutset) * ((1. - shrink) * dsStrokeOutsetScale) + .5);
      }
      else
      {
        // We can't shrink past the stroke's centerline. Collapse onto it and
        // fade. tessData carries the coverage multiplier instead.
        float inkbleedComplement = float(dsInsets & 0xffu);
        outContourIDWithFlags |= TESS_FLAG_DS_OUT_STROKE_COLLAPSED;
        tessData = floatBitsToUint(
            ((1. / 255.) / shrink - (1. / 255.)) * inkbleedComplement + 1.);
      }
    }
    else
    {
      // Fill (and hairline) path.
      if (isDSFillBisectorSpoke)
      {
        // tessSpanSetup() sent the bisector (already flipped for a backwards
        // contour) in joinTangent, and whether the corner is reflex in
        // radsPerJoinSegment.
        aaDir = joinTangent;
        isReflexBisectorSpoke = radsPerJoinSegment != .0;
      }
      else
      {
        // We rotated the screen-space tangent 90 deg with [y, -x], which
        // should have been [-y, x] for a mirrored contour.
        if ((contourIDWithFlags & TESS_FLAG_MIRRORED) != 0u)
          aaDir = -aaDir;
      }
    }

    // The vertex shader only needs to know which of 8 screen-space directions
    // to outset AA into. (4 bits.)
    float2 aaSigns = aaOutsetSigns(aaDir);
    if (aaSigns.x < .0)
      outContourIDWithFlags |= TESS_FLAG_DS_OUT_AA_LEFT;
    if (aaSigns.x > .0)
      outContourIDWithFlags |= TESS_FLAG_DS_OUT_AA_RIGHT;
    if (aaSigns.y < .0)
      outContourIDWithFlags |= TESS_FLAG_DS_OUT_AA_UP;
    if (aaSigns.y > .0)
      outContourIDWithFlags |= TESS_FLAG_DS_OUT_AA_DOWN;

    if (!isDepthStencilPolarStroke(dsStrokeOutsetScale))
    {
      // Inset fills (and their hairlines) when inkbleed isn't fully on, to
      // counteract the thickening effect.
      if (dsInset == .0 || isReflexBisectorSpoke ||
          (mergedVertexID != .0 && mergedVertexID != mergedSegmentCount))
        tessCoord -= aaSigns * dsInset;
      else
        // Corner. tessSpanSetup() already inset these.
        tessCoord = mergedVertexID == .0 ? dsViewMatrix.xy : dsViewMatrix.zw;
    }
  }
  return uint4(floatBitsToUint(tessCoord), tessData, outContourIDWithFlags);
}
#endif
