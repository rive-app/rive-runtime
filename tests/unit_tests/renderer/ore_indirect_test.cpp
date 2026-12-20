/*
 * Copyright 2026 Rive
 *
 * Indirect draws: which buffers may hold their arguments, what is checked
 * before a device sees one, and that a recorded one replays as it was made.
 */

#include "rive/renderer/ore/cmd/ore_command_silver.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_draw_bindings.hpp"
#include <catch.hpp>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::ore;

namespace
{
class ArgsBuffer : public Buffer
{
public:
  explicit ArgsBuffer(const BufferDesc& desc) : Buffer(desc.size, desc.usage)
  {
    m_usages |= desc.extraUsage;
  }
  void update(const void*, uint32_t, uint32_t) override {}
};

// A device with indirect draws whose passes log the ones they are given.
class IndirectDevice : public Context
{
public:
  IndirectDevice() : Context(nullptr)
  {
    m_features.storageBuffers = true;
    m_features.indirectDraw = true;
  }

  Features& editableFeatures() { return m_features; }

  struct Drawn
  {
    Buffer* args;
    uint32_t offset;
    bool indexed;
  };
  std::vector<Drawn> drawn;

  class Pass : public RenderPass
  {
  public:
    explicit Pass(IndirectDevice* device) : RenderPass(device), m_device(device)
    {}
    void setPipeline(Pipeline*) override {}
    void setVertexBuffer(uint32_t, Buffer*, uint32_t) override {}
    void setIndexBuffer(Buffer*, IndexFormat, uint32_t) override {}
    void setBindGroup(uint32_t, BindGroup*, const uint32_t*, uint32_t) override
    {}
    void setViewport(float, float, float, float, float, float) override {}
    void setScissorRect(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void setStencilReference(uint32_t) override {}
    void setBlendColor(float, float, float, float) override {}
    void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void drawIndexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override
    {}
    void finish() override { m_finished = true; }

  protected:
    void drawIndirectImpl(Buffer* args, uint32_t offset, bool indexed) override
    {
      m_device->drawn.push_back({args, offset, indexed});
    }

  private:
    IndirectDevice* m_device;
  };

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override
  {
    if (refusesBuffer(desc))
      return nullptr;
    return make_rcp<ArgsBuffer>(desc);
  }
  std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc&,
      std::string*) override
  {
    return std::make_unique<Pass>(this);
  }

  rcp<Texture> makeTexture(const TextureDesc&) override { return nullptr; }
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc&) override
  {
    return nullptr;
  }
  rcp<Sampler> makeSampler(const SamplerDesc&) override { return nullptr; }
  rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc&) override
  {
    return nullptr;
  }
  rcp<BindGroupLayout> makeBindGroupLayout(const BindGroupLayoutDesc&) override
  {
    return nullptr;
  }
  rcp<Pipeline> makePipeline(const PipelineDesc&, std::string*) override
  {
    return nullptr;
  }
  rcp<BindGroup> makeBindGroup(const BindGroupDesc&) override
  {
    return nullptr;
  }
  void beginFrame(const FrameDescriptor&) override {}
  void endFrame() override {}
  void waitForGPU() override {}
  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas*) override
  {
    return nullptr;
  }
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget*) override
  {
    return nullptr;
  }
  rcp<TextureView> wrapRiveTexture(gpu::Texture*, uint32_t, uint32_t) override
  {
    return nullptr;
  }
  ShaderTarget shaderTarget() const override { return ShaderTarget::msl; }
};

BufferDesc bufferOf(BufferUsage usage, uint16_t extra, uint32_t size = 64)
{
  BufferDesc desc{};
  desc.usage = usage;
  desc.extraUsage = extra;
  desc.size = size;
  return desc;
}

const uint16_t kIndirect = bufferUsageBit(BufferUsage::indirect);

bool contains(const std::string& s, const char* part)
{
  return s.find(part) != std::string::npos;
}
} // namespace

