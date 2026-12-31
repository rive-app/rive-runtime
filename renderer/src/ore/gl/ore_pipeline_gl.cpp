/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/gl/load_gles_extensions.hpp"
#include "rive/renderer/ore/ore_context_gl.hpp"
#include "ore_pipeline_gl.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include <string>
#include <vector>

namespace rive::ore
{

#if defined(ORE_BACKEND_GL)

PipelineGL::~PipelineGL()
{
  if (m_glProgram == 0)
    return;
  GLint done = GL_TRUE;
  if (m_parked != nullptr && m_parked->contextAlive &&
      m_status == BuildStatus::pending)
    glGetProgramiv(m_glProgram, GL_COMPLETION_STATUS_KHR, &done);
  if (done)
    glDeleteProgram(m_glProgram);
  else
    m_parked->programs.push_back(m_glProgram);
}

static bool isShadowSampler(GLenum type)
{
  return type == GL_SAMPLER_2D_SHADOW || type == GL_SAMPLER_2D_ARRAY_SHADOW ||
         type == GL_SAMPLER_CUBE_SHADOW;
}

// The plain sampler types a depth texture can also be read through.
static bool isPlainDepthSampler(GLenum type)
{
  return type == GL_SAMPLER_2D || type == GL_SAMPLER_2D_ARRAY ||
         type == GL_SAMPLER_CUBE;
}

// Past every texture `map` binds and every twin `twins` hold.
static uint32_t firstFreeTextureUnit(
    const BindingMap& map,
    const std::vector<GLSamplerUnits::UnitTwin>& twins)
{
  uint32_t free = 0;
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& e = map.at(i);
    // An image unit is not a texture unit.
    if (e.kind != ResourceKind::SampledTexture)
      continue;
    for (uint16_t slot : e.backendSlot)
    {
      if (slot != BindingMap::kAbsent && slot >= free)
        free = slot + 1u;
    }
  }
  for (const GLSamplerUnits::UnitTwin& twin : twins)
    free = std::max(free, twin.twin + 1u);
  return free;
}

namespace
{
struct ActiveUniform
{
  std::string name;
  GLenum type;
  GLint size;
};

struct SamplerUniform
{
  std::string name;
  bool shadow;
  GLint location = -1;
  GLint unit = 0;
};

// A sampler uniform a stage's fixup table names that the program kept.
struct StageRead
{
  const std::string* name;
  uint8_t group;
  uint8_t binding;
  bool shadow;
};
} // namespace

static std::vector<ActiveUniform> activeUniforms(GLuint program)
{
  GLint count = 0;
  glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
  std::vector<ActiveUniform> uniforms;
  for (GLint i = 0; i < count; ++i)
  {
    char name[256] = {};
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(program, i, sizeof(name), nullptr, &size, &type, name);
    uniforms.push_back({name, type, size});
  }
  return uniforms;
}

static std::vector<StageRead> stageReads(
    const ShaderModule* module,
    const std::vector<ActiveUniform>& active)
{
  std::vector<StageRead> reads;
  for (const ShaderModule::GLFixupEntry& row : module->m_glFixup)
  {
    if (row.kind != ShaderModule::GLFixupEntry::Kind::SamplerUniform)
      continue;
    const BindingMap::Entry* texture = module->m_bindingMap.entryAtSlot(
        ResourceKind::SampledTexture,
        row.slot);
    // A malformed map may name a group the pipeline has no table for.
    if (texture == nullptr || texture->group >= kMaxBindGroups)
      continue;
    for (const ActiveUniform& uniform : active)
    {
      if (uniform.name == row.name)
        reads.push_back(
            {&row.name,
             texture->group,
             texture->binding,
             isShadowSampler(uniform.type)});
    }
  }
  return reads;
}

// The first of `count` pairs giving the texture a sampler that `layouts` hold
// as one that compares, or as one that does not.
static const TextureSamplerPair* pairedSampler(
    const TextureSamplerPair* pairs,
    size_t count,
    const rcp<BindGroupLayout>* layouts,
    const StageRead& texture)
{
  const BindingKind kind = texture.shadow ? BindingKind::comparisonSampler
                                          : BindingKind::sampler;
  for (size_t i = 0; i < count; ++i)
  {
    const TextureSamplerPair& pair = pairs[i];
    if (pair.textureGroup != texture.group ||
        pair.textureBinding != texture.binding ||
        pair.samplerGroup >= kMaxBindGroups)
      continue;
    const BindGroupLayout* layout = layouts[pair.samplerGroup].get();
    const BindGroupLayoutEntry* entry = layout != nullptr
                                            ? layout->findEntry(
                                                  pair.samplerBinding)
                                            : nullptr;
    if (entry != nullptr && entry->kind == kind)
      return &pair;
  }
  return nullptr;
}

static bool pairTextureApart(
    const TextureSamplerPair* vertex,
    size_t vertexCount,
    const TextureSamplerPair* fragment,
    size_t fragmentCount)
{
  for (size_t v = 0; v < vertexCount; ++v)
  {
    for (size_t f = 0; f < fragmentCount; ++f)
    {
      if (vertex[v].textureGroup == fragment[f].textureGroup &&
          vertex[v].textureBinding == fragment[f].textureBinding &&
          !(vertex[v] == fragment[f]))
        return true;
    }
  }
  return false;
}

static std::string pastTextureUnits(const char* read, GLint units)
{
  return std::string(read) + " needs a second texture unit, past the " +
         std::to_string(units) + " this GL context has";
}

