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

// Tessellates curves into a texture with a vertex and fragment shader.

#ifdef @VERTEX
ATTR_BLOCK_BEGIN(Attrs)
// RHI Version > 5.8 fails to parse this when it's multi line
// End in '_' because D3D interprets the '1' as a semantic index.
ATTR(0, float4, @a_p0p1_);
ATTR(1, float4, @a_p2p3_);
ATTR(2, float4, @a_joinTan_and_ys); // [joinTangent, y, reflectionY]
  #ifdef SPLIT_UINT4_ATTRIBUTES
ATTR(3, uint, @a_x0x1);
ATTR(4, uint, @a_reflectionX0X1);
ATTR(5, uint, @a_segmentCounts);
ATTR(6, uint, @a_contourIDWithFlags);
  #else
// [x0x1, reflectionX0X1, segmentCounts, contourIDWithFlags]
// RHI Version > 5.8 fails to parse this when it's multi line
ATTR(3, uint4, @a_args);
  #endif
ATTR_BLOCK_END
#endif

#if defined(@VERTEX) || defined(@FRAGMENT)
VARYING_BLOCK_BEGIN
NO_PERSPECTIVE VARYING(0, float4, v_p0p1);
NO_PERSPECTIVE VARYING(1, float4, v_p2p3);
// [vertexIdx, totalVertexCount, joinSegmentCount,
//  parametricSegmentCount, radsPerPolarSegment]
NO_PERSPECTIVE VARYING(2, float4, v_args);
// [joinTangent, radsPerJoinSegment,
//  dsStrokeOutsetScale (if depthStencil, else -1)]
// Fills with a bisector spoke repurpose v_joinArgs.xy for the bisector dir.
// Shrinkbleed fills repurpose v_dsViewMatrix for inset corners at p0 & p3.
NO_PERSPECTIVE VARYING(3, float4, v_joinArgs);
NO_PERSPECTIVE VARYING(4, float4, v_dsViewMatrix); // (depthStencil only)
// [contourIDWithFlags, dsInsets]
// dsInsets packs the "shrinkbleed" for depthStencil.
//   [31:8] dsInset (fp32 with the low mantissa bits truncated).
//          Fills: inkbleedInset (pixels)
//          Strokes: inkbleedInset / strokeRadius
//   [7:0]  Original inkbleedComplement for stroke fade math.
FLAT VARYING(5, uint2, v_contourIDWithFlagsAndDSInsets);
VARYING_BLOCK_END
#endif

