/*
 * Copyright 2026 Rive
 */

// Returns true if the current vertex belongs to a stroke (or hairline, which is
// just treated as a special kind of stroke by the time we reach this shader).
// NOTE: In C++ and the tessellator, hairlines are generalized with fills, so
// grouping them together with strokes now is a departure from how they've been
// treated previously.
INLINE bool isStroke()
{
#ifdef @DS_STROKE
  if (@DS_STROKE)
    return true;
#endif
  return false;
}

// Defined as a function because Naga doesn't accept any operation on a
// specialization constant, including "!@DS_STROKE".
INLINE bool isContourClosed(uint contourFlags)
{
  // Fills and hairlines are always closed. Strokes (and hairlines, which share
  // the stroke shader) encode whether they are closed in their flags.
#ifdef @DS_STROKE
  if (@DS_STROKE)
    return (contourFlags & CONTOUR_FLAG_CLOSED) != 0u;
#endif
  return true;
}

#ifdef @VERTEX
ATTR_BLOCK_BEGIN(Attrs)
// No attributes: everything comes from the vertex index.
ATTR_BLOCK_END
#endif

VARYING_BLOCK_BEGIN
NO_PERSPECTIVE VARYING(0, float4, v_paint);
#ifdef @ENABLE_ADVANCED_BLEND
@OPTIONALLY_FLAT VARYING(1, half, v_blendMode);
#endif
#ifdef @ENABLE_MODULATED_IMAGE
NO_PERSPECTIVE VARYING(2, float3, v_image);
#endif
VARYING_BLOCK_END

#ifdef @VERTEX