bool GLSamplerUnits::pairSamplers(
    GLuint program,
    const BindingMap& map,
    const ShaderModule* module,
    BindingMap::Stage stage,
    std::string* error)
{
  if (module == nullptr)
    return true;
  GLint units = 0;
  for (const ShaderModule::GLFixupEntry& row : module->m_glFixup)
  {
    if (row.kind != ShaderModule::GLFixupEntry::Kind::SamplerTwin)
      continue;
    if (units == 0)
    {
      glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
      // Emscripten resolves a uniform location against the current program.
      glUseProgram(program);
    }
    const GLint location = glGetUniformLocation(program, row.name.c_str());
    const uint16_t unit = map.lookup(
        row.pair.textureGroup,
        row.pair.textureBinding,
        ResourceKind::SampledTexture,
        stage);
    // One table serves every entry of a stage, so a row may be another's.
    if (location < 0 || unit == BindingMap::kAbsent)
      continue;
    const uint32_t next = firstFreeTextureUnit(map, twins);
    if (next >= static_cast<uint32_t>(units))
    {
      glUseProgram(0);
      *error = pastTextureUnits(
          "a texture one stage samples through several samplers",
          units);
      return false;
    }
    glUniform1i(location, static_cast<GLint>(next));
    twins.push_back(
        {unit,
         static_cast<uint16_t>(next),
         false,
         true,
         row.pair.samplerGroup,
         row.pair.samplerBinding});
  }
  if (units != 0)
    glUseProgram(0);
  return true;
}

bool GLSamplerUnits::separateStages(
    GLuint program,
    const Pipeline& pipeline,
    size_t fragmentPairsAt,
    const ShaderModule* fragment,
    std::string* error)
{
  const TextureSamplerPair* vertexPairs = pipeline.m_textureSamplerPairs.data();
  const TextureSamplerPair* fragmentPairs = vertexPairs + fragmentPairsAt;
  const size_t fragmentCount = pipeline.m_textureSamplerPairs.size() -
                               fragmentPairsAt;
  // Listing a program's uniforms is a round trip each on WebGL, so only where
  // it can matter.
  if (!pairTextureApart(
          vertexPairs,
          fragmentPairsAt,
          fragmentPairs,
          fragmentCount))
    return true;
  const std::vector<ActiveUniform> active = activeUniforms(program);
  GLint units = 0;
  glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
  uint32_t next = firstFreeTextureUnit(pipeline.m_bindingMap, twins);
  // Emscripten resolves a uniform location against the current program, not
  // the one passed in, so the program is current before the first query.
  glUseProgram(program);
  for (const StageRead& read : stageReads(fragment, active))
  {
    const TextureSamplerPair* own = pairedSampler(
        fragmentPairs,
        fragmentCount,
        pipeline.m_layouts,
        read);
    const TextureSamplerPair* other = pairedSampler(
        vertexPairs,
        fragmentPairsAt,
        pipeline.m_layouts,
        read);
    const uint16_t unit = glUnit(
        pipeline.slots(read.group, read.binding, SlotSpace::texture));
    // Also where the program dropped the vertex stage's uniform, as the
    // texture's own unit still takes the vertex stage's sampler.
    if (own == nullptr || other == nullptr || *own == *other ||
        unit == BindingMap::kAbsent)
      continue;
    if (next >= static_cast<uint32_t>(units))
    {
      glUseProgram(0);
      *error = pastTextureUnits(
          "a texture the vertex and fragment stages sample through "
          "different samplers",
          units);
      return false;
    }
    glUniform1i(
        glGetUniformLocation(program, read.name->c_str()),
        static_cast<GLint>(next));
    twins.push_back({unit, static_cast<uint16_t>(next++), true});
  }
  glUseProgram(0);
  return true;
}

bool GLSamplerUnits::separate(
    GLuint program,
    const BindingMap& map,
    std::string* error)
{
  std::vector<SamplerUniform> uniforms;
  bool anyShadow = false;
  for (const ActiveUniform& uniform : activeUniforms(program))
  {
    const bool shadow = isShadowSampler(uniform.type);
    if (uniform.size != 1 || (!shadow && !isPlainDepthSampler(uniform.type)))
      continue;
    uniforms.push_back({uniform.name, shadow});
    anyShadow |= shadow;
  }
  // Querying a uniform is a round trip on WebGL, so only where it can matter.
  if (!anyShadow)
    return true;
  // Emscripten resolves a uniform location against the current program, not
  // the one passed in, so the program is current before the first query.
  glUseProgram(program);
  for (SamplerUniform& uniform : uniforms)
  {
    uniform.location = glGetUniformLocation(program, uniform.name.c_str());
    glGetUniformiv(program, uniform.location, &uniform.unit);
  }

  GLint units = 0;
  glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
  uint32_t next = firstFreeTextureUnit(map, twins);
  for (const SamplerUniform& shadow : uniforms)
  {
    const auto unit = static_cast<uint16_t>(shadow.unit);
    if (!shadow.shadow || comparesAt(unit))
      continue;
    shadows.push_back(unit);
    bool moved = false;
    for (const SamplerUniform& plain : uniforms)
    {
      if (plain.shadow || plain.unit != shadow.unit)
        continue;
      if (next >= static_cast<uint32_t>(units))
      {
        glUseProgram(0);
        *error = pastTextureUnits(
            "a depth texture read with and without a comparison",
            units);
        return false;
      }
      glUniform1i(plain.location, static_cast<GLint>(next));
      moved = true;
    }
    if (moved)
      twins.push_back({unit, static_cast<uint16_t>(next++)});
  }
  glUseProgram(0);
  return true;
}

#endif // ORE_BACKEND_GL

} // namespace rive::ore
