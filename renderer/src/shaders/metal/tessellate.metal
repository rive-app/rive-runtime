#include <metal_stdlib>

#define COMPUTE

#include "metal.minified.glsl"
#include "constants.minified.glsl"

#include "flush_uniforms.minified.glsl"
#include "common.minified.glsl"
#include "bezier_utils.minified.glsl"
#include "tessellate_common.minified.glsl"
#include "tessellate.minified.comp"
