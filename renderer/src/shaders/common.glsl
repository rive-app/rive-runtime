/*
 * Copyright 2022 Rive
 */

// Common definitions and functions shared by multiple shaders.

#define PI 3.14159265359
#define _2PI 6.28318530718
#define PI_OVER_2 1.57079632679
#define ONE_OVER_SQRT_2 0.70710678118 // 1/sqrt(2)

#ifndef @RENDER_MODE_DEPTH_STENCIL
  #define AA_RADIUS float(.5)
#else
  #define AA_RADIUS float(.0)
#endif

// Defined as a macro because 'uniforms' isn't always available at global scope.
#define RENDER_TARGET_COORD_TO_CLIP_COORD(COORD)                               \
  pixel_coord_to_clip_coord(                                                   \
      COORD,                                                                   \
      uniforms.renderTargetInverseViewportX,                                   \
      uniforms.renderTargetInverseViewportY)

// Gathers a 4xN matrix of texels, in the same order as the textureGather() API.
// clang-format off
#define TEXTURE_GATHER_MATRIX(NAME, COORD, COMPONENTS)                         \
    TEXEL_FETCH(NAME, int2(COORD) + int2(-1, 0))COMPONENTS,                    \
        TEXEL_FETCH(NAME, int2(COORD) + int2(0, 0))COMPONENTS,                 \
        TEXEL_FETCH(NAME, int2(COORD) + int2(0, -1))COMPONENTS,                \
        TEXEL_FETCH(NAME, int2(COORD) + int2(-1, -1))COMPONENTS
// clang-format on

// This is a macro because we can't (at least for now) forward texture refs to a
// function in a way that works in all the languages we support.
// This is a macro because we can't (at least for now) forward texture refs to a
// function in a way that works in all the languages we support.
#define FEATHER(X)                                                             \
  TEXTURE_SAMPLE_LOD_1D_ARRAY(                                                 \
      @gaussianIntegralTexture,                                                \
      gaussianIntegralSampler,                                                 \
      X,                                                                       \
      FEATHER_FUNCTION_ARRAY_INDEX,                                            \
      float(FEATHER_FUNCTION_ARRAY_INDEX),                                     \
      .0)                                                                      \
      .r
#define INVERSE_FEATHER(X)                                                     \
  TEXTURE_SAMPLE_LOD_1D_ARRAY(                                                 \
      @gaussianIntegralTexture,                                                \
      gaussianIntegralSampler,                                                 \
      X,                                                                       \
      FEATHER_INVERSE_FUNCTION_ARRAY_INDEX,                                    \
      float(FEATHER_INVERSE_FUNCTION_ARRAY_INDEX),                             \
      .0)                                                                      \
      .r

#ifdef GLSL
// GLSL has different semantics around precision. Normalize type conversions
// across languages with "cast_*_to_*()" methods.
INLINE half cast_float_to_half(float x) { return x; }
INLINE half cast_uint_to_half(uint x) { return float(x); }
INLINE half cast_ushort_to_half(ushort x) { return float(x); }
INLINE half cast_int_to_half(int x) { return float(x); }
INLINE half4 cast_float4_to_half4(float4 xyzw) { return xyzw; }
INLINE half2 cast_float2_to_half2(float2 xy) { return xy; }
INLINE half4 cast_uint4_to_half4(uint4 xyzw) { return vec4(xyzw); }
INLINE ushort cast_half_to_ushort(half x) { return uint(x); }
INLINE ushort cast_uint_to_ushort(uint x) { return x; }
#else
INLINE half cast_float_to_half(float x) { return (half)x; }
INLINE half cast_uint_to_half(uint x) { return (half)x; }
INLINE half cast_ushort_to_half(ushort x) { return (half)x; }
INLINE half cast_int_to_half(int x) { return (half)x; }
INLINE half4 cast_float4_to_half4(float4 xyzw) { return (half4)xyzw; }
INLINE half2 cast_float2_to_half2(float2 xy) { return (half2)xy; }
INLINE half4 cast_uint4_to_half4(uint4 xyzw) { return (half4)xyzw; }
INLINE ushort cast_half_to_ushort(half x) { return (ushort)x; }
INLINE ushort cast_uint_to_ushort(uint x) { return (ushort)x; }
#endif

