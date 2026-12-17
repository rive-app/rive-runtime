
#include "catch.hpp"
#include "scripting_test_utilities.hpp"
#include "utils/no_op_factory.hpp"
#include "utils/no_op_renderer.hpp"

using namespace rive;

namespace
{
// Counts commits. A commit is where the deferred and serializing renderers
// copy the whole instance array, so it is the cost to keep down.
class CountingInstances : public ImageMeshInstances
{
public:
  CountingInstances(size_t count) : ImageMeshInstances(count) {}

  int commits = 0;

protected:
  void onEndEdit() override { ++commits; }
};

class CountingFactory : public NoOpFactory
{
public:
  rcp<CountingInstances> instances;

  rcp<ImageMeshInstances> makeImageMeshInstances(size_t count) override
  {
    instances = make_rcp<CountingInstances>(count);
    return instances;
  }
};

class TestImage : public RenderImage
{};

// Keeps the instances each instanced draw was handed.
class InstanceRecorder : public NoOpRenderer
{
public:
  std::vector<std::vector<ImageMeshInstanceData>> draws;
  bool drewWhileEditing = false;

  void drawImageMeshInstanced(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer>,
      rcp<RenderBuffer>,
      rcp<RenderBuffer>,
      uint32_t,
      uint32_t,
      rcp<ImageMeshInstances> instances) override
  {
#ifdef DEBUG
    drewWhileEditing = drewWhileEditing || instances->isEditing();
#endif
    draws.emplace_back(
        instances->instanceData().begin(),
        instances->instanceData().end());
  }
};

// Keeps the blend mode and additiveness each image draw was handed.
class BlendRecorder : public NoOpRenderer
{
public:
  // Windows builds refuse to hide the plain overloads.
  using NoOpRenderer::drawImage;
  using NoOpRenderer::drawImageMesh;

  struct Draw
  {
    bool mesh;
    BlendMode blendMode;
    float additiveness;
  };
  std::vector<Draw> draws;

  void drawImage(
      const RenderImage*,
      ImageSampler,
      BlendMode blendMode,
      float,
      float additiveness) override
  {
    draws.push_back({false, blendMode, additiveness});
  }

  void drawImageMesh(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer>,
      rcp<RenderBuffer>,
      rcp<RenderBuffer>,
      uint32_t,
      uint32_t,
      BlendMode blendMode,
      float,
      float additiveness) override
  {
    draws.push_back({true, blendMode, additiveness});
  }
};

// One MeshInstances with fill(count, opacity) to write it and render(renderer,
// image) to draw it.
const char* meshInstancesSource =
    R"(local vertices = VertexBuffer()
vertices:add(Vector.xy(0, 0), Vector.xy(1, 0), Vector.xy(1, 1))
local uvs = VertexBuffer()
uvs:add(Vector.xy(0, 0), Vector.xy(1, 0), Vector.xy(1, 1))
local triangles = TriangleBuffer()
triangles:add(0, 1, 2)
local sampler = ImageSampler('clamp', 'clamp', 'bilinear')
local instances = MeshInstances()

function fill(count: number, opacity: number)
  instances:resize(count)
  for i = 0, count - 1 do
    instances:set(i, Mat2D.withTranslation(i, 0), opacity, 0.25, Vector.xy(0.5, 0), Vector.xy(0.5, 1))
  end
end

function grow(count: number)
  for i = 0, count - 1 do
    instances:resize(i + 1)
    instances:set(i, Mat2D.withTranslation(10 + i, 0))
  end
end

function setPastEnd(): string
  instances:resize(2)
  local ok, message = pcall(function()
    instances:set(2, Mat2D.identity())
  end)
  return message
end

function render(renderer: Renderer, image: Image)
  renderer:drawImageMeshInstanced(image, sampler, vertices, uvs, triangles, instances)
end

function renderBlended(renderer: Renderer, image: Image, blendMode: BlendMode)
  renderer:drawImage(image, sampler, blendMode, 1)
  renderer:drawImageMesh(image, sampler, vertices, uvs, triangles, blendMode, 1)
end
)";

void fill(lua_State* L, int count, float opacity)
{
  lua_getglobal(L, "fill");
  lua_pushnumber(L, count);
  lua_pushnumber(L, opacity);
  REQUIRE(lua_pcall(L, 2, 0, 0) == LUA_OK);
}

void render(lua_State* L, Renderer* renderer)
{
  lua_getglobal(L, "render");
  auto scriptedRenderer = lua_newrive<ScriptedRenderer>(L, renderer);
  ScriptedImage::luaNew(L)->image = make_rcp<TestImage>();
  REQUIRE(lua_pcall(L, 2, 0, 0) == LUA_OK);
  CHECK(scriptedRenderer->end());
}