VERTEX_MAIN(@drawVertexMain, Attrs, attrs, _vertexIdx, _instanceIdx)
{
  VARYING_INIT(v_paint, float4);
  #ifdef @ENABLE_ADVANCED_BLEND
  VARYING_INIT(v_blendMode, half);
  #endif
  #ifdef @ENABLE_MODULATED_IMAGE
  VARYING_INIT(v_image, float3);
  #endif

  int vertexIdx = _vertexIdx;

  int patchIdx;
  int patchSpokeIdx;
  int patchTessSpokeStride;
  float outset = .0;
  float coverage = 1.;
  bool isFillMidpointVertex = false;

  if (isStroke())
  {
    // Strokes (and hairlines) require virtual patch resolution on the vertex
    // index. _vertexIdx arrives initially packed as follows:
    //
    //  31                                5 4         1 0
    // +-----------------------------------+-----------+----------+
    // |         virtual patch idx         |   spoke   |top/bottom|
    // +-----------------------------------+-----------+----------+
    // |<--- baseVertex + index buffer --->|<--- index buffer --->|
    //
    // (Where the "virtual patch idx" is the draw call's baseVertex
    //  (baseVirtualPatch << 5), plus the index buffer's repetition idx.)
    uint virtualPatchIdx = uint(vertexIdx) >> DS_VIRTUAL_STROKE_PATCH_IDX_SHIFT;
    // Clamped for the same reason as LOAD_TESS_SPOKE.
    virtualPatchIdx = min(virtualPatchIdx, uniforms.virtualPatchCount - 1u);
    int patchLocalVertexIdx = int(
        bitfieldExtract(uint(vertexIdx), 0, DS_VIRTUAL_STROKE_PATCH_IDX_SHIFT));

    // Virtual patch buffer entries are packed as:
    //
    //  31   27 26             7 6        5 4                    0
    // +-------+----------------+----------+----------------------+
    // | flags | real patch idx |   band   |          0           |
    // +-------+----------------+----------+----------------------+
    int virtualPatchBits =
  #ifndef @DS_STROKE
        0; // (Unreachable. VirtualPatchBuffer is only defined for strokes.)
  #else
        int(STORAGE_BUFFER_LOAD1(@virtualPatchBuffer, virtualPatchIdx));
  #endif

    // Resolve vertexIdx to:
    //
    //  31   27 26             7 6        5 4         1 0
    // +-------+----------------+----------+-----------+----------+
    // | flags | real patch idx |   band   |   spoke   |top/bottom|
    // +-------+----------------+----------+-----------+----------+
    // |<------ virtual patch buffer ----->|<--- index buffer --->|
    vertexIdx = virtualPatchBits | patchLocalVertexIdx;

    patchIdx = int(bitfieldExtract(
        uint(vertexIdx),
        DS_STROKE_PATCH_IDX_SHIFT,
        VERTEX_FLAGS_SHIFT - DS_STROKE_PATCH_IDX_SHIFT));
    patchSpokeIdx = int(bitfieldExtract(
        uint(vertexIdx),
        DS_STROKE_SPOKE_SHIFT,
        DS_STROKE_BAND_SHIFT - DS_STROKE_SPOKE_SHIFT));
    patchTessSpokeStride = int(MIDPOINT_FAN_PATCH_SEGMENT_SPAN);

    // AA polar strokes come in with 3 bands: AA (0), solid body (1), AA (2).
    // Hairlines come in with 1 band: AA (0).
    // MSAA strokes come in with 1 band: solid body (1).
    uint band = bitfieldExtract(
        uint(vertexIdx),
        DS_STROKE_BAND_SHIFT,
        DS_STROKE_PATCH_IDX_SHIFT - DS_STROKE_BAND_SHIFT);
    uint isBottom = bitfieldExtract(uint(vertexIdx), 0, DS_STROKE_SPOKE_SHIFT);
    uint lane = band + isBottom;
    outset = lane < 2u ? 1. : -1.;
    if (lane == 0u || lane == 3u)
      coverage = .0;
  }
  else
  {
    // Since there are no actual vertex attrib buffers, Rive smuggles in flags
    // via vertex ID. This proves to be a very efficient way of drawing
    // different variations of things without changing pipeline state or push
    // constants.
    bool isOuterCubicPatch = (vertexIdx & VERTEX_FLAG_OUTER_CUBIC_FILL) != 0;
    // Fills have their baseVertex built in directly to _vertexIdx.
    int patchIdxShift = DS_FILL_PATCH_IDX_SHIFT(isOuterCubicPatch);
    // Vertex indices for fills are packed as:
    //
    //  31   27 26            patchIdxShift patchIdxShift-1      0
    // +-------+---------------------------+----------------------+
    // | flags |         patch idx         |   local vertex idx   |
    // +-------+---------------------------+----------------------+
    // |<--- baseVertex + index buffer --->|<--- index buffer --->|
    patchIdx = int(bitfieldExtract(
        uint(vertexIdx),
        patchIdxShift,
        VERTEX_FLAGS_SHIFT - patchIdxShift));
    patchSpokeIdx = int(bitfieldExtract(uint(vertexIdx), 0, patchIdxShift));
    patchTessSpokeStride = isOuterCubicPatch
                               // outerCubics tessellate a redundant bowtie
                               // spoke at the end of every patch (for AA),
                               // which is never referenced by the depthStencil
                               // fill index buffers. But we still need to
                               // stride over it when indexing into the
                               // tessellation texture.
                               ? int(OUTER_CUBIC_PATCH_SEGMENT_SPAN_PLUS_BOWTIE)
                               : int(MIDPOINT_FAN_PATCH_SEGMENT_SPAN);
    if (!isOuterCubicPatch && patchSpokeIdx == DS_MIDPOINT_VERTEX_IDX)
    {
      patchSpokeIdx = 0;
      isFillMidpointVertex = true;
    }
  }

  // Fetch our tessellation spoke.
  // NOTE: In the case of the contour-closing spoke, this will be the wrong
  // data. It gets patched shortly after.
  int tessSpokeIdx = patchIdx * patchTessSpokeStride + patchSpokeIdx;
  uint4 tessSpokeData = LOAD_TESS_SPOKE(tessSpokeIdx);
  uint contourIDWithFlags = tessSpokeData.w;
  uint contourID = contourIDWithFlags & CONTOUR_ID_MASK;
  bool isContourClosingSpoke = false;

  // The contour-closing spoke reaches into our neighbor's contour. Update
  // contourID to our own before fetching data. (The tessellator guarantees the
  // invariant that "contourID == neighborContourID - 1".)
  if (patchSpokeIdx == patchTessSpokeStride &&
      (contourIDWithFlags & TESS_FLAG_FIRST_IN_MEMORY) != 0u)
  {
    --contourID;
    isContourClosingSpoke = true;
  }

  // Fetch and unpack the contour.
  // NOTE: The contourID is guaranteed to be >= 1 at this point, but clamp it
  // anyway because in the event of a bug, a buffer load at index "0u - 1" can
  // be very serious and hard to catch.
  uint contourStartIdx = (max(contourID, 1u) - 1u) * 2u;
  uint4 contourData = STORAGE_BUFFER_LOAD4(@contourBuffer, contourStartIdx);
  float2 screenMidpoint = uintBitsToFloat(contourData.xy); // Pre-xformed by CPU
  uint contourFlags = contourData.z;
  uint pathID = contourFlags & CONTOUR_PATH_ID_MASK;
  uint firstSpokeIndexMemory = contourData.w;

  // Fetch and unpack the common path data that rides along per contour.
  // (Packing per contour eliminates a chained, dependent fetch on pathID and
  // improves performance.)
  uint4 contourPathData = STORAGE_BUFFER_LOAD4(
      @contourBuffer,
      contourStartIdx + 1u);
  uint pathParams = contourPathData.x;
  uint simplePaintValue = contourPathData.y;
  ushort pathZIndex = cast_uint_to_ushort(pathParams >> 16u);

  if (isContourClosingSpoke)
  {
    // The contour-closing spoke reached into our neighbor's contour. It needs
    // to either wrap back around to the starting spoke (fills, closed strokes),
    // or else stay clamped at the final spoke (open strokes).
    tessSpokeData = LOAD_TESS_SPOKE(
        isContourClosed(contourFlags) ? int(firstSpokeIndexMemory)
                                      : tessSpokeIdx - 1);
    contourIDWithFlags = tessSpokeData.w;
  }

  // Pre-transformed by the tessellator.
  float2 screenCoord = uintBitsToFloat(tessSpokeData.xy);

  // Depth encodes the coverage before any fading for when stroke width < 1px.
  // This way, the solid body band (which gets drawn without a depth prepass)
  // still wins every overlap.
  uint depthCoverage8;
  if (isStroke())
  {
    // Quantize depth coverage to 254 discrete values. This way, the color
    // pass can be exactly 1 (8-bit) ULP larger, allowing exactly 1 fragment
    // to pass. (The one with largest coverage.)
    depthCoverage8 = uint(coverage * 254.);
    bool isStrokeDepthPass = (vertexIdx & VERTEX_FLAG_STROKE_DEPTH_PASS) != 0;
    if (!isStrokeDepthPass)
      ++depthCoverage8;
  }
  else
  {
    depthCoverage8 = 0xffu; // Fills always have full coverage.
  }

  if (isStroke())
  {
    // NOTE: 'outset' is only ever -1, 0, or +1.
    float aaOutsetPx = (coverage == .0) ? outset : .0;

    bool isHairlineStroke = (vertexIdx & VERTEX_FLAG_HAIRLINE_STROKE) != 0;
    if (!isHairlineStroke)
    {
      // Ensure strokes always emit clockwise triangles. A left-handed matrix
      // and a mirrored (backwards) contour each flip the outside.
      if (isExactlyOneFlagSet(
              contourIDWithFlags,
              TESS_FLAG_NEGATIVE_DETERMINANT,
              TESS_FLAG_MIRRORED))
      {
        outset = -outset;
        aaOutsetPx = -aaOutsetPx;
      }

      // Joins only emanate from the outer side of the stroke (except full
      // round joins, which emit both sides like curves).
      if ((contourIDWithFlags & TESS_FLAG_LEFT_JOIN) != 0u)
        outset = min(outset, .0);
      if ((contourIDWithFlags & TESS_FLAG_RIGHT_JOIN) != 0u)
        outset = max(outset, .0);
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_STROKE_COLLAPSED) != 0u)
      {
        // The "shrinkbleed" inset for strokes collapsed this spoke onto the
        // centerline. Fade it instead of insetting further.
        coverage *= uintBitsToFloat(tessSpokeData.z);
      }
      else
      {
        // The tessellator already wrote every stroke outset, joins included, in
        // screen space. Their lengths are normalized relative to
        // "strokeRadius * matrixMaxScale". i.e.:
        //
        //   [0, 0xffff] => [-RIVE_MITER_LIMIT, +RIVE_MITER_LIMIT]
        //
        // (This works because strokeOutset is never wider than the miter
        // limit.)
        float2 strokeOutset = unpackUnorm2x16(tessSpokeData.z) *
                                  (2. * RIVE_MITER_LIMIT) +
                              -RIVE_MITER_LIMIT;
        // Strokes repurpose "screenMidpoint" since they don't use the real
        // midpoint.
        float strokeRadiusTimesMatrixMaxScale = screenMidpoint.y;
        screenCoord += strokeOutset *
                       (outset * strokeRadiusTimesMatrixMaxScale);
      }
      // Treat MSAA bevels (and butt caps) as a special case and manually
      // inkbleed them 1/2px. MSAA doesn't need inkbleed, but every analytic AA
      // mode inkbleeds bevels, so we do it in MSAA as well, just to match.
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_MSAA_BEVEL) != 0u)
        aaOutsetPx = .5 * outset;
    }

    if (aaOutsetPx != .0)
    {
      // AA outsets are diagonal in screen space, or straight along an axis for
      // a near axis-aligned normal. This offsets the AA edge in "Manhattan"
      // distance instead of Euclidean, which is exactly what we want for square
      // pixels. The tessellator already decided which of the 8 directions we
      // should outset into.
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_AA_LEFT) != 0u)
        screenCoord.x -= aaOutsetPx;
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_AA_RIGHT) != 0u)
        screenCoord.x += aaOutsetPx;
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_AA_UP) != 0u)
        screenCoord.y -= aaOutsetPx;
      if ((contourIDWithFlags & TESS_FLAG_DS_OUT_AA_DOWN) != 0u)
        screenCoord.y += aaOutsetPx;
    }
  }
  else if (isFillMidpointVertex)
  {
    screenCoord = screenMidpoint;
  }

  // Paint matrices operate on the fragment shader's "_fragCoord", which
  // counts from memory row 0. A bottom up target needs it flipped into Rive
  // pixel space.
  float2 fragCoord = screenCoord;
  #ifdef @ENABLE_RENDER_TARGET_BOTTOM_UP
  if (uniforms.renderTargetBottomUp != 0u)
  {
    fragCoord.y = float(uniforms.renderTargetHeight) - fragCoord.y;
  }
  #endif

  #ifdef @ENABLE_CLIP_RECT
  if (@ENABLE_CLIP_RECT)
  {
    // clipRectInverseMatrix transforms from pixel coordinates to a space
    // where the clipRect is the normalized rectangle: [-1, -1, 1, 1].
    float2x2 clipRectInverseMatrix = make_float2x2(
        uintBitsToFloat(STORAGE_BUFFER_LOAD4(
            @pathBuffer,
            pathID * PATH_DATA_ELEMENT_COUNT + 5u)));
    float4 clipRectInverseTranslate = uintBitsToFloat(STORAGE_BUFFER_LOAD4(
        @pathBuffer,
        pathID * PATH_DATA_ELEMENT_COUNT + 6u));
    set_clip_rect_plane_distances(
        clipRectInverseMatrix,
        clipRectInverseTranslate.xy,
        fragCoord CLIP_CONTEXT_UNPACK);
  }
  #endif // ENABLE_CLIP_RECT

  bool colorWriteDisabled = (vertexIdx & VERTEX_FLAG_DISABLE_COLOR_WRITE) != 0;
  if (colorWriteDisabled)
  {
    // No color writes. Skip the paint fetches and, in case the pipeline
    // hasn't explicitly disabled color writes, output a fully transparent
    // solid color.
    v_paint = float4(.0, .0, .0, .0);
  #ifdef @ENABLE_ADVANCED_BLEND
    // advanced_blend_coeffs still runs, so make sure we're not feeding it
    // garbage to avoid NaN edge cases
    v_blendMode = float(BLEND_SRC_OVER);
  #endif
  #ifdef @ENABLE_MODULATED_IMAGE
    v_image = float3(0.0, 0.0, 0.0);
  #endif
  }
  else
  {
    uint paintType = bitfieldExtract(pathParams, 0, 4);
    bool paintHasAdvancedBlend = false;
  #ifdef @ENABLE_ADVANCED_BLEND
    if (@ENABLE_ADVANCED_BLEND)
    {
      uint blendMode = bitfieldExtract(pathParams, 4, 4);
      v_blendMode = float(blendMode);
      paintHasAdvancedBlend = blendMode != BLEND_SRC_OVER;
    }
  #endif

    // Unpack the paint once we have a position.
    if (paintType == SOLID_COLOR_PAINT_TYPE)
    {
      v_paint = float4(unpackUnorm4x8(simplePaintValue));
      if (paintHasAdvancedBlend)
      {
        // Advanced blends take an unmultiplied color, so coverage only
        // belongs in alpha.
        v_paint.a *= coverage;
      }
      else
      {
        v_paint *= coverage;
      }
    }
    else // Gradient.
    {
      float2x2 paintMatrix = make_float2x2(uintBitsToFloat(STORAGE_BUFFER_LOAD4(
          @pathBuffer,
          pathID * PATH_DATA_ELEMENT_COUNT + 3u)));

      float4 paintTranslate = uintBitsToFloat(STORAGE_BUFFER_LOAD4(
          @pathBuffer,
          pathID * PATH_DATA_ELEMENT_COUNT + 4u));

      float additivenessComplement = uintBitsToFloat(simplePaintValue);
      v_paint = packGradientData(
          fragCoord,
          paintMatrix,
          paintTranslate.xy,
          paintTranslate.zw,
          paintType,
          additivenessComplement,
          coverage);
    }

  #ifdef @ENABLE_MODULATED_IMAGE
    if (@ENABLE_MODULATED_IMAGE && (pathParams & PAINT_FLAG_HAS_IMAGE) != 0u)
    {
      float2x2 imageMatrix = make_float2x2(uintBitsToFloat(STORAGE_BUFFER_LOAD4(
          @pathBuffer,
          pathID * PATH_DATA_ELEMENT_COUNT + 7u)));
      float4 paintTranslateAndLOD = uintBitsToFloat(STORAGE_BUFFER_LOAD4(
          @pathBuffer,
          pathID * PATH_DATA_ELEMENT_COUNT + 8u));
      float2 imageCoord = MUL(imageMatrix, fragCoord) + paintTranslateAndLOD.xy;

      // Add 1 to the LOD because a z value of 0 means "we don't have an
      // image"
      float imageZ = 1. + paintTranslateAndLOD.z;
      v_image = float3(imageCoord.x, imageCoord.y, imageZ);
    }
    else
    {
      v_image = float3(0.0, 0.0, 0.0);
    }
  #endif
  }

  float4 pos = RENDER_TARGET_COORD_TO_CLIP_COORD(screenCoord);
  #ifdef @POST_INVERT_Y
  pos.y = -pos.y;
  #endif
  pos.z = packNormalizedDepth(pathZIndex, depthCoverage8);

  VARYING_PACK(v_paint);
  #ifdef @ENABLE_ADVANCED_BLEND
  VARYING_PACK(v_blendMode);
  #endif
  #ifdef @ENABLE_MODULATED_IMAGE
  VARYING_PACK(v_image);
  #endif
  EMIT_VERTEX(pos);
}
#endif // @VERTEX

