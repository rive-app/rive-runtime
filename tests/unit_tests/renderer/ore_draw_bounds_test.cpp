/*
 * Copyright 2026 Rive
 *
 * A script's draw is checked against the buffers its pipeline reads before a
 * device sees it.
 */

#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_draw_bindings.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include <catch.hpp>
#include <string>

using namespace rive;
using namespace rive::ore;

namespace
{
class LayoutPipeline : public Pipeline
{
public:
  explicit LayoutPipeline(const PipelineDesc& desc) : Pipeline(desc) {}
};

bool contains(const std::string& text, const char* part)
{
  return text.find(part) != std::string::npos;
}

// A pipeline reading 12 byte vertices from slot 0 and 4 byte instances from
// slot 1, with 8 vertices and 3 instances set.
struct Bounds
{
  ore::cmd::DeferredOreContext recorder{nullptr};
  VertexAttribute position{0, 0, VertexFormat::float3};
  VertexAttribute tint{0, 1, VertexFormat::unorm8x4};
  VertexBufferLayout layouts[2] = {
      {12, VertexStepMode::vertex, &position, 1},
      {4, VertexStepMode::instance, &tint, 1}};
  rcp<Buffer> vertices = buffer(BufferUsage::vertex, 8 * 12);
  rcp<Buffer> instances = buffer(BufferUsage::vertex, 3 * 4);
  DrawBindings bindings;
  std::string error;

  Bounds() { setLayouts(2); }

  void setLayouts(uint32_t count)
  {
    PipelineDesc desc{};
    desc.vertexBuffers = layouts;
    desc.vertexBufferCount = count;
    bindings.setPipeline(make_rcp<LayoutPipeline>(desc).get());
    bindings.setVertexBuffer(0, vertices.get(), 0);
    bindings.setVertexBuffer(1, instances.get(), 0);
  }

  rcp<Buffer> buffer(BufferUsage usage, uint32_t size)
  {
    BufferDesc desc{};
    desc.usage = usage;
    desc.size = size;
    return recorder.makeBuffer(desc);
  }

  // Sets an index buffer of `count` 16 bit indices, the given ones first.
  rcp<IndexBounds> setIndices(
      uint32_t count,
      std::initializer_list<uint16_t> indices)
  {
    BufferDesc desc{};
    desc.usage = BufferUsage::index;
    desc.size = count * 2;
    rcp<IndexBounds> bounds;
    rcp<BufferData> arguments;
    m_indices = makeScriptBuffer(recorder, desc, true, &bounds, &arguments);
    bounds->write(
        indices.begin(),
        static_cast<uint32_t>(indices.size() * 2),
        0);
    bindings
        .setIndexBuffer(m_indices.get(), bounds.get(), IndexFormat::uint16, 0);
    return bounds;
  }

  bool draws(uint32_t count, uint32_t instanceCount, uint32_t first = 0)
  {
    return bindings.boundsDraw(count, instanceCount, first, 0, &error);
  }

  // `reach` is whether the indices' vertices are bounded too, as where the
  // device does not bound them itself.
  bool drawsIndexed(
      uint32_t count,
      uint32_t first = 0,
      int32_t baseVertex = 0,
      bool reach = true)
  {
    return bindings
        .boundsDrawIndexed(count, 1, first, baseVertex, 0, reach, &error);
  }

  rcp<Buffer> m_indices;
};

// Counts the index buffers set on it.
class IndexedPass : public RenderPass
{
public:
  uint32_t indexBuffersSet = 0;