INLINE half make_half(half x) { return x; }

INLINE half2 make_half2(half2 xy) { return xy; }

INLINE half2 make_half2(half x, half y)
{
  half2 ret;
  ret.x = x, ret.y = y;
  return ret;
}

INLINE half2 make_half2(half x)
{
  half2 ret;
  ret.x = x, ret.y = x;
  return ret;
}

INLINE float2 make_float2(float x) { return float2(x, x); }

INLINE half3 make_half3(half x, half y, half z)
{
  half3 ret;
  ret.x = x, ret.y = y, ret.z = z;
  return ret;
}

INLINE half3 make_half3(half x)
{
  half3 ret;
  ret.x = x, ret.y = x, ret.z = x;
  return ret;
}

INLINE half4 make_half4(half x, half y, half z, half w)
{
  half4 ret;
  ret.x = x, ret.y = y, ret.z = z, ret.w = w;
  return ret;
}

INLINE half4 make_half4(half3 xyz, half w)
{
  half4 ret;
  ret.xyz = xyz;
  ret.w = w;
  return ret;
}

INLINE half4 make_half4(half x)
{
  half4 ret;
  ret.x = x, ret.y = x, ret.z = x, ret.w = x;
  return ret;
}

INLINE half4 make_half4(half4 x) { return x; }

INLINE bool2 make_bool2(bool b) { return bool2(b, b); }

INLINE half3x3 make_half3x3(half3 a, half3 b, half3 c)
{
  half3x3 ret;
  ret[0] = a;
  ret[1] = b;
  ret[2] = c;
  return ret;
}

INLINE half2x3 make_half2x3(half3 a, half3 b)
{
  half2x3 ret;
  ret[0] = a;
  ret[1] = b;
  return ret;
}

INLINE half4x4 make_half4x4(half4 a, half4 b, half4 c, half4 d)
{
  half4x4 ret;
  ret[0] = a;
  ret[1] = b;
  ret[2] = c;
  ret[3] = d;
  return ret;
}

INLINE float2x2 make_float2x2(float4 x) { return float2x2(x.xy, x.zw); }

INLINE uint make_uint(ushort x) { return x; }

INLINE float2 unchecked_mix(float2 a, float2 b, float t)
{
  return (b - a) * t + a;
}

INLINE half id_bits_to_f16(uint idBits, uint pathIDGranularity)
{
  return idBits == 0u
             ? .0
             : unpackHalf2x16((idBits + MAX_DENORM_F16) * pathIDGranularity).r;
}

INLINE float atan2(float2 v)
{
  v = normalize(v);
  float theta = acos(clamp(v.x, -1., 1.));
  return v.y >= .0 ? theta : -theta;
}

INLINE half4 premultiply(half4 color)
{
  return make_half4(color.rgb * color.a, color.a);
}

INLINE half3 unmultiply_rgb(half4 premul)
{
  // We *could* return preciesly 1 when premul.rgb == premul.a, but we can
  // also be approximate here. The blend modes that depend on this exact level
  // of precision (colordodge and colorburn) account for it with dstPremul.
  return premul.rgb * (premul.a != .0 ? 1. / premul.a : .0);
}

INLINE half min_component(half2 min2) { return min(min2.x, min2.y); }

INLINE half min_component(half3 min3)
{
  return min(min_component(min3.xy), min3.z);
}

INLINE half min_component(half4 min4)
{
  half2 min2 = min(min4.xy, min4.zw);
  half min1 = min(min2.x, min2.y);
  return min1;
}

INLINE half max_component(half2 max2) { return max(max2.x, max2.y); }

INLINE half max_component(half3 max3)
{
  return max(max_component(max3.xy), max3.z);
}

INLINE half max_component(half4 max4)
{
  half2 max2 = max(max4.xy, max4.zw);
  half max1 = max(max2.x, max2.y);
  return max1;
}