TEST_CASE(
    "a buffer combines storage with indirect, vertex and index usage",
    "[ore]")
{
  IndirectDevice device;

  rcp<Buffer> both = device.makeBuffer(
      bufferOf(BufferUsage::storage, kIndirect));
  REQUIRE(both != nullptr);
  CHECK(both->hasUsage(BufferUsage::storage));
  CHECK(both->hasUsage(BufferUsage::indirect));
  CHECK(!both->hasUsage(BufferUsage::vertex));
  CHECK(both->gpuOwned());

  rcp<Buffer> alone = device.makeBuffer(bufferOf(BufferUsage::indirect, 0));
  REQUIRE(alone != nullptr);
  CHECK(alone->gpuOwned());
  CHECK(!alone->hasUsage(BufferUsage::storage));

  rcp<Buffer> vertex = device.makeBuffer(bufferOf(BufferUsage::vertex, 0));
  REQUIRE(vertex != nullptr);
  CHECK(!vertex->gpuOwned());

  const uint16_t kVertex = bufferUsageBit(BufferUsage::vertex);
  rcp<Buffer> written = device.makeBuffer(
      bufferOf(BufferUsage::storage, kVertex));
  REQUIRE(written != nullptr);
  CHECK(written->hasUsage(BufferUsage::vertex));
  CHECK(written->gpuOwned());
  CHECK(
      device.makeBuffer(bufferOf(BufferUsage::storage, kIndirect | kVertex)) !=
      nullptr);

  const uint16_t kIndex = bufferUsageBit(BufferUsage::index);
  rcp<Buffer> indexed = device.makeBuffer(
      bufferOf(BufferUsage::storage, kIndex));
  REQUIRE(indexed != nullptr);
  CHECK(indexed->hasUsage(BufferUsage::index));
  CHECK(indexed->gpuOwned());
  CHECK(
      device.makeBuffer(
          bufferOf(BufferUsage::storage, kIndirect | kVertex | kIndex)) !=
      nullptr);

  const char* refused = "GPUBuffer.new: storage usage combines only with "
                        "indirect, vertex and index usage";
  CHECK(device.makeBuffer(bufferOf(BufferUsage::vertex, kIndirect)) == nullptr);
  CHECK(contains(device.lastError(), refused));
  CHECK(
      device.makeBuffer(bufferOf(
          BufferUsage::storage,
          bufferUsageBit(BufferUsage::uniform))) == nullptr);
  CHECK(contains(device.lastError(), refused));
  CHECK(
      device.makeBuffer(
          bufferOf(BufferUsage::index, bufferUsageBit(BufferUsage::storage))) ==
      nullptr);
  CHECK(contains(device.lastError(), refused));
  // Backends make it in the form of the usage named first.
  CHECK(
      device.makeBuffer(bufferOf(
          BufferUsage::vertex,
          bufferUsageBit(BufferUsage::storage))) == nullptr);
  CHECK(contains(device.lastError(), refused));

  // No draw's arguments fit in less, and Direct3D 11 makes no smaller one.
  CHECK(
      device.makeBuffer(bufferOf(BufferUsage::storage, kIndirect, 12)) ==
      nullptr);
  CHECK(contains(
      device.lastError(),
      "an indirect buffer holds at least 16 bytes"));
  CHECK(device.makeBuffer(bufferOf(BufferUsage::storage, 0, 12)) != nullptr);

  // WebGPU's default, so a buffer one device makes every device makes.
  CHECK(
      device.makeBuffer(
          bufferOf(BufferUsage::vertex, 0, kWebGpuMaxBufferSize + 4)) ==
      nullptr);
  CHECK(contains(device.lastError(), "a buffer holds at most 268435456 bytes"));

  device.editableFeatures().indirectDraw = false;
  CHECK(
      device.makeBuffer(bufferOf(BufferUsage::storage, kIndirect)) == nullptr);
  CHECK(contains(device.lastError(), "this device has no indirect draws"));
  device.editableFeatures().storageBuffers = false;
  CHECK(device.makeBuffer(bufferOf(BufferUsage::storage, 0)) == nullptr);
  CHECK(contains(device.lastError(), "this device has no storage buffers"));

  // A recorder learns its device later and takes the combination only.
  ore::cmd::DeferredOreContext recorder{nullptr};
  rcp<Buffer> recorded = recorder.makeBuffer(
      bufferOf(BufferUsage::storage, kIndirect));
  REQUIRE(recorded != nullptr);
  CHECK(recorded->hasUsage(BufferUsage::indirect));
  CHECK(
      recorder.makeBuffer(bufferOf(BufferUsage::uniform, kIndirect)) ==
      nullptr);
}