  void setPipeline(Pipeline*) override {}
  void setVertexBuffer(uint32_t, Buffer*, uint32_t) override {}
  void setIndexBuffer(Buffer*, IndexFormat, uint32_t) override
  {
    indexBuffersSet++;
  }
  void setBindGroup(uint32_t, BindGroup*, const uint32_t*, uint32_t) override {}
  void setViewport(float, float, float, float, float, float) override {}
  void setScissorRect(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void setStencilReference(uint32_t) override {}
  void setBlendColor(float, float, float, float) override {}
  void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void drawIndexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
  void finish() override { m_finished = true; }
};
} // namespace

TEST_CASE("a draw reads no further than its vertex buffers hold", "[ore]")
{
  Bounds bounds;
  CHECK(bounds.draws(8, 3));
  CHECK(bounds.draws(6, 3, 2));
  // Nothing is read by a draw of nothing.
  CHECK(bounds.draws(0, 100));
  CHECK(bounds.draws(100, 0));

  CHECK(!bounds.draws(9, 3));
  CHECK(contains(
      bounds.error,
      "reads 9 vertices of vertex buffer slot 0, which holds 8"));
  CHECK(!bounds.draws(7, 3, 2));
  CHECK(!bounds.draws(8, 4));
  CHECK(contains(
      bounds.error,
      "reads 4 instances of vertex buffer slot 1, which holds 3"));
  // A first vertex and a count that wrap 32 bits when added.
  CHECK(!bounds.draws(2, 1, UINT32_MAX));
  CHECK(!bounds.bindings.boundsDraw(1, 1, 0, 3, &bounds.error));

  // A buffer set from an offset holds what follows it.
  bounds.bindings.setVertexBuffer(0, bounds.vertices.get(), 12);
  CHECK(bounds.draws(7, 3));
  CHECK(!bounds.draws(8, 3));
  bounds.bindings.setVertexBuffer(0, bounds.vertices.get(), 97);
  CHECK(!bounds.draws(1, 1));

  bounds.bindings.setVertexBuffer(0, nullptr, 0);
  CHECK(!bounds.draws(1, 1));
  CHECK(contains(
      bounds.error,
      "the pipeline reads vertex buffer slot 0 and none is set"));
}

TEST_CASE(
    "a vertex layout's stride and reach size what a buffer holds",
    "[ore]")
{
  Bounds bounds;
  // An attribute past the stride reads further on the last vertex.
  bounds.position.offset = 4;
  bounds.setLayouts(2);
  CHECK(bounds.draws(7, 1));
  CHECK(!bounds.draws(8, 1));

  // GL reads a stride of 0 as vertices packed tight, so that many are held.
  bounds.position.offset = 0;
  bounds.layouts[0].stride = 0;
  bounds.setLayouts(2);
  CHECK(bounds.draws(8, 1));
  CHECK(!bounds.draws(9, 1));
  bounds.bindings.setVertexBuffer(0, bounds.vertices.get(), 90);
  CHECK(!bounds.draws(1, 1));
  // With two attributes, a backend that strides by their span holds fewest.
  const VertexAttribute both[2] = {
      {0, 0, VertexFormat::float3},
      {12, 1, VertexFormat::unorm8x4}};
  bounds.layouts[0].attributes = both;
  bounds.layouts[0].attributeCount = 2;
  bounds.setLayouts(1);
  CHECK(bounds.draws(6, 1));
  CHECK(!bounds.draws(7, 1));
  bounds.layouts[0].attributes = &bounds.position;

  // A slot the layout reads nothing from bounds nothing.
  bounds.layouts[0].attributeCount = 0;
  bounds.setLayouts(2);
  bounds.bindings.setVertexBuffer(0, nullptr, 0);
  CHECK(bounds.draws(UINT32_MAX, 3));

  // Nor does a slot past the pipeline's layouts.
  bounds.setLayouts(1);
  bounds.bindings.setVertexBuffer(1, nullptr, 0);
  CHECK(bounds.draws(1, UINT32_MAX));
}

TEST_CASE(
    "an indexed draw reads no further than its index buffer holds",
    "[ore]")
{
  Bounds bounds;
  CHECK(!bounds.drawsIndexed(3));
  CHECK(contains(bounds.error, "no index buffer is set"));

  bounds.setIndices(6, {0, 1, 2, 2, 1, 3});
  CHECK(bounds.drawsIndexed(6));
  CHECK(bounds.drawsIndexed(3, 3));
  CHECK(bounds.drawsIndexed(0, 100));
  CHECK(!bounds.drawsIndexed(7));
  CHECK(contains(
      bounds.error,
      "reads up to index 7 of an index buffer that holds 6"));
  CHECK(!bounds.drawsIndexed(3, 4));
  CHECK(!bounds.drawsIndexed(2, UINT32_MAX));

  // From an offset, and as 32 bit indices, the same bytes hold fewer.
  bounds.bindings
      .setIndexBuffer(bounds.m_indices.get(), nullptr, IndexFormat::uint16, 4);
  CHECK(!bounds.drawsIndexed(5));
  bounds.bindings
      .setIndexBuffer(bounds.m_indices.get(), nullptr, IndexFormat::uint32, 0);
  CHECK(!bounds.drawsIndexed(4));

  // Its instances are bounded as a plain draw's are, and all of it where
  // the device bounds the vertices its indices reach.
  bounds.setIndices(6, {0, 1, 2, 2, 1, 3});
  CHECK(
      !bounds.bindings.boundsDrawIndexed(6, 4, 0, 0, 0, false, &bounds.error));
  CHECK(contains(bounds.error, "reads 4 instances"));
  CHECK(!bounds.drawsIndexed(7, 0, 0, false));
}

TEST_CASE(
    "every index of an index buffer names a vertex a buffer holds",
    "[ore]")
{
  Bounds bounds;
  bounds.setIndices(6, {0, 1, 2, 2, 1, 7});
  CHECK(bounds.drawsIndexed(6));
  // A base vertex moves every index.
  CHECK(!bounds.drawsIndexed(6, 0, 1));
  CHECK(contains(
      bounds.error,
      "indices reach vertex 8 of vertex buffer slot 0, which holds 8"));
  CHECK(!bounds.drawsIndexed(6, 0, -1));
  CHECK(contains(
      bounds.error,
      "baseVertex=-1 takes index 0 of the index buffer below the first vertex"));
  // Whichever indices a draw reads, the buffer's highest bounds it.
  CHECK(!bounds.drawsIndexed(3, 0, 1));

  // Where the device bounds them itself, only the counts are checked.
  CHECK(bounds.drawsIndexed(6, 0, 1, false));

  // Indices nothing has written cannot be drawn.
  bounds.setIndices(4, {0, 1});
  CHECK(bounds.drawsIndexed(2));
  CHECK(!bounds.drawsIndexed(3));
  CHECK(contains(bounds.error, "reads indices nothing has written"));
  CHECK(bounds.drawsIndexed(3, 0, 0, false));

  // The highest 16 bit index is a vertex like any other.
  bounds.setIndices(2, {0, 0xffff});
  CHECK(!bounds.drawsIndexed(2));

  // Indices nothing bounded reach anywhere.
  bounds.bindings
      .setIndexBuffer(bounds.m_indices.get(), nullptr, IndexFormat::uint16, 0);
  CHECK(!bounds.drawsIndexed(1));
  CHECK(contains(bounds.error, "contents are not known"));
  CHECK(bounds.drawsIndexed(1, 0, 0, false));

  // With no vertex stepped buffer to reach, any index does.
  bounds.setIndices(2, {0, 0xffff});
  bounds.layouts[0].stepMode = VertexStepMode::instance;
  bounds.setLayouts(2);
  CHECK(bounds.drawsIndexed(2));
}

TEST_CASE("32 bit indices are bounded as 16 bit ones are", "[ore]")
{
  Bounds bounds;
  BufferDesc desc{};
  desc.usage = BufferUsage::index;
  desc.size = 12;
  const uint32_t indices[3] = {3, 7, 5};
  desc.data = indices;
  rcp<IndexBounds> held;
  rcp<BufferData> arguments;
  rcp<Buffer>
      buffer = makeScriptBuffer(bounds.recorder, desc, true, &held, &arguments);
  bounds.bindings
      .setIndexBuffer(buffer.get(), held.get(), IndexFormat::uint32, 0);
  CHECK(bounds.drawsIndexed(3));
  CHECK(!bounds.drawsIndexed(3, 0, 1));
  CHECK(bounds.drawsIndexed(3, 0, -3));
  CHECK(!bounds.drawsIndexed(3, 0, -4));
  // The same bytes read as 16 bit indices: each index and the zero above it.
  CHECK(held->reach(IndexFormat::uint16).lowest == 0);
  CHECK(held->reach(IndexFormat::uint16).highest == 7);
}

TEST_CASE("index bounds follow what a script writes", "[ore]")
{
  IndexBounds bounds(8, true);
  CHECK(!bounds.written(0, 2));
  CHECK(bounds.written(4, 4));

  // A write of part of the buffer can only widen them.
  const uint16_t five = 5;
  const uint16_t one = 1;
  uint64_t version = bounds.version();
  CHECK(bounds.write(&five, 2, 4));
  CHECK(bounds.version() != version);
  CHECK(bounds.reach(IndexFormat::uint16).highest == 5);
  CHECK(bounds.write(&one, 2, 4));
  CHECK(bounds.reach(IndexFormat::uint16).highest == 5);
  CHECK(bounds.reach(IndexFormat::uint16).lowest == 1);
  // Only what was written is known.
  CHECK(bounds.written(4, 6));
  CHECK(!bounds.written(2, 6));
  CHECK(!bounds.written(4, 8));
  CHECK(bounds.write(&one, 2, 0));
  CHECK(!bounds.written(0, 6));
  CHECK(bounds.write(&one, 2, 2));
  CHECK(bounds.written(0, 6));

  // A write of all of it leaves nothing older.
  const uint16_t all[4] = {3, 4, 6, 3};
  CHECK(bounds.write(all, 8, 0));
  CHECK(bounds.written(0, 8));
  CHECK(bounds.reach(IndexFormat::uint16).lowest == 3);
  CHECK(bounds.reach(IndexFormat::uint16).highest == 6);
  CHECK(bounds.reach(IndexFormat::uint32).lowest == 0x00030006u);
  CHECK(bounds.reach(IndexFormat::uint32).highest == 0x00040003u);

  // Part of an index leaves it any value, of the width it splits.
  CHECK(bounds.write(&one, 2, 2));
  CHECK(bounds.reach(IndexFormat::uint16).lowest == 1);
  CHECK(bounds.reach(IndexFormat::uint16).highest == 6);
  CHECK(bounds.reach(IndexFormat::uint32).highest == UINT32_MAX);
  const uint8_t byte = 0;
  CHECK(bounds.write(&byte, 1, 1));
  CHECK(bounds.reach(IndexFormat::uint16).highest == 0xffff);
  CHECK(bounds.write(all, 8, 0));
  CHECK(bounds.reach(IndexFormat::uint16).highest == 6);
  CHECK(bounds.reach(IndexFormat::uint32).highest == 0x00040003u);

  // A write past the end changes nothing.
  version = bounds.version();
  CHECK(bounds.write(&five, 2, 7));
  CHECK(bounds.version() == version);

  // The bytes past the last whole index are no index.
  IndexBounds odd(6, true);
  const uint16_t three[3] = {1, 2, 9};
  CHECK(odd.write(three, 6, 0));
  CHECK(odd.reach(IndexFormat::uint16).highest == 9);
  CHECK(odd.reach(IndexFormat::uint32).highest == 0x00020001u);

  // Ranges past the most it follows count as not written until they join.
  IndexBounds sparse(1024, true);
  for (uint32_t range = 0; range < 65; ++range)
    CHECK(sparse.write(&one, 2, range * 4));
  CHECK(sparse.written(63 * 4, 63 * 4 + 2));
  CHECK(!sparse.written(64 * 4, 64 * 4 + 2));
  CHECK(sparse.reach(IndexFormat::uint16).highest == 1);
  const uint16_t whole[512] = {};
  CHECK(sparse.write(whole, sizeof(whole), 0));
  CHECK(sparse.written(0, 1024));

  // One whose device bounds its draws only counts its writes.
  IndexBounds counted(8, false);
  version = counted.version();
  CHECK(counted.write(all, 8, 0));
  CHECK(counted.version() != version);
  CHECK(!counted.written(0, 8));
}

TEST_CASE("indices stay within what an open pass's draws tolerate", "[ore]")
{
  Bounds bounds;
  rcp<IndexBounds> held = bounds.setIndices(6, {0, 1, 2, 2, 1, 7});
  const uint16_t past = 8;
  const uint16_t inside = 5;

  // Nothing is held until a draw is bounded by them.
  CHECK(held->write(&past, 2, 0));
  CHECK(!bounds.drawsIndexed(3));
  const uint16_t all[6] = {0, 1, 2, 2, 1, 7};
  CHECK(held->write(all, 12, 0));
  REQUIRE(bounds.drawsIndexed(3, 0, 0, false));
  CHECK(held->write(&past, 2, 0));
  CHECK(held->write(all, 12, 0));

  // Once one is, every index stays a vertex its draws can reach.
  REQUIRE(bounds.drawsIndexed(3));
  const uint64_t version = held->version();
  CHECK(!held->write(&past, 2, 10));
  CHECK(held->version() == version);
  CHECK(held->reach(IndexFormat::uint16).highest == 7);
  CHECK(held->write(&inside, 2, 10));
  // One byte that could take an index out is refused like the index.
  const uint8_t high = 0x80;
  CHECK(!held->write(&high, 1, 5));
  // A write that splits only 32 bit indices is no matter to 16 bit draws.
  CHECK(held->write(&inside, 2, 2));

  // A base vertex narrows what the indices may be.
  Bounds based;
  held = based.setIndices(3, {3, 4, 5});
  REQUIRE(based.drawsIndexed(3, 0, -3));
  const uint16_t below = 2;
  const uint16_t top = 10;
  const uint16_t over = 11;
  CHECK(!held->write(&below, 2, 0));
  CHECK(held->write(&top, 2, 0));
  CHECK(!held->write(&over, 2, 0));

  // What a shader's arguments were checked against cannot widen.
  Bounds indirect;
  held = indirect.setIndices(3, {3, 4, 5});
  const DrawLimits limits = indirect.bindings.indirectLimits(true);
  CHECK(limits.lowest == 3);
  CHECK(limits.highest == 5);
  const uint16_t six = 6;
  const uint16_t four = 4;
  CHECK(!held->write(&below, 2, 0));
  CHECK(!held->write(&six, 2, 4));
  CHECK(held->write(&four, 2, 0));
}

TEST_CASE("a finished pass lets go of the indices it drew from", "[ore]")
{
  const uint16_t past = 8;
  const uint16_t zero = 0;
  rcp<IndexBounds> held;
  {
    Bounds bounds;
    held = bounds.setIndices(3, {0, 1, 2});
    REQUIRE(bounds.drawsIndexed(3));
    CHECK(!held->write(&past, 2, 0));
    bounds.bindings.clear();
    CHECK(held->write(&past, 2, 0));

    // A cleared pass starts over, and holds again when it draws.
    const uint16_t all[3] = {0, 1, 2};
    CHECK(held->write(all, 6, 0));
    bounds.setLayouts(2);
    bounds.bindings.setIndexBuffer(
        bounds.m_indices.get(),
        held.get(),
        IndexFormat::uint16,
        0);
    REQUIRE(bounds.drawsIndexed(3));
    CHECK(!held->write(&past, 2, 0));
  }
  // So does one destroyed.
  CHECK(held->write(&past, 2, 0));

  // And one whose pass finished without it hearing.
  Bounds bounds;
  IndexedPass pass;
  bounds.bindings.setPass(&pass);
  held = bounds.setIndices(3, {0, 1, 2});
  REQUIRE(bounds.drawsIndexed(3));
  CHECK(!held->write(&past, 2, 0));
  pass.finish();
  CHECK(held->write(&past, 2, 0));
  CHECK(held->write(&zero, 2, 0));
}

TEST_CASE("a shader's draw arguments are held to what is set", "[ore]")
{
  Bounds bounds;
  DrawLimits plain = bounds.bindings.indirectLimits(false);
  CHECK(plain.indexed == 0);
  CHECK(plain.held == 8);
  CHECK(plain.instances == 3);

  // With no index buffer an indexed draw may read no index.
  CHECK(bounds.bindings.indirectLimits(true).held == 0);

  // Every index of the buffer bounds the draw, whichever it goes on to read.
  bounds.setIndices(6, {4, 1, 2, 2, 1, 7});
  DrawLimits indexed = bounds.bindings.indirectLimits(true);
  CHECK(indexed.indexed == 1);
  CHECK(indexed.held == 6);
  CHECK(indexed.instances == 3);
  CHECK(indexed.lowest == 1);
  CHECK(indexed.highest == 7);
  CHECK(indexed.vertices == 8);

  // Indices nothing bounded reach anywhere.
  bounds.bindings
      .setIndexBuffer(bounds.m_indices.get(), nullptr, IndexFormat::uint16, 0);
  CHECK(bounds.bindings.indirectLimits(true).highest == UINT32_MAX);

  // Only the indices written in one run from the offset may be read.
  rcp<IndexBounds> partly = bounds.setIndices(6, {4, 1, 2});
  const uint16_t five = 5;
  CHECK(partly->write(&five, 2, 8));
  indexed = bounds.bindings.indirectLimits(true);
  CHECK(indexed.held == 3);
  CHECK(indexed.lowest == 1);
  CHECK(indexed.highest == 5);
  bounds.bindings.setIndexBuffer(
      bounds.m_indices.get(),
      partly.get(),
      IndexFormat::uint16,
      6);
  CHECK(bounds.bindings.indirectLimits(true).held == 0);

  // With none written nothing is read, and nothing is held for it.
  rcp<IndexBounds> bare = bounds.setIndices(4, {});
  indexed = bounds.bindings.indirectLimits(true);
  CHECK(indexed.held == 0);
  CHECK(indexed.highest == UINT32_MAX);
  const uint16_t far = 900;
  CHECK(bare->write(&far, 2, 0));

  // With no vertex stepped buffer to reach, only being written bounds them.
  bounds.layouts[0].stepMode = VertexStepMode::instance;
  bounds.setLayouts(2);
  indexed = bounds.bindings.indirectLimits(true);
  CHECK(indexed.vertices == DrawLimits::kUnbounded);
  CHECK(indexed.held == 1);
  CHECK(bounds.drawsIndexed(1));
  CHECK(!bounds.drawsIndexed(2));
  CHECK(contains(bounds.error, "reads indices nothing has written"));
  CHECK(bounds.bindings.indirectLimits(false).held == DrawLimits::kUnbounded);
}

TEST_CASE(
    "draws are bounded where authored and where the device does not",
    "[ore]")
{
  using namespace rive::ore::cmd;
  // A device not yet known may be one that does not.
  DeferredOreContext unknown(nullptr);
  CHECK(boundsScriptDraws(unknown, false));
  ReplayCaps caps;
  caps.featuresKnown = true;
  DeferredOreContext open(caps);
  CHECK(boundsScriptDraws(open, false));
  caps.features.boundsDraws = true;
  DeferredOreContext bounding(caps);
  CHECK(!boundsScriptDraws(bounding, false));
  // An author sees the error whatever the editor's device.
  CHECK(boundsScriptDraws(bounding, true));
}

TEST_CASE("a script's buffer keeps only what bounds its draws", "[ore]")
{
  using namespace rive::ore::cmd;
  DeferredOreContext recorder(nullptr);
  auto updates = [&]() {
    size_t count = 0;
    OreCommandReader reader(
        recorder.stream().commandBytes(),
        recorder.stream().blobBytes());
    CommandType type;
    while (reader.next(type))
    {
      count += type == CommandType::bufferUpdate;
      reader.skip(orePayloadSizeOf(type));
    }
    return count;
  };
  rcp<IndexBounds> indices;
  rcp<BufferData> arguments;
  BufferDesc desc{};
  desc.size = 16;

  // A vertex buffer, and one a shader can write, keep nothing.
  desc.usage = BufferUsage::vertex;
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  desc.usage = BufferUsage::storage;
  desc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  CHECK(indices == nullptr);
  CHECK(arguments == nullptr);
  CHECK(updates() == 0);

  // An index buffer keeps its bounds, with nothing written until it is.
  desc.usage = BufferUsage::index;
  desc.extraUsage = 0;
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  REQUIRE(indices != nullptr);
  CHECK(arguments == nullptr);
  CHECK(indices->bounded());
  CHECK(!indices->written(0, 16));
  const uint16_t given[8] = {4, 3, 2, 1, 4, 3, 2, 9};
  desc.data = given;
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  CHECK(indices->written(0, 16));
  CHECK(indices->reach(IndexFormat::uint16).lowest == 1);
  CHECK(indices->reach(IndexFormat::uint16).highest == 9);

  // Arguments no shader writes are kept whole, as zeros when given none.
  indices = nullptr;
  desc.usage = BufferUsage::indirect;
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  REQUIRE(arguments != nullptr);
  CHECK(indices == nullptr);
  CHECK(memcmp(arguments->bytes(), given, sizeof(given)) == 0);
  desc.data = nullptr;
  REQUIRE(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) != nullptr);
  const uint8_t zeros[16] = {};
  CHECK(memcmp(arguments->bytes(), zeros, sizeof(zeros)) == 0);
  desc.size = BufferData::kMaxSize + 4;
  arguments = nullptr;
  recorder.clearLastError();
  CHECK(
      makeScriptBuffer(recorder, desc, true, &indices, &arguments) == nullptr);
  CHECK(arguments == nullptr);
  CHECK(contains(recorder.lastError(), "holds at most"));
  // No buffer is given bytes the script did not.
  CHECK(updates() == 0);