INLINE float manhattan_width(float2 x) { return abs(x.x) + abs(x.y); }

// Equivalent to "bool(flags & flag0) != bool(flags & flag1)".
INLINE bool isExactlyOneFlagSet(uint flags, uint flag0, uint flag1)
{
  uint bothFlags = flag0 | flag1;
  return (flags & bothFlags) - 1u < bothFlags - 1u;
}

// ARM Mali has experienced multiple errors for us when calling clamp(), in both
// GL and Vulkan.
INLINE half safe_clamp_for_mali(half x, half lo, half hi)
{
#if defined(@GL_RENDERER_MALI) || defined(@VULKAN_VENDOR_ARM)
  #ifdef @VULKAN_VENDOR_ARM
  if (@VULKAN_VENDOR_ARM)
  #endif
  {
    if (x < hi)
      if (x > lo)
        return x;
      else
        return lo;
    else
      return hi;
  }
#endif // @GL_RENDERER_MALI || @VULKAN_VENDOR_ARM
  return clamp(x, lo, hi);
}

INLINE half interleaved_gradient_noise(float2 fragCoord, half scale, half bias)
{
  half v1 = fract(0.06711056 * fragCoord.x + 0.00583715 * fragCoord.y);
  half v2 = fract(52.9829189 * v1);
  return (v2 * scale) + bias;
}

#if 0
// Bayer 4x4 and Bayer 2x2 variants included for reference,
// but not currently used.
INLINE half bayer4x4f(float2 fragCoord, float scale, float bias)
{
    int x = int(fragCoord.x);
    int y = int(fragCoord.y);

    int xxory = (x ^ y);
    int b = (y >> 1) & 1;
    b |= (xxory & 2);
    b |= (y & 1) << 2;
    b |= (xxory & 1) << 3;
    float fb = float(b);
    half hb = cast_float_to_half(fb) / 16.0;
    return (hb * scale) + bias;
}

INLINE half bayer2x2f(float2 fragCoord, float scale, float bias)
{
    fragCoord.y *= 0.5;
    fragCoord.x = fract(fragCoord.x * 0.5 + fragCoord.y);
    fragCoord.y = fract(fragCoord.y);
    float n = (fragCoord.y * 0.5 + fragCoord.x);
    return (n * scale) + bias;
}
#endif

#ifdef @ENABLE_DITHER
INLINE half get_dither(float2 fragCoord, half scale, half bias)
{
  return @ENABLE_DITHER ? interleaved_gradient_noise(fragCoord, scale, bias)
                        : .0;
}

INLINE half3 add_dither_if_alpha_nonzero(
    half3 color,
    half alpha,
    float2 fragCoord,
    half scale,
    half bias)
{
  // Skip dither at alpha == 0, where src-over is an identity on an already
  // quantized destination -- there is no rounding to randomize, and the noise
  // would land in the framebuffer undiluted. It only varies with fragCoord,
  // so that error accumulates with overdraw rather than averaging out.
  return (@ENABLE_DITHER && alpha != .0)
             ? (interleaved_gradient_noise(fragCoord, scale, bias) + color)
             : color;
}

INLINE half3
add_dither_if_alpha_nonzero(half3 color, half alpha, half precomputedDither)
{
  // Skip dither at alpha == 0, where src-over is an identity on an already
  // quantized destination -- there is no rounding to randomize, and the noise
  // would land in the framebuffer undiluted. It only varies with fragCoord,
  // so that error accumulates with overdraw rather than averaging out.
  return (@ENABLE_DITHER && alpha != .0) ? (precomputedDither + color) : color;
}
#else

INLINE half get_dither(float2 fragCoord, float scale, float bias) { return 0.; }

INLINE half3 add_dither_if_alpha_nonzero(
    half3 color,
    half alpha,
    float2 fragCoord,
    half scale,
    half bias)
{
  return color;
}

INLINE half3
add_dither_if_alpha_nonzero(half3 color, half alpha, half precomputedDither)
{
  return color;
}
#endif

#ifdef @VERTEX