TEST_CASE("an indirect draw is checked before the device sees it", "[ore]")
{
  IndirectDevice device;
  rcp<Buffer> args = device.makeBuffer(
      bufferOf(BufferUsage::storage, kIndirect, 40));
  rcp<Buffer> storage = device.makeBuffer(bufferOf(BufferUsage::storage, 0));
  auto pass = device.beginRenderPass({}, nullptr);

  auto refused = [&](Buffer* buffer, uint32_t offset, bool indexed) {
    device.clearLastError();
    const size_t before = device.drawn.size();
    if (indexed)
      pass->drawIndexedIndirect(buffer, offset);
    else
      pass->drawIndirect(buffer, offset);
    CHECK((device.drawn.size() == before) == !device.lastError().empty());
    return device.lastError();
  };

  CHECK(refused(args.get(), 0, false).empty());
  // 16 bytes from 24 end at the buffer's 40, and 20 from 20.
  CHECK(refused(args.get(), 24, false).empty());
  CHECK(refused(args.get(), 20, true).empty());
  REQUIRE(device.drawn.size() == 3);
  CHECK(device.drawn[2].args == args.get());
  CHECK(device.drawn[2].offset == 20);
  CHECK(device.drawn[2].indexed);

  CHECK(contains(
      refused(storage.get(), 0, false),
      "drawIndirect: the buffer was made without indirect usage"));
  CHECK(contains(
      refused(nullptr, 0, true),
      "drawIndexedIndirect: the buffer was made without indirect usage"));
  CHECK(contains(
      refused(args.get(), 6, false),
      "offset 6 is not a multiple of 4"));
  CHECK(contains(
      refused(args.get(), 28, false),
      "the arguments take 16 bytes at offset 28, past the buffer's 40"));
  CHECK(contains(
      refused(args.get(), 24, true),
      "the arguments take 20 bytes at offset 24, past the buffer's 40"));
  CHECK(contains(refused(args.get(), 4000, false), "past the buffer's 40"));

  device.editableFeatures().indirectDraw = false;
  CHECK(contains(
      refused(args.get(), 0, false),
      "indirect draws are not supported on this device"));
}

TEST_CASE("a recorded indirect draw replays as it was made", "[ore]")
{
  ore::cmd::DeferredOreContext recorder{nullptr};
  rcp<Buffer> args = recorder.makeBuffer(
      bufferOf(BufferUsage::storage, kIndirect));
  REQUIRE(args != nullptr);
  auto pass = recorder.beginRenderPass({}, nullptr);
  REQUIRE(pass != nullptr);
  pass->drawIndirect(args.get(), 8);
  pass->drawIndexedIndirect(args.get(), 44);
  // Refused as it is recorded, so the stream holds no draw for it.
  pass->drawIndirect(args.get(), 60);
  CHECK(contains(recorder.lastError(), "past the buffer's 64"));
  // An update of a buffer the open pass draws from would run ahead of it.
  const uint32_t word = 3;
  recorder.clearLastError();
  args->update(&word, sizeof(word), 0);
  CHECK(contains(
      recorder.lastError(),
      "cannot be updated while a pass that binds it is open"));
  pass->finish();

  IndirectDevice device;
  ore::cmd::OreResident table;
  ore::cmd::replayOreStream(device, recorder.stream(), table);
  CHECK(device.lastError().empty());
  REQUIRE(device.drawn.size() == 2);
  REQUIRE(device.drawn[0].args != nullptr);
  CHECK(device.drawn[0].args->hasUsage(BufferUsage::indirect));
  CHECK(device.drawn[0].args->hasUsage(BufferUsage::storage));
  CHECK(device.drawn[0].offset == 8);
  CHECK(!device.drawn[0].indexed);
  CHECK(device.drawn[1].args == device.drawn[0].args);
  CHECK(device.drawn[1].offset == 44);
  CHECK(device.drawn[1].indexed);
}

