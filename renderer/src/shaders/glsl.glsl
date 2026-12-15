/*
 * Copyright 2023 Rive
 */

// This header provides GLSL-specific #defines and declarations that enable our
// shaders to be compiled on MSL and GLSL both.

#define GLSL

#ifndef @GLSL_VERSION
  // In "#version 320 es", Qualcomm incorrectly substitutes __VERSION__ to 300.
  // @GLSL_VERSION is a workaround for this.
  #define @GLSL_VERSION __VERSION__
#endif

// Where the draw shaders read tessellated vertices from. Backends that compile
// GLSL at runtime (GL, Wagyu) define this before the shader source, so only the
// offline SPIR-V targets define it here.
#if defined(@TARGET_SPIRV) && !defined(@TESS_VERTEX_SOURCE)
  #ifdef @TARGET_WGSL
    // WebGPU tessellates with the raster pipeline.
    #define @TESS_VERTEX_SOURCE TESS_VERTEX_SOURCE_TEXTURE
  #else
    // Vulkan always tessellates with compute.
    #define @TESS_VERTEX_SOURCE TESS_VERTEX_SOURCE_BUFFER
  #endif
#endif

#define float2 vec2
#define float3 vec3
#define packed_float3 vec3
#define float4 vec4

#define half mediump float
#define half2 mediump vec2
#define half3 mediump vec3
#define half4 mediump vec4
#define half3x3 mediump mat3x3
#define half2x3 mediump mat2x3
#define half4x4 mediump mat4x4

#define int2 ivec2
#define int3 ivec3
#define int4 ivec4

#define short mediump int
#define short2 mediump ivec2
#define short3 mediump ivec3
#define short4 mediump ivec4

#define uint2 uvec2
#define uint3 uvec3
#define uint4 uvec4

#define ushort mediump uint
#define ushort2 mediump uvec2
#define ushort3 mediump uvec3
#define ushort4 mediump uvec4

#define bool2 bvec2
#define bool3 bvec3
#define bool4 bvec4

#define float2x2 mat2

#define INLINE
#define OUT(ARG_TYPE) out ARG_TYPE
#define INOUT(ARG_TYPE) inout ARG_TYPE

#ifdef GL_ANGLE_base_vertex_base_instance_shader_builtin
  #extension GL_ANGLE_base_vertex_base_instance_shader_builtin : require
#endif

#ifdef @ENABLE_KHR_BLEND
  #extension GL_KHR_blend_equation_advanced : require
#endif

// Enable the necessary extensions for rendering the feather atlas.
// NOTE: We do this here instead of render_atlas.glsl because extensions have to
// be declared before any code.
#ifdef @ATLAS_RENDER_TARGET_R32UI_FRAMEBUFFER_FETCH
  #extension GL_EXT_shader_framebuffer_fetch : require
#elif defined(@ATLAS_RENDER_TARGET_R8_PLS_EXT)
  #extension GL_EXT_shader_pixel_local_storage : require
#elif defined(@ATLAS_RENDER_TARGET_R32UI_PLS_ANGLE)
  #extension GL_ANGLE_shader_pixel_local_storage : require
#elif defined(@ATLAS_RENDER_TARGET_R32I_ATOMIC_TEXTURE)
  #ifdef GL_ARB_shader_image_load_store
    #extension GL_ARB_shader_image_load_store : require
  #endif
  #ifdef GL_OES_shader_image_atomic
    #extension GL_OES_shader_image_atomic : require
  #endif
#endif

// clang-format off
#if defined(@RENDER_MODE_DEPTH_STENCIL) && defined(@ENABLE_CLIP_RECT) && defined(GL_ES) && !defined(@DISABLE_CLIP_DISTANCE_FOR_UBERSHADERS)
#ifdef GL_EXT_clip_cull_distance
#extension GL_EXT_clip_cull_distance : require
#elif defined(GL_ANGLE_clip_cull_distance)
#extension GL_ANGLE_clip_cull_distance : require
#endif
#endif // RENDER_MODE_DEPTH_STENCIL && ENABLE_CLIP_RECT && GL_ES && !DISABLE_CLIP_DISTANCE_FOR_UBERSHADERS
// clang-format on