INLINE float4 pixel_coord_to_clip_coord(
    float2 pixelCoord,
    float inverseViewportX,
    float inverseViewportY)
{
  return float4(
      pixelCoord.x * inverseViewportX - 1.,
      pixelCoord.y * inverseViewportY - sign(inverseViewportY),
      0.,
      1.);
}

  #ifndef @RENDER_MODE_DEPTH_STENCIL
// Calculates the Manhattan distance in pixels from the given pixelPosition, to
// the point at each edge of the clipRect where coverage = 0.
//
// clipRectInverseMatrix transforms from pixel coordinates to a space where the
// clipRect is the normalized rectangle: [-1, -1, 1, 1].
INLINE float4 find_clip_rect_coverage_distances(
    float2x2 clipRectInverseMatrix,
    float2 clipRectInverseTranslate,
    float2 pixelPosition)
{
  float2 clipRectAAWidth = abs(clipRectInverseMatrix[0]) +
                           abs(clipRectInverseMatrix[1]);
  if (clipRectAAWidth.x != .0 && clipRectAAWidth.y != .0)
  {
    float2 r = 1. / clipRectAAWidth;
    float2 clipRectCoord = MUL(clipRectInverseMatrix, pixelPosition) +
                           clipRectInverseTranslate;
    // When the center of a pixel falls exactly on an edge, coverage should
    // be .5.
    const float coverageWhenDistanceIsZero = .5;
    return float4(clipRectCoord, -clipRectCoord) * r.xyxy + r.xyxy +
           coverageWhenDistanceIsZero;
  }
  else
  {
    // The caller gave us a singular clipRectInverseMatrix. This is a
    // special case where we are expected to use tx and ty as uniform
    // coverage.
    return clipRectInverseTranslate.xyxy;
  }
}

  #else // !@RENDER_MODE_DEPTH_STENCIL => @RENDER_MODE_DEPTH_STENCIL