TEST_CASE("a render pass reads the buffer its indirect draws use", "[ore]")
{
  ore::cmd::DeferredOreContext recorder{nullptr};
  // Usages named with indirect first bind as storage all the same.
  rcp<Buffer> args = recorder.makeBuffer(
      bufferOf(BufferUsage::indirect, bufferUsageBit(BufferUsage::storage)));
  REQUIRE(args != nullptr);
  BindGroupLayoutEntry entry{};
  entry.binding = 0;
  entry.kind = BindingKind::storageBufferRW;
  entry.visibility.mask = StageVisibility::kFragment;
  BindGroupLayoutDesc layoutDesc;
  layoutDesc.groupIndex = 0;
  layoutDesc.entries = &entry;
  layoutDesc.entryCount = 1;
  rcp<BindGroupLayout> layout = recorder.makeBindGroupLayout(layoutDesc);
  REQUIRE(layout != nullptr);
  auto writes = [&](Buffer* buffer) {
    const BindGroupDesc::StorageEntry storage[] = {{0, buffer, 0, 0}};
    BindGroupDesc desc;
    desc.layout = layout.get();
    desc.storageBuffers = storage;
    desc.storageBufferCount = 1;
    return recorder.makeBindGroup(desc);
  };
  rcp<BindGroup> group = writes(args.get());
  INFO(recorder.lastError());
  REQUIRE(group != nullptr);
  std::string error;

  // Drawn from first, then bound read_write.
  DrawBindings drawnFirst;
  CHECK(drawnFirst.joinIndirect(args.get(), &error));
  CHECK(drawnFirst.joinIndirect(args.get(), &error));
  CHECK(!drawnFirst.joinRenderPass(group.get(), &error));
  CHECK(contains(
      error,
      "cannot bind read_write a buffer it draws arguments, vertices or "
      "indices from"));

  // Bound read_write first, then drawn from.
  DrawBindings boundFirst;
  CHECK(boundFirst.joinRenderPass(group.get(), &error));
  CHECK(!boundFirst.joinIndirect(args.get(), &error));
  CHECK(contains(
      error,
      "cannot draw with arguments from a buffer it binds read_write"));

  // Another buffer's arguments sit beside the group.
  rcp<Buffer> other = recorder.makeBuffer(bufferOf(BufferUsage::indirect, 0));
  CHECK(boundFirst.joinIndirect(other.get(), &error));

  // Indirect usage alone makes no storage binding.
  recorder.clearLastError();
  CHECK(writes(other.get()) == nullptr);
  CHECK(contains(
      recorder.lastError(),
      "binds a buffer made without storage usage"));
}

TEST_CASE("a stream's silver tells indirect draws apart", "[ore]")
{
  using namespace rive::ore::cmd;
  auto silverOf = [](uint32_t offset, uint32_t indexed) {
    OreCommandBuffer stream;
    stream.append(
        CommandType::drawIndirect,
        DrawIndirectCmd{kInvalidHandle, offset, indexed});
    std::vector<uint8_t> silver;
    serializeSilver(stream, silver);
    return silver;
  };
  CHECK(silverMatch(silverOf(8, 0), silverOf(8, 0)));
  CHECK(!silverMatch(silverOf(8, 0), silverOf(12, 0)));
  CHECK(!silverMatch(silverOf(8, 0), silverOf(8, 1)));
}