#ifdef @VERTEX
VERTEX_MAIN(@tessellateVertexMain, Attrs, attrs, _vertexID, _instanceID)
{
  // Each instance repeats twice. Once for normal patch(es) and once for
  // reflection(s).
  ATTR_UNPACK(_instanceID, attrs, @a_p0p1_, float4);
  ATTR_UNPACK(_instanceID, attrs, @a_p2p3_, float4);
  ATTR_UNPACK(_instanceID, attrs, @a_joinTan_and_ys, float4);
  #ifdef SPLIT_UINT4_ATTRIBUTES
  ATTR_UNPACK(_instanceID, attrs, @a_x0x1, uint);
  ATTR_UNPACK(_instanceID, attrs, @a_reflectionX0X1, uint);
  ATTR_UNPACK(_instanceID, attrs, @a_segmentCounts, uint);
  ATTR_UNPACK(_instanceID, attrs, @a_contourIDWithFlags, uint);

  uint4 @a_args = uint4(
      @a_x0x1,
      @a_reflectionX0X1,
      @a_segmentCounts,
      @a_contourIDWithFlags);
  #else
  ATTR_UNPACK(_instanceID, attrs, @a_args, uint4);
  #endif

  VARYING_INIT(v_p0p1, float4);
  VARYING_INIT(v_p2p3, float4);
  VARYING_INIT(v_args, float4);
  VARYING_INIT(v_joinArgs, float4);
  VARYING_INIT(v_dsViewMatrix, float4);
  VARYING_INIT(v_contourIDWithFlagsAndDSInsets, uint2);

  float2 p0 = @a_p0p1_.xy;
  float2 p1 = @a_p0p1_.zw;
  float2 p2 = @a_p2p3_.xy;
  float2 p3 = @a_p2p3_.zw;
  // Each instance has two spans, potentially for both a forward copy and and
  // reflection. (If the second span isn't needed, the client will have placed
  // it offscreen.)
  bool isFirstSpan = _vertexID < 4;
  float y = isFirstSpan ? @a_joinTan_and_ys.z : @a_joinTan_and_ys.w;
  int x0x1 = int(isFirstSpan ? @a_args.x : @a_args.y);
  #ifdef GLSL
  int x1up = x0x1 << 16;
  if (@a_args.z == 0xffffffffu)
  {
    // Pixel 8 with ARM Mali-G715 throws away "x0x1 << 16 >> 16". We need
    // this in order to sign-extend the bottom 16 bits of x0x1. Create a
    // branch that we know won't be taken, in order to convince the compiler
    // not to throw this operation away. NOTE: we could use
    // bitfieldExtract(), but it isn't available on ES 3.0.
    --x1up;
  }
  float x0 = float(x1up >> 16);
  #else
  float x0 = float(x0x1 << 16 >> 16);
  #endif
  float x1 = float(x0x1 >> 16);
  float2 coord = float2(
      (_vertexID & 1) == 0 ? x0 : x1,
      (_vertexID & 2) == 0 ? y + 1. : y);
  if ((x1 - x0) * uniforms.tessInverseViewportY < .0)
  {
    // Make sure we always emit clockwise triangles. Swap the top and bottom
    // vertices.
    coord.y = 2. * y + 1. - coord.y;
  }

  float2 joinTangent = @a_joinTan_and_ys.xy;
  uint totalVertexCount;
  uint parametricSegmentCount;
  uint joinSegmentCount;
  float radsPerPolarSegment;
  float radsPerJoinSegment;
  float dsStrokeOutsetScale;
  float4 dsViewMatrix;
  uint dsInsets;
  tessSpanSetup(
      p0,
      p1,
      p2,
      p3,
      joinTangent,
      @a_args.z,
      @a_args.w,
      uniforms.tessellationMode,
      x1 < x0, // isBackwards
      totalVertexCount,
      parametricSegmentCount,
      joinSegmentCount,
      radsPerPolarSegment,
      radsPerJoinSegment,
      dsStrokeOutsetScale,
      dsViewMatrix,
      dsInsets VERTEX_CONTEXT_UNPACK);
  uint contourIDWithFlags = @a_args.w;

  v_p0p1 = float4(p0, p1);
  v_p2p3 = float4(p2, p3);
  v_args = float4(
      float(totalVertexCount) - abs(x1 - coord.x), // vertexIdx
      float(totalVertexCount),                     // totalVertexCount
      (joinSegmentCount << 10) | parametricSegmentCount,
      radsPerPolarSegment);
  v_joinArgs = float4(joinTangent, radsPerJoinSegment, dsStrokeOutsetScale);
  v_dsViewMatrix = dsViewMatrix;

  if (x1 < x0) // Reflections are drawn right to left.
  {
    contourIDWithFlags |= TESS_FLAG_MIRRORED;
  }

  v_contourIDWithFlagsAndDSInsets = uint2(contourIDWithFlags, dsInsets);

  float4 pos = pixel_coord_to_clip_coord(
      coord,
      2. / TESS_TEXTURE_WIDTH,
      uniforms.tessInverseViewportY);
  #ifdef @POST_INVERT_Y
  pos.y = -pos.y;
  #endif

  VARYING_PACK(v_p0p1);
  VARYING_PACK(v_p2p3);
  VARYING_PACK(v_args);
  VARYING_PACK(v_joinArgs);
  VARYING_PACK(v_dsViewMatrix);
  VARYING_PACK(v_contourIDWithFlagsAndDSInsets);
  EMIT_VERTEX(pos);
}
#endif

#ifdef @FRAGMENT
FRAG_TEXTURE_BLOCK_BEGIN
FRAG_TEXTURE_BLOCK_END

FRAG_DATA_MAIN(uint4, @tessellateFragmentMain)
{
  VARYING_UNPACK(v_p0p1, float4);
  VARYING_UNPACK(v_p2p3, float4);
  VARYING_UNPACK(v_args, float4);
  VARYING_UNPACK(v_joinArgs, float4);
  VARYING_UNPACK(v_dsViewMatrix, float4);
  VARYING_UNPACK(v_contourIDWithFlagsAndDSInsets, uint2);

  float vertexIdx = floor(v_args.x);
  float totalVertexCount = v_args.y;
  uint joinSegmentCount_and_parametricSegmentCount = uint(v_args.z);
  float parametricSegmentCount = float(
      joinSegmentCount_and_parametricSegmentCount & 0x3ffu);
  float joinSegmentCount = float(
      joinSegmentCount_and_parametricSegmentCount >> 10);
  float radsPerPolarSegment = v_args.w;
  float2 joinTangent = v_joinArgs.xy;
  float radsPerJoinSegment = v_joinArgs.z;
  float dsStrokeOutsetScale = v_joinArgs.w;

  uint4 tessData = processTessSpoke(
      v_p0p1.xy,
      v_p0p1.zw,
      v_p2p3.xy,
      v_p2p3.zw,
      joinTangent,
      vertexIdx,
      totalVertexCount,
      parametricSegmentCount,
      joinSegmentCount,
      radsPerPolarSegment,
      radsPerJoinSegment,
      dsStrokeOutsetScale,
      v_dsViewMatrix,
      v_contourIDWithFlagsAndDSInsets.y,
      v_contourIDWithFlagsAndDSInsets.x,
      uniforms.tessellationMode);
  EMIT_FRAG_DATA(tessData);
}
#endif