// Packs a path's zIndex and coverage into a single depth value. Coverage sits
// below the zIndex, so the depth test resolves zIndex first and max coverage
// second, for free.
//
// 'zIndex15' is no more than 15 bits.
//
// 'coverage' is [0, 1].
//
// 'passIdx' of 'passCount' describes which pass of multiple is being drawn.
// Each pass lands strictly above the pass before it at the same coverage, and
// after pass 0, only the single fragment with maximum coverage survives at each
// pixel (modulo rare fp32 slop, see the DEPTH_BUFFER_IS_FLOAT32 block below).
//
// 'floatDepthFullCoverage' is uniforms.floatDepthFullCoverage.
INLINE float packNormalizedDepth(
    uint zIndex15,
    float coverage,
    uint passIdx,
    uint passCount,
    uint floatDepthFullCoverage)
{
    #ifdef @DEPTH_BUFFER_IS_FLOAT32
  if (@DEPTH_BUFFER_IS_FLOAT32)
  {
    // 32-bit float depth buffer.
    //
    // Build the float's bit pattern directly, with zIndex straddling the
    // exponent and mantissa, and coverage in the lower mantissa. (All coverages
    // for a given zIndex in the same binade.) Using the exponent for zIndex
    // frees up more mantissa bits for coverage precision. And packing by bit
    // pattern gives every zIndex the same number of distinct depths for its
    // coverage, no matter how large zIndex is.
    //
    // The GPU won't let us output depth values larger than 1 without getting
    // clipped, so anchor the top of our range at 1.0f == 0x3f800000. (We never
    // use float depth with GL, so the depth range is always 0..1.)
    //
    // zIndex is 15 bits and gets shifted another 14, so let zIndex == 0 begin
    // at (0x3f800000 - 2^29 == 0x1f800000). This scheme:
    //   - is safely above the denormal range (including for plane equations the
    //     rasterizer might build to interpolate depth, which could also go
    //     denorm and flush to zero)
    //   - makes each zIndex's block begin on a multiple of 2^14 bit patterns
    //   - places the max possible zIndex with full coverage at 1 ULP below 1.0f
    //
    // NOTE: zIndex arrives already shifted by the flush's zIndex shift, and
    // floatDepthFullCoverage accounts for this, so a sparser flush gets more
    // mantissa bits for coverage and fewer double hits (see below).
    uint coverageRange = floatDepthFullCoverage -
                         (passCount - 1u) * DEPTH_FLOAT32_PASS_ULPS;
    uint depthBits = DEPTH_FLOAT32_MIN_BITS +
                     (zIndex15 << DEPTH_FLOAT32_Z_INDEX_SHIFT) +
                     uint(coverage * float(coverageRange));
    // Position each pass so its depth falls barely above the pass before.
    //
    // Unfortunately, since the specs don't give specific precision requirements
    // or rounding conventions for barycentric interpolation, we can't position
    // each pass a single ULP above the last. On Intel Arc A370M, we observed
    // fragments where the depth interpolated exactly halfway between two
    // float32 values, and round-to-even landed both passes on the same value,
    // causing the color pass to miss.
    //
    // So instead we bump each pass by 2 ULPs. Double hits are possible but rare
    // (can only happen when a coverage interpolates exactly 1 ULP below the
    // winner's AND is drawn before it), and are even more rarely noticeable.
    // Notwithstanding, they do become slightly more common as the number of
    // paths in the scene increases (floatDepthFullCoverage affords fewer
    // mantissa bits for coverage).
    depthBits += passIdx * DEPTH_FLOAT32_PASS_ULPS;
    return uintBitsToFloat(depthBits);
  }
  else
    #endif
  {
    // 24-bit unorm depth buffer.
    //
    // Pack the depth buffer as a 23-bit integer:
    //
    //   bits [22:8] : path zIndex (larger == on top, depth-tested with GREATER)
    //   bits [7:0]  : coverage
    //
    // Shaders output a normalized float32 depth, but we have to control the
    // precise 24-bit integer that lands in our D24_UNORM buffer.
    //
    // The hardware retires "round(z * 0xffffff)", but we can't just output
    // "z = depth / float(0xffffff)" because implementations are allowed to
    // divide via reciprocal, which could yield LSB errors on the 24-bit value
    // retired.
    //
    // Scaling by a power of two is the only way there, with a +.5 to keep the
    // error in check.
    //
    // When we output (depth + .5) * 2^-24, what the hardware rounds is:
    //
    //     (depth + .5) * 2^-24 * 0xffffff
    //   = (depth + .5) * 2^-24 * (2^24 - 1)
    //   = (depth + .5) * (1 - 2^-24)
    //   = depth + .5 - (depth + .5) * 2^-24
    //
    // And the error is ".5 - (depth + .5) * 2^-24", which crosses beyond -.5
    // exactly between 2^24-1 and 2^24.
    //
    // So, all 24-bit values, including 0, should mathematically fall within
    // error bounds and round to the correct value. BUT, representability gets
    // us first. "depth + .5" needs a significand bit below the integer, so it
    // isn't exact in float32 after 2^23, and that is what caps the payload at
    // 23 bits. (15 zIndex + 8 coverage).
    //
    // TODO: [.75, 1) would be a stronger place to land. A float32 ULP there is
    // one whole 24-bit step, so an interpolated depth can't land between steps
    // at all, and every value rounds from at least 1/4 step away from a
    // boundary. But it only holds 2^22 values, so it costs another bit of
    // payload.
    //
    // We only have 8 bits for depth-coverage. So as passCount goes up, we
    // quantize coverage to a smaller range. (This only affects the resolution
    // we resolve depth at. Whichever fragment wins still writes its exact
    // coverage to the renderTarget.)
    uint maxCoverage = 0xffu - (passCount - 1u);
    // Position each pass so its depth falls precisely 1 24-bit ULP above the
    // pass before.
    uint coverage8 = uint(coverage * float(maxCoverage)) + passIdx;
    float depth = float((zIndex15 << DEPTH_COVERAGE_BIT_COUNT) | coverage8);
    #if defined(GLSL) && !defined(@TARGET_SPIRV)
    // GL expects depth values normalized to -1..+1:
    //
    //   (depth + .5) * 2^-23 - 1
    //
    return depth * uintBitsToFloat(0x34000000u) + uintBitsToFloat(0xbf7fffffu);
    #else
    // Everybody else expects depth values normalized to 0..1:
    //
    //   (depth + .5) * 2^-24
    //
    return depth * uintBitsToFloat(0x33800000u) + uintBitsToFloat(0x33000000u);
    #endif
  }
}

    #ifdef @ENABLE_CLIP_RECT