void renderBlended(lua_State* L, Renderer* renderer, const char* blendMode)
{
  lua_getglobal(L, "renderBlended");
  auto scriptedRenderer = lua_newrive<ScriptedRenderer>(L, renderer);
  ScriptedImage::luaNew(L)->image = make_rcp<TestImage>();
  lua_pushstring(L, blendMode);
  REQUIRE(lua_pcall(L, 3, 0, 0) == LUA_OK);
  CHECK(scriptedRenderer->end());
}

// Keeps its bytes, so a draw can be read back.
class KeptBuffer : public RenderBuffer
{
public:
  KeptBuffer(RenderBufferType type, RenderBufferFlags flags, size_t size)
      : RenderBuffer(type, flags, size)
      , bytes(size)
  {}

  std::vector<uint8_t> bytes;

protected:
  void* onMap() override { return bytes.data(); }
  void onUnmap() override {}
};

class KeepingFactory : public CountingFactory
{
public:
  rcp<RenderBuffer> makeRenderBuffer(
      RenderBufferType type,
      RenderBufferFlags flags,
      size_t size) override
  {
    return make_rcp<KeptBuffer>(type, flags, size);
  }
};

// Counts the meshes that reach the renderer, and whether each read only
// indices and vertices the buffers it was handed hold.
class MeshCounter : public NoOpRenderer
{
public:
  int meshes = 0;
  bool held = true;

  void drawImageMesh(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer> vertices,
      rcp<RenderBuffer> uvs,
      rcp<RenderBuffer> indices,
      uint32_t,
      uint32_t indexCount,
      BlendMode,
      float) override
  {
    note(vertices, uvs, indices, indexCount);
  }

  void drawImageMeshInstanced(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer> vertices,
      rcp<RenderBuffer> uvs,
      rcp<RenderBuffer> indices,
      uint32_t,
      uint32_t indexCount,
      rcp<ImageMeshInstances>) override
  {
    note(vertices, uvs, indices, indexCount);
  }

private:
  void note(
      const rcp<RenderBuffer>& vertices,
      const rcp<RenderBuffer>& uvs,
      const rcp<RenderBuffer>& indices,
      uint32_t indexCount)
  {
    ++meshes;
    const std::vector<uint8_t>& bytes = static_cast<KeptBuffer*>(indices.get())
                                            ->bytes;
    const size_t vertexCount = std::min(
                                   vertices->sizeInBytes(),
                                   uvs->sizeInBytes()) /
                               sizeof(Vec2D);
    held = held && indexCount * sizeof(uint16_t) <= bytes.size();
    for (uint32_t i = 0; held && i < indexCount; i++)
    {
      uint16_t index;
      memcpy(&index, bytes.data() + i * sizeof(index), sizeof(index));
      held = index < vertexCount;
    }
  }
};

// drawMesh draws a mesh of that many vertices and uvs whose one triangle
// reaches `highest`, none when negative, and returns the error or ''.
const char* meshBoundsSource =
    R"(local sampler = ImageSampler('clamp', 'clamp', 'bilinear')
local instances = MeshInstances(1)

local function filled(count: number): VertexBuffer
  local buffer = VertexBuffer()
  for i = 1, count do
    buffer:add(Vector.xy(i, 0))
  end
  return buffer
end

local function drawn(renderer: Renderer, image: Image, vertices: VertexBuffer, uvs: VertexBuffer, triangles: TriangleBuffer, instanced: boolean): string
  local ok, message = pcall(function()
    if instanced then
      renderer:drawImageMeshInstanced(image, sampler, vertices, uvs, triangles, instances)
    else
      renderer:drawImageMesh(image, sampler, vertices, uvs, triangles, 'srcOver', 1)
    end
  end)
  return if ok then '' else message
end

function drawMesh(renderer: Renderer, image: Image, vertexCount: number, uvCount: number, highest: number, instanced: boolean): string
  local triangles = TriangleBuffer()
  if highest >= 0 then
    triangles:add(0, 0, highest)
  end
  return drawn(renderer, image, filled(vertexCount), filled(uvCount), triangles, instanced)
end

function drawAfterReset(renderer: Renderer, image: Image): string
  local triangles = TriangleBuffer()
  triangles:add(0, 1, 9)
  triangles:reset()
  triangles:add(0, 1, 2)
  return drawn(renderer, image, filled(3), filled(3), triangles, false)
end

-- Each add raises partway, after the buffers were drawn once.
function drawAfterFailedAdds(renderer: Renderer, image: Image): string
  local vertices = filled(3)
  local uvs = filled(3)
  local triangles = TriangleBuffer()
  triangles:add(0, 1, 2)
  drawn(renderer, image, vertices, uvs, triangles, false)
  local anyVertices: any = vertices
  local anyUvs: any = uvs
  pcall(function() anyVertices:add(Vector.xy(9, 9), false) end)
  pcall(function() anyUvs:add(Vector.xy(9, 9), false) end)
  pcall(function() triangles:add(0, 0, 70000) end)
  drawn(renderer, image, vertices, uvs, triangles, false)
  triangles:add(0, 1, 3)
  return drawn(renderer, image, vertices, uvs, triangles, false)