#if @GLSL_VERSION >= 310
  #define UNIFORM_BLOCK_BEGIN(IDX, NAME)                                       \
    layout(binding = IDX, std140) uniform NAME                                 \
    {
#else
  #define UNIFORM_BLOCK_BEGIN(IDX, NAME)                                       \
    layout(std140) uniform NAME                                                \
    {
#endif
// clang-format barrier... Otherwise it tries to merge this #define into the
// above macro...
#define UNIFORM_BLOCK_END(NAME)                                                \
  }                                                                            \
  NAME;

#define ATTR_BLOCK_BEGIN(NAME)
#define ATTR(IDX, TYPE, NAME) layout(location = IDX) in TYPE NAME
#define ATTR_BLOCK_END
#define ATTR_LOAD(A, B, C, D)
#define ATTR_UNPACK(ID, attrs, NAME, TYPE)

#ifdef @VERTEX
  #if @GLSL_VERSION >= 310
    #define VARYING(IDX, TYPE, NAME) layout(location = IDX) out TYPE NAME
  #else
    #define VARYING(IDX, TYPE, NAME) out TYPE NAME
  #endif
#else
  #if @GLSL_VERSION >= 310
    #define VARYING(IDX, TYPE, NAME) layout(location = IDX) in TYPE NAME
  #else
    #define VARYING(IDX, TYPE, NAME) in TYPE NAME
  #endif
#endif
#define FLAT flat
#define VARYING_BLOCK_BEGIN
#define VARYING_BLOCK_END

// clang-format off
#ifdef @TARGET_SPIRV
   // Since Vulkan is compiled offline and not all platforms support noperspective, don't use it.
#  define NO_PERSPECTIVE
#else
#  ifdef GL_NV_shader_noperspective_interpolation
#    extension GL_NV_shader_noperspective_interpolation : require
#    define NO_PERSPECTIVE noperspective
#  else
#    define NO_PERSPECTIVE
#  endif
#endif
// clang-format on

#ifdef @VERTEX
  #define VERTEX_TEXTURE_BLOCK_BEGIN
  #define VERTEX_TEXTURE_BLOCK_END
#endif

#ifdef @FRAGMENT
  #define FRAG_TEXTURE_BLOCK_BEGIN
  #define FRAG_TEXTURE_BLOCK_END
#endif

#ifdef @COMPUTE
  #define COMPUTE_TEXTURE_BLOCK_BEGIN
  #define COMPUTE_TEXTURE_BLOCK_END
  #define WORKGROUP_SHARED_BLOCK_BEGIN
  #define WORKGROUP_SHARED_BLOCK_END
#endif

#define DYNAMIC_SAMPLER_BLOCK_BEGIN
#define DYNAMIC_SAMPLER_BLOCK_END

#ifdef @TARGET_SPIRV
  #define TEXTURE_RGBA32UI(SET, IDX, NAME)                                     \
    layout(set = SET, binding = IDX) uniform highp utexture2D NAME
  #define TEXTURE_RGBA32F(SET, IDX, NAME)                                      \
    layout(set = SET, binding = IDX) uniform highp texture2D NAME
  #define TEXTURE_RGBA8(SET, IDX, NAME)                                        \
    layout(set = SET, binding = IDX) uniform mediump texture2D NAME
  #define TEXTURE_R16F(SET, IDX, NAME)                                         \
    layout(binding = IDX) uniform mediump texture2D NAME
  #define TEXTURE_R32I(SET, IDX, NAME)                                         \
    layout(binding = IDX) uniform highp itexture2D NAME
  #define TEXTURE_R32UI(SET, IDX, NAME)                                        \
    layout(binding = IDX) uniform highp utexture2D NAME
  #if defined(@FRAGMENT) && defined(@RENDER_MODE_DEPTH_STENCIL)
  #endif // @FRAGMENT && @RENDER_MODE_DEPTH_STENCIL
#elif @GLSL_VERSION >= 310
  #define TEXTURE_RGBA32UI(SET, IDX, NAME)                                     \
    layout(binding = IDX) uniform highp usampler2D NAME
  #define TEXTURE_RGBA32F(SET, IDX, NAME)                                      \
    layout(binding = IDX) uniform highp sampler2D NAME
  #define TEXTURE_RGBA8(SET, IDX, NAME)                                        \
    layout(binding = IDX) uniform mediump sampler2D NAME
  #define TEXTURE_R16F(SET, IDX, NAME)                                         \
    layout(binding = IDX) uniform mediump sampler2D NAME
  #define TEXTURE_R32I(SET, IDX, NAME)                                         \
    layout(binding = IDX) uniform highp isampler2D NAME
  #define TEXTURE_R32UI(SET, IDX, NAME)                                        \
    layout(binding = IDX) uniform highp usampler2D NAME
#else
  #define TEXTURE_RGBA32UI(SET, IDX, NAME) uniform highp usampler2D NAME
  #define TEXTURE_RGBA32F(SET, IDX, NAME) uniform highp sampler2D NAME
  #define TEXTURE_RGBA8(SET, IDX, NAME) uniform mediump sampler2D NAME
  #define TEXTURE_R16F(SET, IDX, NAME) uniform mediump sampler2D NAME
  #define TEXTURE_R32I(SET, IDX, NAME) uniform highp isampler2D NAME
  #define TEXTURE_R32UI(SET, IDX, NAME) uniform highp usampler2D NAME
#endif

#ifdef @TARGET_SPIRV

  #define SAMPLER_DYNAMIC(SET, IDX, NAME)                                      \
    layout(set = SET, binding = IDX) uniform mediump sampler NAME;

  #ifdef @USE_WEBGPU_SAMPLERS
    #define SAMPLER_LINEAR(TEXTURE_IDX, NAME)                                  \
      layout(set = WEBGPU_SAMPLER_BINDINGS_SET, binding = TEXTURE_IDX)         \
          uniform mediump sampler NAME;
    #define SAMPLER_LINEAR_WRAP SAMPLER_LINEAR
    #define SAMPLER_DYNAMIC_IMAGE(NAME)                                        \
      SAMPLER_DYNAMIC(PER_DRAW_BINDINGS_SET, WEBGPU_IMAGE_SAMPLER_IDX, NAME)
  #else
    #define SAMPLER_LINEAR(TEXTURE_IDX, NAME)                                  \
      layout(set = PER_FLUSH_BINDINGS_SET, binding = TEXTURE_IDX)              \
          uniform mediump sampler NAME;
    #define SAMPLER_LINEAR_WRAP SAMPLER_LINEAR
    #define SAMPLER_DYNAMIC_IMAGE(NAME)                                        \
      SAMPLER_DYNAMIC(PER_DRAW_BINDINGS_SET, IMAGE_TEXTURE_IDX, NAME)
  #endif
  #define TEXTURE_SAMPLE(NAME, SAMPLER_NAME, COORD)                            \
    texture(sampler2D(NAME, SAMPLER_NAME), COORD)
  #define TEXTURE_SAMPLE_LOD(NAME, SAMPLER_NAME, COORD, LOD)                   \
    textureLod(sampler2D(NAME, SAMPLER_NAME), COORD, LOD)
  #define TEXTURE_SAMPLE_LODBIAS(NAME, SAMPLER_NAME, COORD, LODBIAS)           \
    texture(sampler2D(NAME, SAMPLER_NAME), COORD, LODBIAS)
  #define TEXTURE_SAMPLE_GRAD(NAME, SAMPLER_NAME, COORD, DDX, DDY)             \
    textureGrad(sampler2D(NAME, SAMPLER_NAME), COORD, DDX, DDY)
  // Only the multisampled dst read uses gl_SampleMaskIn.
  #if defined(@FRAGMENT) && defined(@RENDER_MODE_DEPTH_STENCIL) &&             \
      defined(@MSAA_DST_COLOR)
    #extension GL_OES_sample_variables : require
  #endif // @FRAGMENT && @RENDER_MODE_DEPTH_STENCIL && @MSAA_DST_COLOR

#else // @TARGET_SPIRV -> !@TARGET_SPIRV

  // SAMPLER_LINEAR is a no-op because in GL, sampling parameters are API-level
  // state tied to the texture.
  #define SAMPLER_LINEAR(TEXTURE_IDX, NAME)
  #define SAMPLER_LINEAR_WRAP(TEXTURE_IDX, NAME)
  #define SAMPLER_DYNAMIC(SET, IDX, NAME)
  #define SAMPLER_DYNAMIC_IMAGE(NAME)
  #define TEXTURE_SAMPLE(NAME, SAMPLER_NAME, COORD) texture(NAME, COORD)
  #define TEXTURE_SAMPLE_LOD(NAME, SAMPLER_NAME, COORD, LOD)                   \
    textureLod(NAME, COORD, LOD)
  #define TEXTURE_SAMPLE_LODBIAS(NAME, SAMPLER_NAME, COORD, LODBIAS)           \
    texture(NAME, COORD, LODBIAS)
  #define TEXTURE_SAMPLE_GRAD(NAME, SAMPLER_NAME, COORD, DDX, DDY)             \
    textureGrad(NAME, COORD, DDX, DDY)
#endif // !@TARGET_SPIRV

#define TEXTURE_SAMPLE_DYNAMIC(TEXTURE, SAMPLER_NAME, COORD)                   \
  TEXTURE_SAMPLE(TEXTURE, SAMPLER_NAME, COORD)
#define TEXTURE_SAMPLE_DYNAMIC_LOD(TEXTURE, SAMPLER_NAME, COORD, LOD)          \
  TEXTURE_SAMPLE_LOD(TEXTURE, SAMPLER_NAME, COORD, LOD)
#define TEXTURE_SAMPLE_DYNAMIC_LODBIAS(TEXTURE, SAMPLER_NAME, COORD, LODBIAS)  \
  TEXTURE_SAMPLE_LODBIAS(TEXTURE, SAMPLER_NAME, COORD, LODBIAS)

// Polyfill the gaussian integral texture as a sampler2D since ES doesn't
// support sampler1DArray. This is why the macro needs "ARRAY_INDEX_NORMALIZED":
// when polyfilled as a 2D texture, the "array index" needs to be a 0..1
// normalized y coordinate instead of the literal array index.
#define TEXTURE_R16F_1D_ARRAY(SET, IDX, NAME) TEXTURE_R16F(SET, IDX, NAME)
// clang-format off
// Clang formatting on this line trips up the Qualcomm compiler.
#define TEXTURE_SAMPLE_LOD_1D_ARRAY(NAME, SAMPLER_NAME, X, ARRAY_INDEX, ARRAY_INDEX_NORMALIZED, LOD)                                       \
    TEXTURE_SAMPLE_LOD(NAME, SAMPLER_NAME, float2(X, ARRAY_INDEX_NORMALIZED), LOD)
// clang-format on

#define TEXTURE_RG32UI(SET, IDX, NAME) TEXTURE_RGBA32UI(SET, IDX, NAME)

#define TEXTURE_CONTEXT_DECL

#define TEXTURE_CONTEXT_FORWARD
#define TEXEL_FETCH(NAME, COORD) texelFetch(NAME, COORD, 0)

#ifdef @TARGET_SPIRV
  #define TEXTURE_GATHER(NAME, SAMPLER_NAME, COORD, TEXTURE_INVERSE_SIZE)      \
    textureGather(                                                             \
        sampler2D(NAME, SAMPLER_NAME),                                         \
        (COORD) * (TEXTURE_INVERSE_SIZE))
#elif @GLSL_VERSION >= 310
  #define TEXTURE_GATHER(NAME, SAMPLER_NAME, COORD, TEXTURE_INVERSE_SIZE)      \
    textureGather(NAME, (COORD) * (TEXTURE_INVERSE_SIZE))
#else
  #define TEXTURE_GATHER(NAME, SAMPLER_NAME, COORD, TEXTURE_INVERSE_SIZE)      \
    TEXTURE_GATHER_MATRIX(NAME, COORD, .r)
#endif

#define VERTEX_STORAGE_BUFFER_BLOCK_BEGIN
#define VERTEX_STORAGE_BUFFER_BLOCK_END

#define FRAG_STORAGE_BUFFER_BLOCK_BEGIN
#define FRAG_STORAGE_BUFFER_BLOCK_END

#define COMPUTE_STORAGE_BUFFER_BLOCK_BEGIN
#define COMPUTE_STORAGE_BUFFER_BLOCK_END

#ifdef @DISABLE_SHADER_STORAGE_BUFFERS

  #define STORAGE_BUFFER_U32x4(SET, IDX, GLSL_STRUCT_NAME, NAME)               \
    TEXTURE_RGBA32UI(SET, IDX, NAME)
  #define STORAGE_BUFFER_U32x2(IDX, GLSL_STRUCT_NAME, NAME)                    \
    TEXTURE_RG32UI(PER_FLUSH_BINDINGS_SET, IDX, NAME)
  #define STORAGE_BUFFER_U32x1(IDX, GLSL_STRUCT_NAME, NAME)                    \
    TEXTURE_R32UI(PER_FLUSH_BINDINGS_SET, IDX, NAME)
  #define STORAGE_BUFFER_F32x4(IDX, GLSL_STRUCT_NAME, NAME)                    \
    TEXTURE_RGBA32F(PER_FLUSH_BINDINGS_SET, IDX, NAME)
  #define STORAGE_BUFFER_LOAD4(NAME, I)                                        \
    TEXEL_FETCH(                                                               \
        NAME,                                                                  \
        int2((I) & STORAGE_TEXTURE_MASK_X, (I) >> STORAGE_TEXTURE_SHIFT_Y))
  #define STORAGE_BUFFER_LOAD2(NAME, I)                                        \
    TEXEL_FETCH(                                                               \
        NAME,                                                                  \
        int2((I) & STORAGE_TEXTURE_MASK_X, (I) >> STORAGE_TEXTURE_SHIFT_Y))    \
        .xy
  #define STORAGE_BUFFER_LOAD1(NAME, I)                                        \
    TEXEL_FETCH(                                                               \
        NAME,                                                                  \
        int2((I) & STORAGE_TEXTURE_MASK_X, (I) >> STORAGE_TEXTURE_SHIFT_Y))    \
        .x

#else

  #ifdef GL_ARB_shader_storage_buffer_object
    #extension GL_ARB_shader_storage_buffer_object : require
  #endif
  #ifdef @TARGET_SPIRV
    #define STORAGE_BUFFER_U32x4(SET, IDX, GLSL_STRUCT_NAME, NAME)             \
      layout(std430, set = SET, binding = IDX)                                 \
          readonly buffer GLSL_STRUCT_NAME                                     \
      {                                                                        \
        uint4 _values[];                                                       \
      }                                                                        \
      NAME
  #else
    #define STORAGE_BUFFER_U32x4(SET, IDX, GLSL_STRUCT_NAME, NAME)             \
      layout(std430, binding = IDX) readonly buffer GLSL_STRUCT_NAME           \
      {                                                                        \
        uint4 _values[];                                                       \
      }                                                                        \
      NAME
  #endif
  #define STORAGE_BUFFER_U32x2(IDX, GLSL_STRUCT_NAME, NAME)                    \
    layout(std430, binding = IDX) readonly buffer GLSL_STRUCT_NAME             \
    {                                                                          \
      uint2 _values[];                                                         \
    }                                                                          \
    NAME
  #define STORAGE_BUFFER_U32x1(IDX, GLSL_STRUCT_NAME, NAME)                    \
    layout(std430, binding = IDX) readonly buffer GLSL_STRUCT_NAME             \
    {                                                                          \
      uint _values[];                                                          \
    }                                                                          \
    NAME
  #define STORAGE_BUFFER_F32x4(IDX, GLSL_STRUCT_NAME, NAME)                    \
    layout(std430, binding = IDX) readonly buffer GLSL_STRUCT_NAME             \
    {                                                                          \
      float4 _values[];                                                        \
    }                                                                          \
    NAME
  #define STORAGE_BUFFER_U32_ATOMIC(IDX, GLSL_STRUCT_NAME, NAME)               \
    layout(std430, binding = IDX) buffer GLSL_STRUCT_NAME { uint _values[]; }  \
    NAME
  #define STORAGE_BUFFER_LOAD4(NAME, I) NAME._values[I]
  #define STORAGE_BUFFER_LOAD2(NAME, I) NAME._values[I]
  #define STORAGE_BUFFER_LOAD1(NAME, I) NAME._values[I]
  #define STORAGE_BUFFER_ATOMIC_MAX(NAME, I, X) atomicMax(NAME._values[I], X)
  #define STORAGE_BUFFER_ATOMIC_ADD(NAME, I, X) atomicAdd(NAME._values[I], X)
  #define STORAGE_BUFFER_ATOMIC_OR(NAME, I, X) atomicOr(NAME._values[I], X)

#endif // DISABLE_SHADER_STORAGE_BUFFERS

// Writable storage buffers don't have a texture polyfill, so they aren't
// defined with DISABLE_SHADER_STORAGE_BUFFERS.
#ifndef @DISABLE_SHADER_STORAGE_BUFFERS
  #ifdef @TARGET_SPIRV
    #define STORAGE_BUFFER_U32x4_WRITEONLY(SET, IDX, GLSL_STRUCT_NAME, NAME)   \
      layout(std430, set = SET, binding = IDX)                                 \
          writeonly buffer GLSL_STRUCT_NAME                                    \
      {                                                                        \
        uint4 _values[];                                                       \
      }                                                                        \
      NAME
  #else
    #define STORAGE_BUFFER_U32x4_WRITEONLY(SET, IDX, GLSL_STRUCT_NAME, NAME)   \
      layout(std430, binding = IDX) writeonly buffer GLSL_STRUCT_NAME          \
      {                                                                        \
        uint4 _values[];                                                       \
      }                                                                        \
      NAME
  #endif
  #define STORAGE_BUFFER_STORE4(NAME, I, VALUE) NAME._values[I] = (VALUE)
#endif

#ifdef @PLS_IMPL_STORAGE_BUFFER

  #define PLS_MAIN(NAME)                                                       \
    void main()                                                                \
    {                                                                          \
      int2 _plsCoord = ivec2(floor(_fragCoord));                               \
      int _plsIdx = int(swizzle_image_buffer_idx(                              \
          uvec2(_plsCoord),                                                    \
          (uniforms.renderTargetWidth + (BUFFER_IMAGE_TILE_SIZE - 1u)) &       \
              ~(BUFFER_IMAGE_TILE_SIZE - 1u)));

  #define EMIT_PLS }

  #define PLS_CONTEXT_DECL , int _plsIdx
  #define PLS_CONTEXT_UNPACK , _plsIdx

  #ifdef @TARGET_WGSL
    // WGSL has no `coherent` qualifier - naga would propagate it as an invalid
    // `@coherent` attribute that Tint rejects. WGSL's storage memory model
    // already guarantees the visibility we need across the atomic ops below.
    #define PLS_DECLUI_UAV(IDX, NAME)                                          \
      layout(std430, set = PLS_TEXTURE_BINDINGS_SET, binding = IDX)            \
          buffer NAME##_struct                                                 \
      {                                                                        \
        uint _values[];                                                        \
      }                                                                        \
      NAME
  #elif defined(@TARGET_SPIRV)
    #define PLS_DECLUI_UAV(IDX, NAME)                                          \
      layout(std430, set = PLS_TEXTURE_BINDINGS_SET, binding = IDX)            \
          coherent buffer NAME##_struct                                        \
      {                                                                        \
        uint _values[];                                                        \
      }                                                                        \
      NAME
  #else
    #define PLS_DECLUI_UAV(IDX, NAME)                                          \
      layout(std430, binding = IDX) coherent buffer NAME##_struct              \
      {                                                                        \
        uint _values[];                                                        \
      }                                                                        \
      NAME
  #endif
  #define PLS_DECL4F_UAV PLS_DECLUI_UAV

  #define PLS_LOADUI_UAV(PLANE) PLANE._values[_plsIdx]
  #define PLS_STOREUI_UAV(PLANE, VALUE) PLANE._values[_plsIdx] = VALUE
  #define PLS_LOAD4F_UAV(PLANE) unpackUnorm4x8(PLS_LOADUI_UAV(PLANE))
  #define PLS_STORE4F_UAV(PLANE, VALUE)                                        \
    PLS_STOREUI_UAV(PLANE, packUnorm4x8(VALUE))
  #define PLS_ATOMIC_MAX(PLANE, X) atomicMax(PLANE._values[_plsIdx], X)
  #define PLS_ATOMIC_ADD(PLANE, X) atomicAdd(PLANE._values[_plsIdx], X)

#elif defined(@PLS_IMPL_STORAGE_TEXTURE) || defined(@USING_PLS_STORAGE_TEXTURES)

  #ifdef GL_ARB_shader_image_load_store
    #extension GL_ARB_shader_image_load_store : require
  #endif

  #define PLS_MAIN(NAME)                                                       \
    void main()                                                                \
    {                                                                          \
      int2 _plsCoord = ivec2(floor(_fragCoord));

  #define EMIT_PLS }

  #define PLS_CONTEXT_DECL , int2 _plsCoord
  #define PLS_CONTEXT_UNPACK , _plsCoord

  #ifdef @TARGET_SPIRV
    #define PLS_DECL4F_UAV(IDX, NAME)                                          \
      layout(set = PLS_TEXTURE_BINDINGS_SET, binding = IDX, rgba8)             \
          uniform mediump coherent image2D NAME
    #define PLS_DECLUI_UAV(IDX, NAME)                                          \
      layout(set = PLS_TEXTURE_BINDINGS_SET, binding = IDX, r32ui)             \
          uniform highp coherent uimage2D NAME
    #define PLS_DECL4F_RGB10_A2_UAV(IDX, NAME)                                 \
      layout(set = PLS_TEXTURE_BINDINGS_SET, binding = IDX, rgb10_a2)          \
          uniform mediump coherent image2D NAME
  #else
    #define PLS_DECL4F_UAV(IDX, NAME)                                          \
      layout(binding = IDX, rgba8) uniform mediump coherent image2D NAME
    #define PLS_DECLUI_UAV(IDX, NAME)                                          \
      layout(binding = IDX, r32ui) uniform highp coherent uimage2D NAME
    #define PLS_DECL4F_RGB10_A2_UAV(IDX, NAME)                                 \
      layout(binding = IDX, rgb10_a2) uniform mediump coherent image2D NAME;
  #endif

  #define PLS_LOADUI_UAV(PLANE) imageLoad(PLANE, _plsCoord).r
  #define PLS_STOREUI_UAV(PLANE, VALUE)                                        \
    imageStore(PLANE, _plsCoord, uvec4(VALUE))
  #define PLS_LOAD4F_UAV(PLANE) imageLoad(PLANE, _plsCoord)
  #define PLS_STORE4F_UAV(PLANE, VALUE) imageStore(PLANE, _plsCoord, VALUE)
  #define PLS_ATOMIC_MAX(PLANE, X) imageAtomicMax(PLANE, _plsCoord, X)
  #define PLS_ATOMIC_ADD(PLANE, X) imageAtomicAdd(PLANE, _plsCoord, X)

#else

  #define PLS_MAIN(NAME) void main()
  #define EMIT_PLS

  #define PLS_CONTEXT_DECL
  #define PLS_CONTEXT_UNPACK

#endif

// Define macros for implementing pixel local storage based on available
// extensions.
#ifdef @PLS_IMPL_ANGLE

  #extension GL_ANGLE_shader_pixel_local_storage : require

  #define PLS_BLOCK_BEGIN
  #define PLS_DECL4F(IDX, NAME)                                                \
    layout(binding = IDX, rgba8) uniform mediump pixelLocalANGLE NAME
  #define PLS_DECLUI(IDX, NAME)                                                \
    layout(binding = IDX, r32ui) uniform highp upixelLocalANGLE NAME
  #define PLS_BLOCK_END

  #define PLS_LOAD4F(PLANE) pixelLocalLoadANGLE(PLANE)
  #define PLS_LOADUI(PLANE) pixelLocalLoadANGLE(PLANE).r
  #define PLS_STORE4F(PLANE, VALUE) pixelLocalStoreANGLE(PLANE, VALUE)
  #define PLS_STOREUI(PLANE, VALUE) pixelLocalStoreANGLE(PLANE, uvec4(VALUE))

  #define PLS_PRESERVE_4F(PLANE)
  #define PLS_PRESERVE_UI(PLANE)

  #define PLS_INTERLOCK_BEGIN
  #define PLS_INTERLOCK_END

#endif // PLS_IMPL_ANGLE

#ifdef @PLS_IMPL_EXT_NATIVE

  #ifdef @FIXED_FUNCTION_COLOR_OUTPUT
    // fixedFunctionColorOutput renders directly to the framebuffer, which
    // requires EXT_shader_pixel_local_storage2.
    #extension GL_EXT_shader_pixel_local_storage2 : require
  #else
    #extension GL_EXT_shader_pixel_local_storage : require
  #endif

  #define PLS_BLOCK_BEGIN                                                      \
    __pixel_localEXT PLS                                                       \
    {
  #define PLS_DECL4F(IDX, NAME) layout(rgba8) mediump vec4 NAME
  #define PLS_DECL4F_RGB10_A2(IDX, NAME) layout(rgb10_a2) mediump vec4 NAME
  #define PLS_DECLUI(IDX, NAME) layout(r32ui) highp uint NAME
  #define PLS_BLOCK_END                                                        \
    }                                                                          \
    ;

  #define PLS_LOAD4F(PLANE) PLANE
  #define PLS_LOADUI(PLANE) PLANE
  #define PLS_STORE4F(PLANE, VALUE) PLANE = (VALUE)
  #define PLS_STOREUI(PLANE, VALUE) PLANE = (VALUE)

  #define PLS_PRESERVE_4F(PLANE) PLANE = PLANE
  #define PLS_PRESERVE_UI(PLANE) PLANE = PLANE

  #define PLS_INTERLOCK_BEGIN
  #define PLS_INTERLOCK_END

  #ifdef @FIXED_FUNCTION_COLOR_OUTPUT
    // EXT_shader_pixel_local_storage2 requires explicit output format
    // qualifiers on fragment shader outputs.
    #define PLS_FRAG_COLOR_MAIN(NAME)                                          \
      layout(location = 0, rgba8) out half4 _fragColor;                        \
      PLS_MAIN(NAME)
  #endif
#endif

#if defined(@PLS_IMPL_STORAGE_TEXTURE) || defined(@PLS_IMPL_STORAGE_BUFFER)

  #define PLS_BLOCK_BEGIN
  #define PLS_BLOCK_END

  #define PLS_DECL4F PLS_DECL4F_UAV
  #define PLS_DECLUI PLS_DECLUI_UAV
  #define PLS_DECL4F_RGB10_A2 PLS_DECL4F_RGB10_A2_UAV

  #define PLS_LOAD4F PLS_LOAD4F_UAV
  #define PLS_STORE4F PLS_STORE4F_UAV
  #define PLS_LOADUI PLS_LOADUI_UAV
  #define PLS_STOREUI PLS_STOREUI_UAV

  #define PLS_PRESERVE_4F(PLANE)
  #define PLS_PRESERVE_UI(PLANE)

  #if defined(GL_ARB_fragment_shader_interlock)
    #extension GL_ARB_fragment_shader_interlock : require
    #define PLS_INTERLOCK_BEGIN beginInvocationInterlockARB()
    #define PLS_INTERLOCK_END endInvocationInterlockARB()
  #elif defined(GL_INTEL_fragment_shader_ordering)
    #extension GL_INTEL_fragment_shader_ordering : require
    #define PLS_INTERLOCK_BEGIN beginFragmentShaderOrderingINTEL()
    #define PLS_INTERLOCK_END
  #else
    #define PLS_INTERLOCK_BEGIN
    #define PLS_INTERLOCK_END
  #endif

#endif // PLS_IMPL_STORAGE_TEXTURE || PLS_IMPL_STORAGE_BUFFER

#ifdef @PLS_IMPL_SUBPASS_LOAD

  #define PLS_BLOCK_BEGIN
  #define PLS_DECL4F_READONLY(IDX, NAME)                                       \
    layout(                                                                    \
        input_attachment_index = IDX,                                          \
        binding = IDX,                                                         \
        set = PLS_TEXTURE_BINDINGS_SET)                                        \
        uniform mediump subpassInput _in_##NAME
  #define PLS_DECL4F_WRITEONLY(IDX, NAME)                                      \
    layout(location = IDX) out mediump vec4 NAME
  #define PLS_DECL4F(IDX, NAME)                                                \
    PLS_DECL4F_READONLY(IDX, NAME);                                            \
    PLS_DECL4F_WRITEONLY(IDX, NAME)
  #define PLS_DECLUI(IDX, NAME)                                                \
    layout(                                                                    \
        input_attachment_index = IDX,                                          \
        binding = IDX,                                                         \
        set = PLS_TEXTURE_BINDINGS_SET)                                        \
        uniform highp usubpassInput _in_##NAME;                                \
    layout(location = IDX) out highp uvec4 NAME
  #define PLS_BLOCK_END

  #define PLS_LOAD4F(PLANE) subpassLoad(_in_##PLANE)
  #define PLS_LOADUI(PLANE) subpassLoad(_in_##PLANE).r
  #define PLS_STORE4F(PLANE, VALUE) PLANE = (VALUE)
  #define PLS_STOREUI(PLANE, VALUE) PLANE.r = (VALUE)

  #define PLS_PRESERVE_4F(PLANE) PLS_STORE4F(PLANE, subpassLoad(_in_##PLANE))
  #define PLS_PRESERVE_UI(PLANE) PLS_STOREUI(PLANE, subpassLoad(_in_##PLANE).r)

  #define PLS_INTERLOCK_BEGIN
  #define PLS_INTERLOCK_END

#endif

#ifdef @PLS_IMPL_NONE

  #define PLS_BLOCK_BEGIN
  #define PLS_DECL4F(IDX, NAME) layout(location = IDX) out mediump vec4 NAME
  #define PLS_DECLUI(IDX, NAME) layout(location = IDX) out highp uvec4 NAME
  #define PLS_BLOCK_END

  #define PLS_LOAD4F(PLANE) vec4(0)
  #define PLS_LOADUI(PLANE) 0u
  #define PLS_STORE4F(PLANE, VALUE) PLANE = (VALUE)
  #define PLS_STOREUI(PLANE, VALUE) PLANE.r = (VALUE)

  #define PLS_PRESERVE_4F(PLANE) PLANE = vec4(0)
  #define PLS_PRESERVE_UI(PLANE) PLANE.r = 0u

  #define PLS_INTERLOCK_BEGIN
  #define PLS_INTERLOCK_END

#endif

#ifndef PLS_DECL4F_READONLY
  #define PLS_DECL4F_READONLY PLS_DECL4F
#endif

// clang-format off
#ifdef @TARGET_SPIRV
#  define VERTEX_INDEX gl_VertexIndex
#  ifdef @ENABLE_INSTANCE_INDEX
#    define INSTANCE_INDEX gl_InstanceIndex
#  else
#    define INSTANCE_INDEX 0
#  endif
#else
#  ifdef @ENABLE_BASE_VERTEX
     // GL has no base vertex for indexed draws. The rendering backend sets
     // this uniform for us instead.
     uniform highp int @BASE_VERTEX_UNIFORM_NAME;
#    define VERTEX_INDEX (gl_VertexID + @BASE_VERTEX_UNIFORM_NAME)
#  else
#    define VERTEX_INDEX gl_VertexID
#  endif
#  ifdef @ENABLE_INSTANCE_INDEX
#    ifdef @BASE_INSTANCE_UNIFORM_NAME
       // gl_BaseInstance isn't supported on this platform. The rendering
       // backend will set this uniform for us instead.
       uniform highp int @BASE_INSTANCE_UNIFORM_NAME;
#      define INSTANCE_INDEX (gl_InstanceID + @BASE_INSTANCE_UNIFORM_NAME)
#    else
#      define INSTANCE_INDEX (gl_InstanceID + gl_BaseInstance)
#    endif
#  else
#    define INSTANCE_INDEX 0
#  endif
#endif
// clang-format on

#define VERTEX_CONTEXT_DECL
#define VERTEX_CONTEXT_UNPACK

#define COMPUTE_CONTEXT_DECL
#define COMPUTE_CONTEXT_UNPACK

#define CLIP_CONTEXT_FORWARD
#define CLIP_CONTEXT_UNPACK

#define VERTEX_MAIN(NAME, Attrs, attrs, _vertexIdx, _instanceIdx)              \
  void main()                                                                  \
  {                                                                            \
    int _vertexIdx = VERTEX_INDEX;                                             \
    int _instanceIdx = INSTANCE_INDEX;

// clang-format off
#define IMAGE_RECT_VERTEX_MAIN(NAME, Attrs, attrs, ImageDrawAttrs, imageDrawAttrs, _vertexIdx, _instanceIdx)                                    \
    VERTEX_MAIN(NAME, Attrs, attrs, _vertexIdx, _instanceIdx)
#define IMAGE_MESH_VERTEX_MAIN(NAME, PositionAttr, position, UVAttr, uv, ImageDrawAttrs,  imageDrawAttrs, _vertexIdx)                                      \
    VERTEX_MAIN(NAME, PositionAttr, position, _vertexIdx, _instanceIdx)
// clang-format on

#define VARYING_INIT(NAME, TYPE)
#define VARYING_PACK(NAME)
#define VARYING_UNPACK(NAME, TYPE)

#define EMIT_VERTEX(_pos)                                                      \
  gl_Position = _pos;                                                          \
  }

#define FRAG_DATA_MAIN(DATA_TYPE, NAME)                                        \
  layout(location = 0) out DATA_TYPE _fd;                                      \
  void main()

#define FRAG_DATA_MAIN_WITH_CLOCKWISE(DATA_TYPE, NAME)                         \
  FRAG_DATA_MAIN(DATA_TYPE, NAME)

#define _clockwise gl_FrontFacing

#define EMIT_FRAG_DATA(VALUE) _fd = VALUE

#define _fragCoord gl_FragCoord.xy

#define FRAGMENT_CONTEXT_DECL
#define FRAGMENT_CONTEXT_UNPACK

#if defined(@PLS_IMPL_STORAGE_TEXTURE) || defined(@PLS_IMPL_STORAGE_BUFFER)
  // Global storage is expensive to update. It's faster to conditionally update
  // them when possible.
  #define PLS_STORE4F_OPTIONAL_IF(CONDITION, PLANE, VALUE)                     \
    if (!(CONDITION))                                                          \
    {                                                                          \
      PLS_STORE4F(PLANE, VALUE);                                               \
    }
  #define PLS_STOREUI_OPTIONAL_IF(CONDITION, PLANE, VALUE)                     \
    if (!(CONDITION))                                                          \
    {                                                                          \
      PLS_STOREUI(PLANE, VALUE);                                               \
    }
#else
  // Cheap forms of PLS do better to update unconditionally, even if it might be
  // a no-op. (Especially since we otherwise would have had to preserve anyway.)
  #define PLS_STORE4F_OPTIONAL_IF(CONDITION, PLANE, VALUE)                     \
    PLS_STORE4F(PLANE, VALUE);
  #define PLS_STOREUI_OPTIONAL_IF(CONDITION, PLANE, VALUE)                     \
    PLS_STOREUI(PLANE, VALUE);
#endif

#ifndef PLS_FRAG_COLOR_MAIN
  #define PLS_FRAG_COLOR_MAIN(NAME)                                            \
    layout(location = 0) out half4 _fragColor;                                 \
    PLS_MAIN(NAME)
#endif

#define EMIT_PLS_AND_FRAG_COLOR EMIT_PLS

#if defined(@TARGET_SPIRV) && !defined(@TARGET_WGSL)
  #ifdef @MSAA_DST_COLOR
    // The color attachment is multisampled, so the read has to average the
    // samples this fragment actually covers.
    #define DST_COLOR_TEXTURE(NAME)                                            \
      layout(                                                                  \
          input_attachment_index = 0,                                          \
          binding = COLOR_PLANE_IDX,                                           \
          set = PLS_TEXTURE_BINDINGS_SET) uniform mediump subpassInputMS NAME
    #define DST_COLOR_FETCH(NAME)                                              \
      dst_color_fetch(                                                         \
          mat4(                                                                \
              subpassLoad(NAME, 0),                                            \
              subpassLoad(NAME, 1),                                            \
              subpassLoad(NAME, 2),                                            \
              subpassLoad(NAME, 3)),                                           \
          gl_SampleMaskIn[0])
  #else
    // The color attachment is single-sampled, so fetch it directly.
    #define DST_COLOR_TEXTURE(NAME)                                            \
      layout(                                                                  \
          input_attachment_index = 0,                                          \
          binding = COLOR_PLANE_IDX,                                           \
          set = PLS_TEXTURE_BINDINGS_SET) uniform mediump subpassInput NAME
    #define DST_COLOR_FETCH(NAME) subpassLoad(NAME)
  #endif // @MSAA_DST_COLOR
#else
  #define DST_COLOR_TEXTURE(NAME)                                              \
    TEXTURE_RGBA8(PER_FLUSH_BINDINGS_SET, DST_COLOR_TEXTURE_IDX, NAME)
  #define DST_COLOR_FETCH(NAME) texelFetch(NAME, ivec2(floor(_fragCoord.xy)), 0)
#endif

#ifdef @COMPUTE
  #define _globalID gl_GlobalInvocationID
  #define _localID gl_LocalInvocationID
  #define _groupID gl_WorkGroupID
  #define _localIndex gl_LocalInvocationIndex

  #define COMPUTE_MAIN(NAME, X, Y, Z)                                          \
    layout(local_size_x = X, local_size_y = Y, local_size_z = Z) in;           \
    void main()

  #define WORKGROUP_SHARED_ARRAY(TYPE, NAME, SIZE) shared TYPE NAME[SIZE]
  #define WORKGROUP_SHARED_DECLARE
  #define WORKGROUP_SHARED(NAME) NAME
  // memoryBarrierShared() is required by GLSL ES 3.10, where barrier() doesn't
  // synchronize shared memory by itself.
  #define WORKGROUP_BARRIER                                                    \
    memoryBarrierShared();                                                     \
    barrier()
#endif

#define MUL(A, B) ((A) * (B))

precision highp float;
precision highp int;

#if @GLSL_VERSION < 310
// Polyfill ES 3.1+ methods.
INLINE half4 polyfill_unpackUnorm4x8(uint u)
{
  uint4 vals = uint4(u & 0xffu, (u >> 8) & 0xffu, (u >> 16) & 0xffu, u >> 24);
  return float4(vals) * (1. / 255.);
}
  // Use #define for unpackUnorm4x8 because some drivers (e.g., Adreno 308)
  // incorrectly declare this builtin on ES 3.0, leading to compiler errors if
  // we just declare it as a normal function.
  #define unpackUnorm4x8 polyfill_unpackUnorm4x8
#endif

#ifndef @TARGET_SPIRV
// Always polyfill bitfieldExtract on OpenGL. It's missing before ES 3.1, and
// Adreno 640 (ES 3.2) miscompiles the builtin even after ES 3.1.
INLINE uint polyfill_bitfieldExtract(uint value, int offset, int bits)
{
  return (value >> offset) & ((1u << bits) - 1u);
}
  #define bitfieldExtract polyfill_bitfieldExtract
#endif