INLINE void set_clip_rect_plane_distances(
    float2x2 clipRectInverseMatrix,
    float2 clipRectInverseTranslate,
    float2 pixelPosition CLIP_CONTEXT_FORWARD)
{
      // MSAA uses gl_ClipDistance when ENABLE_CLIP_RECT is set, but since SPIRV
      // uses specialization constants (as opposed to compile-time flags), it
      // means that the usage of them is in the compiled shader even if that
      // codepath is not going to be taken, which ends up as a validation
      // failure on systems that do not support that extension. In those cases,
      // we compile separate SPIRV binaries with gl_ClipDistance explicitly
      // disabled.
      #ifndef @DISABLE_CLIP_DISTANCE_FOR_UBERSHADERS
  if (any(notEqual(float4(clipRectInverseMatrix), float4(.0, .0, .0, .0))))
  {
    float2 clipRectCoord = MUL(clipRectInverseMatrix, pixelPosition) +
                           clipRectInverseTranslate.xy;
    gl_ClipDistance[0] = clipRectCoord.x + 1.;
    gl_ClipDistance[1] = clipRectCoord.y + 1.;
    gl_ClipDistance[2] = 1. - clipRectCoord.x;
    gl_ClipDistance[3] = 1. - clipRectCoord.y;
  }
  else
  {
    // "clipRectInverseMatrix == 0" is a special case:
    //     "clipRectInverseTranslate.x == 1" => all in.
    //     "clipRectInverseTranslate.x == 0" => all out.
    gl_ClipDistance[0] = gl_ClipDistance[1] = gl_ClipDistance
        [2] = gl_ClipDistance[3] = clipRectInverseTranslate.x - .5;
  }
      #endif // !@DISABLE_CLIP_DISTANCE_FOR_UBERSHADERS
}
    #endif   // ENABLE_CLIP_RECT

  #endif // @RENDER_MODE_DEPTH_STENCIL
#endif   // VERTEX

// The Qualcomm compiler can't handle line breaks in #ifs.
// clang-format off
#if defined(@FRAGMENT) && defined(@RENDER_MODE_DEPTH_STENCIL) && !defined(@FIXED_FUNCTION_COLOR_OUTPUT)
// clang-format on
INLINE half4 dst_color_fetch(half4x4 dstSamples, int sampleMask)
{
  if (sampleMask == int(0xf))
  {
    // Average together all samples for this fragment.
    return (dstSamples[0] + dstSamples[1] + dstSamples[2] + dstSamples[3]) *
           .25;
  }
  else
  {
    // Average together only the samples that are inside the sample mask.
    // Metal needs the explicit vector casts.
    half4 mask = cast_float4_to_half4(
        float4(notEqual(sampleMask & int4(1, 2, 4, 8), int4(0, 0, 0, 0))));
    half4 ret = MUL(dstSamples, mask);
    // Since the sample mask can only have 4 bits, counting them is faster
    // this way on Galaxy S24 than calling bitCount().
    int numSamples = (sampleMask & 5) + ((sampleMask >> 1) & 5);
    numSamples = (numSamples & 3) + (numSamples >> 2);
    ret *= make_half(1. / float(numSamples));
    return ret;
  }
}
#endif // @FRAGMENT && @RENDER_MODE_DEPTH_STENCIL &&
       // !@FIXED_FUNCTION_COLOR_OUTPUT

#ifdef @FRAGMENT
INLINE half4 blend_src_over(half4 srcPremul, half4 dstPremul)
{
  return srcPremul + dstPremul * (1. - srcPremul.a);
}
#endif // @FRAGMENT