  // Where the device bounds draws itself, an index buffer's writes are only
  // counted and arguments are not kept.
  desc.size = 16;
  desc.usage = BufferUsage::index;
  REQUIRE(
      makeScriptBuffer(recorder, desc, false, &indices, &arguments) != nullptr);
  REQUIRE(indices != nullptr);
  CHECK(!indices->bounded());
  desc.usage = BufferUsage::indirect;
  REQUIRE(
      makeScriptBuffer(recorder, desc, false, &indices, &arguments) != nullptr);
  CHECK(arguments == nullptr);
}

TEST_CASE("an index buffer written since it was set is set again", "[ore]")
{
  Bounds bounds;
  rcp<IndexBounds> data = bounds.setIndices(3, {0, 1, 2});
  IndexedPass pass;
  bounds.bindings.refreshIndexBuffer(pass);
  CHECK(pass.indexBuffersSet == 0);

  const uint16_t index = 3;
  data->write(&index, 2, 0);
  bounds.bindings.refreshIndexBuffer(pass);
  bounds.bindings.refreshIndexBuffer(pass);
  CHECK(pass.indexBuffersSet == 1);
}

static std::vector<ore::cmd::CommandType> typesOf(
    const ore::cmd::OreCommandBuffer& stream)
{
  using namespace rive::ore::cmd;
  std::vector<CommandType> types;
  OreCommandReader reader(stream.commandBytes(), stream.blobBytes());
  CommandType type;
  while (reader.next(type))
  {
    types.push_back(type);
    reader.skip(orePayloadSizeOf(type));
  }
  return types;
}