#ifdef @FRAGMENT

  #ifdef @RENDER_TO_UAV
PLS_MAIN(@drawFragmentMain)
  #else
FRAG_DATA_MAIN(half4, @drawFragmentMain)
  #endif
{
  VARYING_UNPACK(v_paint, float4);
  #ifdef @ENABLE_MODULATED_IMAGE
  VARYING_UNPACK(v_image, float3);
  #endif
  #ifdef @ENABLE_ADVANCED_BLEND
  VARYING_UNPACK(v_blendMode, half);
  #endif

  #ifdef @ENABLE_ADVANCED_BLEND
  ushort blendMode = cast_half_to_ushort(v_blendMode);
  bool paintHasAdvancedBlend = @ENABLE_ADVANCED_BLEND &&
                               blendMode != BLEND_SRC_OVER;
  #else
  const bool paintHasAdvancedBlend = false;
  #endif

  // Unpack the paint color, with coverage modulated in.
  half4 color;
  if (v_paint.a >= .0) // Is the paint a solid color?
  {
    // v_paint was sent unmultiplied for advanced-blend draws and
    // premultiplied otherwise, matching paintHasAdvancedBlend.
    // v_paint is already pre-modulated by coverage.
    color = cast_float4_to_half4(v_paint);
  }
  else // Paint is a gradient.
  {
    float2 gradTexCoord = getGradientUV(
        v_paint,
        uniforms.gradTextureYScale,
        uniforms.gradTextureYBias);
    color = TEXTURE_SAMPLE_LOD(@gradTexture, gradSampler, gradTexCoord, .0);
    if (isStroke())
    {
      color.a *= getGradientCoverage(v_paint);
    }

    if (!paintHasAdvancedBlend)
    {
      // Premultipy the gradient if we aren't using advanced blend.
      // (The gradient texture is always unmultiplied so that we don't
      // lose color data while doing the hardware filter.)
      color.rgb *= color.a;
      // Only non-advanced blend supports additiveness.
      color.a *= getGradientAdditivenessComplement(v_paint);
    }
  }

  #ifdef @ENABLE_MODULATED_IMAGE
  if (@ENABLE_MODULATED_IMAGE && v_image.z > 0.0)
  {
    half lod = v_image.z - 1.;
    half4 imageColor = TEXTURE_SAMPLE_DYNAMIC_LOD(
        @imageTexture,
        imageSampler,
        v_image.rg,
        lod);

    // Images are always premultiplied so the (transparent) background color
    // doesn't bleed into the edges during the hardware filter; unmultiply
    // to match this draw's convention if needed.
    if (paintHasAdvancedBlend)
      imageColor = make_half4(unmultiply_rgb(imageColor), imageColor.a);

    color *= imageColor;
  }
  #endif

  #if defined(@ENABLE_ADVANCED_BLEND) && !defined(@FIXED_FUNCTION_COLOR_OUTPUT)
    // Do the color portion of the blend mode in the shader.
    #ifdef @RENDER_TO_UAV
  half4 dstColorPremul = PLS_LOAD4F_UAV(@dstColorUav);
    #else
  half4 dstColorPremul = DST_COLOR_FETCH(@dstColorTexture);
    #endif
  color.rgb = advanced_color_blend(color.rgb, dstColorPremul, blendMode);
  // Premultiply before the hardware srcOver portion of the blend equation.
  color.rgb *= color.a;
  #elif defined(@RENDER_TO_UAV)
  // No hardware blend unit on this path; src-over happens in the shader.
  half4 dstColorPremul = PLS_LOAD4F_UAV(@dstColorUav);
  #endif

  color.rgb = add_dither_if_alpha_nonzero(
      color.rgb,
      color.a,
      _fragCoord.xy,
      uniforms.ditherScale,
      uniforms.ditherBias);

  #ifdef @RENDER_TO_UAV
  // Only an all-zero color is a no-op. Additive paints carry alpha 0 with
  // nonzero rgb.
  if (any(notEqual(color, make_half4(.0))))
  {
    PLS_STORE4F_UAV(@dstColorUav, blend_src_over(color, dstColorPremul));
  }
  #endif

  #ifdef @RENDER_TO_UAV
  EMIT_PLS
  #else
  EMIT_FRAG_DATA(color);
  #endif
}

#endif // FRAGMENT