end
)";

// Calls `function` with a renderer, an image and `arguments`, for its error.
std::string meshError(
    lua_State* L,
    Renderer* renderer,
    const char* function,
    std::initializer_list<int> arguments = {},
    bool instanced = false)
{
  lua_getglobal(L, function);
  auto scriptedRenderer = lua_newrive<ScriptedRenderer>(L, renderer);
  ScriptedImage::luaNew(L)->image = make_rcp<TestImage>();
  for (int argument : arguments)
  {
    lua_pushnumber(L, argument);
  }
  lua_pushboolean(L, instanced);
  REQUIRE(lua_pcall(L, 3 + static_cast<int>(arguments.size()), 1, 0) == LUA_OK);
  std::string error = lua_tostring(L, -1);
  lua_pop(L, 1);
  CHECK(scriptedRenderer->end());
  return error;
}
} // namespace

TEST_CASE(
    "a mesh whose triangles name a vertex past its buffers is an error",
    "[scripting]")
{
  KeepingFactory factory;
  ScriptingTest vm(meshBoundsSource, 0, false, {}, true, &factory);
  lua_State* L = vm.state();
  MeshCounter counter;

  CHECK(meshError(L, &counter, "drawMesh", {3, 3, 2}).empty());
  CHECK(meshError(L, &counter, "drawMesh", {3, 3, 2}, true).empty());
  // More uvs or vertices than the triangles reach are fine.
  CHECK(meshError(L, &counter, "drawMesh", {3, 5, 2}).empty());
  CHECK(meshError(L, &counter, "drawMesh", {5, 3, 2}).empty());
  // So is a mesh with no triangles, whatever its buffers hold.
  CHECK(meshError(L, &counter, "drawMesh", {0, 0, -1}).empty());
  // A reset forgets the indices before it.
  CHECK(meshError(L, &counter, "drawAfterReset").empty());
  CHECK(counter.meshes == 6);
  // An add that raises partway leaves no older, shorter buffer to draw.
  CHECK(meshError(L, &counter, "drawAfterFailedAdds").empty());
  CHECK(counter.meshes == 9);

  auto contains = [](const std::string& error, const char* text) {
    INFO(error);
    return error.find(text) != std::string::npos;
  };
  CHECK(contains(
      meshError(L, &counter, "drawMesh", {3, 3, 3}),
      "drawImageMesh: a triangle names vertex 3, and the vertex buffer holds "
      "3"));
  CHECK(contains(
      meshError(L, &counter, "drawMesh", {3, 2, 2}),
      "drawImageMesh: a triangle names vertex 2, and the uv buffer holds 2"));
  CHECK(contains(
      meshError(L, &counter, "drawMesh", {0, 0, 0}),
      "drawImageMesh: a triangle names vertex 0, and the vertex buffer holds "
      "0"));
  CHECK(contains(
      meshError(L, &counter, "drawMesh", {3, 3, 3}, true),
      "drawImageMeshInstanced: a triangle names vertex 3, and the vertex "
      "buffer holds 3"));
  CHECK(counter.meshes == 9);
  CHECK(counter.held);
}

TEST_CASE("MeshInstances:set commits once per draw", "[scripting]")
{
  CountingFactory factory;
  ScriptingTest vm(meshInstancesSource, 0, false, {}, true, &factory);
  lua_State* L = vm.state();
  InstanceRecorder recorder;
  REQUIRE(factory.instances != nullptr);

  // A hundred set() calls hand the renderer nothing until the draw, which
  // takes them all in one commit.
  fill(L, 100, 0.5f);
  CHECK(factory.instances->commits == 0);
  render(L, &recorder);
  CHECK(factory.instances->commits == 1);
  CHECK(!recorder.drewWhileEditing);

  REQUIRE(recorder.draws.size() == 1);
  REQUIRE(recorder.draws[0].size() == 100);
  const ImageMeshInstanceData& seventh = recorder.draws[0][7];
  CHECK(seventh.transform.tx() == 7.0f);
  CHECK(seventh.opacity == 0.5f);
  CHECK(seventh.additiveness == 0.25f);
  CHECK(seventh.uvTranslate == Vec2D(0.5f, 0.0f));
  CHECK(seventh.uvScale == Vec2D(0.5f, 1.0f));

  // The next frame rewrites every instance, and still commits once.
  fill(L, 100, 0.75f);
  render(L, &recorder);
  CHECK(factory.instances->commits == 2);
  REQUIRE(recorder.draws.size() == 2);
  CHECK(recorder.draws[1][99].opacity == 0.75f);

  // Drawing again without writing commits nothing.
  render(L, &recorder);
  CHECK(factory.instances->commits == 2);
  REQUIRE(recorder.draws.size() == 3);
  CHECK(recorder.draws[2][99].opacity == 0.75f);
}