TEST_CASE(
    "a shader's draw arguments are checked ahead of the pass that draws",
    "[ore]")
{
  using namespace rive::ore::cmd;
  // The kernel is made for the target the recording will replay on.
  ReplayCaps caps;
  caps.shaderTarget = ShaderTarget::wgsl;
  DeferredOreContext recorder(caps);
  BufferDesc desc{};
  desc.usage = BufferUsage::storage;
  desc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  desc.size = 40;
  rcp<Buffer> args = recorder.makeBuffer(desc);
  REQUIRE(args != nullptr);
  const DrawLimits limits;

  auto positionsOf = [](const std::vector<CommandType>& types,
                        CommandType type) {
    std::vector<size_t> positions;
    for (size_t i = 0; i < types.size(); ++i)
    {
      if (types[i] == type)
        positions.push_back(i);
    }
    return positions;
  };

  for (int frame = 0; frame < 2; ++frame)
  {
    INFO("frame " << frame);
    auto pass = recorder.beginRenderPass({});
    recorder.clearLastError();
    const IndirectDrawBounds::Checked first = recorder.boundIndirectDraw(
        pass.get(),
        args.get(),
        20,
        limits);
    INFO(recorder.lastError());
    REQUIRE(first.buffer != nullptr);
    // The draw reads a place of its own, not what the shader wrote.
    CHECK(first.buffer != args.get());
    CHECK(first.offset == 0);
    pass->drawIndirect(first.buffer, first.offset);
    const IndirectDrawBounds::Checked second = recorder.boundIndirectDraw(
        pass.get(),
        args.get(),
        0,
        limits);
    CHECK(second.buffer == first.buffer);
    CHECK(second.offset == 20);
    pass->drawIndirect(second.buffer, second.offset);

    // The pass still holds the buffer's updates back.
    const uint32_t word = 1;
    recorder.clearLastError();
    args->update(&word, sizeof(word), 0);
    CHECK(contains(recorder.lastError(), "while a pass that binds it is open"));

    // A pass begun inside, after the draws, still runs before the check, as
    // one that writes the arguments must, whether it finished itself or the
    // render pass finished it.
    auto inside = recorder.beginComputePass({});
    REQUIRE(inside != nullptr);
    if (frame == 0)
      inside->finish();
    pass->finish();
    CHECK(inside->isFinished());

    const std::vector<CommandType> types = typesOf(recorder.stream());
    const auto computes = positionsOf(types, CommandType::beginComputePass);
    const auto dispatches = positionsOf(types, CommandType::dispatchWorkgroups);
    const auto renders = positionsOf(types, CommandType::beginRenderPass);
    const auto draws = positionsOf(types, CommandType::drawIndirect);
    REQUIRE(computes.size() == 2);
    REQUIRE(dispatches.size() == 2);
    REQUIRE(renders.size() == 1);
    REQUIRE(draws.size() == 2);
    // The script's pass, the kernel's with a dispatch for each draw, then
    // the draws.
    CHECK(computes[0] < computes[1]);
    CHECK(computes[1] < dispatches[0]);
    CHECK(dispatches[1] < renders[0]);
    CHECK(renders[0] < draws[0]);
    // The places are zeroed ahead of the kernel, so a kernel a device drops
    // leaves a draw of nothing.
    const auto updates = positionsOf(types, CommandType::bufferUpdate);
    REQUIRE(!updates.empty());
    CHECK(updates[0] < computes[1]);
    recorder.resetFrame();
  }
}