TEST_CASE(
    "MeshInstances:resize keeps earlier sets and commits once per draw",
    "[scripting]")
{
  CountingFactory factory;
  ScriptingTest vm(meshInstancesSource, 0, false, {}, true, &factory);
  lua_State* L = vm.state();
  InstanceRecorder recorder;
  REQUIRE(factory.instances != nullptr);

  // Growing one instance at a time resizes before every set(). None of
  // those resizes may commit, or growth costs a copy of the array per step.
  lua_getglobal(L, "grow");
  lua_pushnumber(L, 100);
  REQUIRE(lua_pcall(L, 1, 0, 0) == LUA_OK);
  CHECK(factory.instances->commits == 0);
  render(L, &recorder);
  CHECK(factory.instances->commits == 1);
  CHECK(!recorder.drewWhileEditing);

  REQUIRE(recorder.draws.size() == 1);
  REQUIRE(recorder.draws[0].size() == 100);
  for (size_t i = 0; i < 100; i++)
  {
    CHECK(recorder.draws[0][i].transform.tx() == 10.0f + i);
  }
}

TEST_CASE(
    "an image draws additive only in the additive blend mode",
    "[scripting]")
{
  CountingFactory factory;
  ScriptingTest vm(meshInstancesSource, 0, false, {}, true, &factory);
  lua_State* L = vm.state();

  const std::pair<const char*, BlendMode> modes[] = {
      {"srcOver", BlendMode::srcOver},
      {"additive", BlendMode::additive},
      {"screen", BlendMode::screen},
      {"overlay", BlendMode::overlay},
      {"darken", BlendMode::darken},
      {"lighten", BlendMode::lighten},
      {"colorDodge", BlendMode::colorDodge},
      {"colorBurn", BlendMode::colorBurn},
      {"hardLight", BlendMode::hardLight},
      {"softLight", BlendMode::softLight},
      {"difference", BlendMode::difference},
      {"exclusion", BlendMode::exclusion},
      {"multiply", BlendMode::multiply},
      {"hue", BlendMode::hue},
      {"saturation", BlendMode::saturation},
      {"color", BlendMode::color},
      {"luminosity", BlendMode::luminosity},
  };
  for (const auto& mode : modes)
  {
    INFO(mode.first);
    BlendRecorder recorder;
    renderBlended(L, &recorder, mode.first);
    REQUIRE(recorder.draws.size() == 2);
    CHECK(!recorder.draws[0].mesh);
    CHECK(recorder.draws[1].mesh);
    for (const BlendRecorder::Draw& draw : recorder.draws)
    {
      CHECK(draw.blendMode == mode.second);
      CHECK(
          draw.additiveness ==
          (mode.second == BlendMode::additive ? 1.0f : 0.0f));
    }
  }
}

TEST_CASE("MeshInstances:set rejects an index past the end", "[scripting]")
{
  CountingFactory factory;
  ScriptingTest vm(meshInstancesSource, 0, false, {}, true, &factory);
  lua_State* L = vm.state();

  lua_getglobal(L, "setPastEnd");
  REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
  REQUIRE(lua_isstring(L, -1));
  CHECK(
      std::string(lua_tostring(L, -1))
          .find("index 2 is past the end of MeshInstances") !=
      std::string::npos);
}

TEST_CASE("mesh can be constructed", "[scripting]")
{
  CHECK(
      lua_userdatatag(
          ScriptingTest(
              // clang-format off
                            "local _vertices = VertexBuffer()\n"
                            "_vertices:add(Vector.xy(0,0),Vector.xy(1,0),Vector.xy(1,1))\n"
                            "local _uvs = VertexBuffer()\n"
                            "_uvs:add(Vector.xy(0,0))\n"
                            "_uvs:add(Vector.xy(1,0))\n"
                            "_uvs:add(Vector.xy(1,1))\n"
                            "local indices = TriangleBuffer()\n"
                            "indices:add(0, 1, 2)\n"
                            "return indices"
              // clang-format on
              )
              .state(),
          -1) == ScriptedTriangleBuffer::luaTag);
}

TEST_CASE("ImageSampler can be created", "[scripting]")
{
  CHECK(
      lua_userdatatag(
          ScriptingTest(
              // clang-format off
                            "return ImageSampler('clamp', 'mirror', 'nearest')"
              // clang-format on
              )
              .state(),
          -1) == ScriptedImageSampler::luaTag);
}