TEST_CASE("a pass draws from buffers made for it, inside them", "[ore]")
{
  Bounds bounds;
  std::string error;
  rcp<Buffer> indices = bounds.buffer(BufferUsage::index, 8);
  CHECK(
      validateGeometryBuffer(indices.get(), BufferUsage::index, 8, 2, &error));
  CHECK(!validateGeometryBuffer(
      indices.get(),
      BufferUsage::vertex,
      0,
      1,
      &error));
  CHECK(contains(error, "not made with vertex usage"));
  CHECK(!validateGeometryBuffer(
      bounds.vertices.get(),
      BufferUsage::index,
      0,
      2,
      &error));
  CHECK(contains(error, "not made with index usage"));
  CHECK(!validateGeometryBuffer(
      indices.get(),
      BufferUsage::index,
      10,
      2,
      &error));
  CHECK(contains(error, "offset 10 is past the buffer's 8 bytes"));
  CHECK(
      !validateGeometryBuffer(indices.get(), BufferUsage::index, 2, 4, &error));
  CHECK(contains(error, "offset 2 is not a multiple of 4"));
}

TEST_CASE(
    "a pass keeps its buffer updates between its draws around a nested pass",
    "[ore]")
{
  using namespace rive::ore::cmd;
  using Types = std::vector<CommandType>;
  ReplayCaps caps;
  caps.shaderTarget = ShaderTarget::wgsl;
  DeferredOreContext recorder(caps);
  BufferDesc desc{};
  desc.usage = BufferUsage::uniform;
  desc.size = 16;
  rcp<Buffer> tint = recorder.makeBuffer(desc);
  rcp<Buffer> shade = recorder.makeBuffer(desc);
  rcp<Buffer> spare = recorder.makeBuffer(desc);
  desc.usage = BufferUsage::vertex;
  rcp<Buffer> corners = recorder.makeBuffer(desc);
  desc.usage = BufferUsage::storage;
  desc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  desc.size = 40;
  rcp<Buffer> args = recorder.makeBuffer(desc);
  REQUIRE(args != nullptr);
  recorder.resetFrame();
  const uint32_t word[4] = {};

  // The pass's own commands of a frame, from its first update on.
  auto recorded = [&]() {
    Types types = typesOf(recorder.stream());
    recorder.resetFrame();
    Types own;
    for (CommandType type : types)
    {
      if (type == CommandType::bufferUpdate || isPassCommand(type))
        own.push_back(type);
    }
    return own;
  };
  const Types kTwoDraws = {
      CommandType::beginRenderPass,
      CommandType::bufferUpdate,
      CommandType::draw,
      CommandType::bufferUpdate,
      CommandType::draw,
      CommandType::finish};
  auto drawTwice = [&](RenderPass& pass) {
    tint->update(word, sizeof(word), 0);
    pass.draw(3);
    tint->update(word, sizeof(word), 0);
    pass.draw(3);
  };

  SECTION("that reads none of them")
  {
    auto pass = recorder.beginRenderPass({});
    drawTwice(*pass);
    auto inside = recorder.beginComputePass({});
    REQUIRE(inside != nullptr);
    inside->finish();
    pass->finish();
    Types expected = {CommandType::beginComputePass, CommandType::finish};
    expected.insert(expected.end(), kTwoDraws.begin(), kTwoDraws.end());
    CHECK(recorded() == expected);
  }
  SECTION("that checks a shader's draw arguments")
  {
    auto pass = recorder.beginRenderPass({});
    drawTwice(*pass);
    const IndirectDrawBounds::Checked checked = recorder.boundIndirectDraw(
        pass.get(),
        args.get(),
        0,
        DrawLimits());
    REQUIRE(checked.buffer != nullptr);
    pass->drawIndirect(checked.buffer, checked.offset);
    pass->finish();
    const Types own = recorded();
    // The kernel's pass, with its own updates, then the script's as called.
    const auto begin = std::find(
        own.begin(),
        own.end(),
        CommandType::beginRenderPass);
    REQUIRE(own.end() - begin == 7);
    CHECK(std::equal(kTwoDraws.begin(), kTwoDraws.end() - 1, begin));
    CHECK(begin[5] == CommandType::drawIndirect);
  }
  SECTION("and gives the nested pass the updates of what it reads")
  {
    auto pass = recorder.beginRenderPass({});
    corners->update(word, sizeof(word), 0);
    drawTwice(*pass);
    auto inside = recorder.beginRenderPass({});
    inside->setVertexBuffer(0, corners.get());
    inside->draw(3);
    inside->finish();
    // One made after the nested pass stays where it was called.
    corners->update(word, sizeof(word), 0);
    pass->draw(3);
    pass->finish();
    Types expected = {
        CommandType::bufferUpdate,
        CommandType::beginRenderPass,
        CommandType::setVertexBuffer,
        CommandType::draw,
        CommandType::finish};
    expected.insert(expected.end(), kTwoDraws.begin(), kTwoDraws.end() - 1);
    expected.insert(
        expected.end(),
        {CommandType::bufferUpdate, CommandType::draw, CommandType::finish});
    CHECK(recorded() == expected);
  }
  SECTION("and those of a uniform buffer it binds in a group")
  {
    const BindGroupDesc::UBOEntry uniforms[] = {{0, shade.get(), 0, 16}};
    BindGroupDesc groupDesc;
    groupDesc.ubos = uniforms;
    groupDesc.uboCount = 1;
    rcp<BindGroup> group = recorder.makeBindGroup(groupDesc);
    INFO(recorder.lastError());
    REQUIRE(group != nullptr);
    recorder.resetFrame();
    auto pass = recorder.beginRenderPass({});
    shade->update(word, sizeof(word), 0);
    drawTwice(*pass);
    auto inside = recorder.beginRenderPass({});
    inside->setBindGroup(0, group.get());
    inside->finish();
    pass->finish();
    Types expected = {
        CommandType::bufferUpdate,
        CommandType::beginRenderPass,
        CommandType::setBindGroup,
        CommandType::finish};
    expected.insert(expected.end(), kTwoDraws.begin(), kTwoDraws.end());
    CHECK(recorded() == expected);
  }
  SECTION("and no destroy lands in it, whose handle a make could retake")
  {
    auto pass = recorder.beginRenderPass({});
    spare = nullptr;
    recorder.drainPendingDestroys();
    pass->finish();
    Types types = typesOf(recorder.stream());
    CHECK(
        std::count(types.begin(), types.end(), CommandType::destroyResource) ==
        0);
    recorder.drainPendingDestroys();
    types = typesOf(recorder.stream());
    CHECK(
        std::count(types.begin(), types.end(), CommandType::destroyResource) ==
        1);
  }
  SECTION("and its own updates of a buffer follow the earlier ones")
  {
    auto pass = recorder.beginRenderPass({});
    drawTwice(*pass);
    auto inside = recorder.beginRenderPass({});
    tint->update(word, sizeof(word), 0);
    inside->finish();
    pass->finish();
    const Types expected = {
        CommandType::bufferUpdate,
        CommandType::bufferUpdate,
        CommandType::beginRenderPass,
        CommandType::bufferUpdate,
        CommandType::finish,
        CommandType::beginRenderPass,
        CommandType::draw,
        CommandType::draw,
        CommandType::finish};
    CHECK(recorded() == expected);
  }
  SECTION("through a pass between them")
  {
    auto pass = recorder.beginRenderPass({});
    corners->update(word, sizeof(word), 0);
    drawTwice(*pass);
    auto middle = recorder.beginRenderPass({});
    auto inside = recorder.beginRenderPass({});
    inside->setVertexBuffer(0, corners.get());
    inside->finish();
    middle->finish();
    pass->finish();
    Types expected = {
        CommandType::bufferUpdate,
        CommandType::beginRenderPass,
        CommandType::setVertexBuffer,
        CommandType::finish,
        CommandType::beginRenderPass,
        CommandType::finish};
    expected.insert(expected.end(), kTwoDraws.begin(), kTwoDraws.end());
    CHECK(recorded() == expected);
  }
}
