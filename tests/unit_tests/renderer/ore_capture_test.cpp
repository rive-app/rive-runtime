/*
 * Copyright 2026 Rive
 */

// A capture has to stand alone: what an earlier frame created, wrote or
// uploaded comes back ahead of the captured frame, and nothing a frame
// destroyed does.

#include "rive/renderer/ore/cmd/ore_capture.hpp"
#include "rive/renderer/ore/cmd/ore_make_recording.hpp"

#include <catch.hpp>
#include <cstring>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
enum : ResourceHandle
{
  kVertices,
  kTexture,
  kView,
  kPipeline,
  kScratch,
};

struct Walked
{
  CommandType type;
  bool inFrame;
  std::vector<uint8_t> payload;
};

struct Reading
{
  OreCapture capture;
  std::vector<Walked> commands;

  std::vector<uint8_t> bytes(BlobRef ref) const
  {
    REQUIRE(!ref.absent());
    OreCommandReader reader(
        Span<const uint8_t>(),
        Span<const uint8_t>(capture.blobs.data(), capture.blobs.size()));
    Span<const uint8_t> blob = reader.blobAt(ref.offset, ref.size);
    REQUIRE(blob.size() == ref.size);
    return std::vector<uint8_t>(blob.data(), blob.data() + blob.size());
  }

  std::string text(BlobRef ref) const
  {
    std::vector<uint8_t> blob = bytes(ref);
    return std::string(reinterpret_cast<const char*>(blob.data()));
  }
};

// Every command of a capture with its raw payload, for the tests to pick at.
Reading walk(OreCapture capture)
{
  Reading reading{std::move(capture), {}};
  Span<const uint8_t> commands(
      reading.capture.commands.data(),
      reading.capture.commands.size());
  OreCommandReader reader(commands, Span<const uint8_t>());
  CommandType type;
  for (size_t at = 0; reader.next(type); at = reader.position())
  {
    size_t size = orePayloadSizeOf(type);
    const uint8_t* payload = commands.data() + reader.position();
    reader.skip(size);
    REQUIRE(!reader.overrun());
    reading.commands.push_back(
        {type,
         at >= reading.capture.frameBegin,
         std::vector<uint8_t>(payload, payload + size)});
  }
  return reading;
}

template <typename POD> POD as(const Walked& command, size_t offset = 0)
{
  POD pod;
  REQUIRE(command.payload.size() >= offset + sizeof(pod));
  memcpy(&pod, command.payload.data() + offset, sizeof(pod));
  return pod;
}

void consume(OreCaptureTracker& tracker, const OreCommandBuffer& frame)
{
  tracker.consume(frame.commandBytes(), frame.blobBytes());
}

OreCapture capture(
    const OreCaptureTracker& tracker,
    const OreCommandBuffer& frame)
{
  return tracker.capture(frame.commandBytes(), frame.blobBytes());
}

// A frame that creates what later frames draw with.
void recordSetup(OreCommandBuffer& frame)
{
  BufferDesc vertices;
  vertices.usage = BufferUsage::vertex;
  vertices.size = 16;
  vertices.label = "quad vertices";
  recordMakeBuffer(frame, kVertices, 1, vertices);

  TextureDesc texture;
  texture.width = 4;
  texture.height = 4;
  texture.renderTarget = true;
  texture.label = "scene color";
  recordMakeTexture(frame, kTexture, 1, texture);
  recordMakeTextureView(frame, kView, 1, TextureViewDesc{}, kTexture);

  const VertexAttribute attributes[2] = {
      {0, 0, VertexFormat::float2},
      {8, 1, VertexFormat::float4}};
  VertexBufferLayout layout;
  layout.stride = 24;
  layout.attributes = attributes;
  layout.attributeCount = 2;
  PipelineDesc pipeline;
  pipeline.vertexBuffers = &layout;
  pipeline.vertexBufferCount = 1;
  pipeline.colorCount = 1;
  pipeline.label = "quad pipeline";
  recordMakePipeline(
      frame,
      kPipeline,
      1,
      pipeline,
      kInvalidHandle,
      kInvalidHandle,
      Span<const ResourceHandle>());
}

void recordDraw(OreCommandBuffer& frame)
{
  BeginRenderPassCmd begin{};
  begin.label = frame.appendStringRef("main pass");
  begin.colorCount = 1;
  begin.colors[0].view = kView;
  begin.colors[0].resolveTarget = kInvalidHandle;
  begin.depthStencil.view = kInvalidHandle;
  frame.append(CommandType::beginRenderPass, begin);
  frame.append(CommandType::setPipeline, SetPipelineCmd{kPipeline});
  frame.append(
      CommandType::setVertexBuffer,
      SetVertexBufferCmd{0, kVertices, 0});
  frame.append(CommandType::draw, DrawCmd{6, 1, 0, 0});
  frame.appendOpcode(CommandType::finish);
}
} // namespace

TEST_CASE("an ore capture recreates what earlier frames made", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  consume(tracker, setup);

  OreCommandBuffer frame;
  recordDraw(frame);
  Reading reading = walk(capture(tracker, frame));

  std::vector<CommandType> before, inFrame;
  for (const Walked& command : reading.commands)
  {
    (command.inFrame ? inFrame : before).push_back(command.type);
  }
  CHECK(
      before == std::vector<CommandType>{
                    CommandType::makeBuffer,
                    CommandType::makeTexture,
                    CommandType::makeTextureView,
                    CommandType::makePipeline});
  CHECK(
      inFrame == std::vector<CommandType>{
                     CommandType::beginRenderPass,
                     CommandType::setPipeline,
                     CommandType::setVertexBuffer,
                     CommandType::draw,
                     CommandType::finish});

  // Blobs moved with their commands.
  auto buffer = as<BufferDescPOD>(reading.commands[0], sizeof(MakeResourcePOD));
  CHECK(reading.text(buffer.label) == "quad vertices");
  auto pipeline = as<PipelineDescPOD>(
      reading.commands[3],
      sizeof(MakeResourcePOD));
  CHECK(reading.text(pipeline.label) == "quad pipeline");
  std::vector<uint8_t> layouts = reading.bytes(pipeline.vertexBuffers);
  REQUIRE(layouts.size() == sizeof(VertexBufferLayoutPOD));
  VertexBufferLayoutPOD layout;
  memcpy(&layout, layouts.data(), sizeof(layout));
  CHECK(layout.stride == 24);
  std::vector<uint8_t> attributes = reading.bytes(layout.attributes);
  REQUIRE(attributes.size() == 2 * sizeof(VertexAttribute));
  VertexAttribute second;
  memcpy(&second, attributes.data() + sizeof(second), sizeof(second));
  CHECK(second.offset == 8);
  CHECK(second.format == VertexFormat::float4);
  CHECK(
      reading.text(as<BeginRenderPassCmd>(reading.commands[4]).label) ==
      "main pass");
}

TEST_CASE("an ore capture holds a buffer as last written", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  const uint8_t first[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  recordBufferUpdate(setup, kVertices, first, sizeof(first), 4);
  consume(tracker, setup);

  // A later frame overwrites part of it and extends past it.
  OreCommandBuffer later;
  const uint8_t second[4] = {9, 9, 9, 9};
  recordBufferUpdate(later, kVertices, second, sizeof(second), 10);
  consume(tracker, later);

  OreCommandBuffer frame;
  recordDraw(frame);
  Reading reading = walk(capture(tracker, frame));
  REQUIRE(reading.commands[1].type == CommandType::bufferUpdate);
  CHECK(!reading.commands[1].inFrame);
  auto update = as<BufferUpdatePOD>(reading.commands[1]);
  CHECK(update.handle == kVertices);
  CHECK(update.offset == 4);
  CHECK(
      reading.bytes(update.bytes) ==
      std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 9, 9, 9, 9});
}

TEST_CASE("the tracker says what a live buffer holds", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  const uint8_t made[4] = {7, 7, 7, 7};
  BufferDesc scratch;
  scratch.usage = BufferUsage::uniform;
  scratch.size = sizeof(made);
  scratch.data = made;
  recordMakeBuffer(setup, kScratch, 1, scratch);
  const uint8_t written[4] = {1, 2, 3, 4};
  recordBufferUpdate(setup, kVertices, written, sizeof(written), 2);
  // Past the buffer's end, so it lands nowhere.
  recordBufferUpdate(setup, kVertices, written, sizeof(written), 14);
  consume(tracker, setup);

  auto bytes = [](const OreCaptureTracker::BufferContents& held) {
    return std::vector<uint8_t>(held.written.begin(), held.written.end());
  };
  // As far as the stream wrote, of the size it was made with.
  OreCaptureTracker::BufferContents held;
  REQUIRE(tracker.bufferContents(kVertices, held));
  CHECK(held.size == 16);
  CHECK(!held.gpuWritten);
  CHECK(bytes(held) == std::vector<uint8_t>{0, 0, 1, 2, 3, 4});
  // What it was made with, until a write lands over it.
  REQUIRE(tracker.bufferContents(kScratch, held));
  CHECK(bytes(held) == std::vector<uint8_t>{7, 7, 7, 7});

  OreCommandBuffer frame;
  recordBufferUpdate(frame, kScratch, written, 2, 1);
  recordCopyBuffer(frame, kVertices, 0, kScratch, 0, 4);
  recordDestroyResource(frame, kVertices, 1);
  consume(tracker, frame);
  REQUIRE(tracker.bufferContents(kScratch, held));
  CHECK(bytes(held) == std::vector<uint8_t>{7, 1, 2, 7});
  CHECK(held.gpuWritten);
  CHECK(!tracker.bufferContents(kVertices, held));
  CHECK(!tracker.bufferContents(kTexture, held));
}

TEST_CASE("the tracker drops a long chain of the destroyed", "[ore][cmd]")
{
  // Each view made from the one before, then destroyed first to last, so
  // the last to go frees them all at once.
  constexpr ResourceHandle kLinks = 100000;
  OreCommandBuffer frame;
  TextureDesc texture;
  texture.width = 4;
  texture.height = 4;
  recordMakeTexture(frame, 0, 1, texture);
  for (ResourceHandle id = 1; id <= kLinks; id++)
  {
    recordMakeTextureView(frame, id, 1, TextureViewDesc{}, id - 1);
  }
  for (ResourceHandle id = 0; id <= kLinks; id++)
  {
    recordDestroyResource(frame, id, 1);
  }
  OreCaptureTracker tracker;
  consume(tracker, frame);
  CHECK(tracker.liveCount() == 0);
  CHECK(walk(capture(tracker, OreCommandBuffer())).commands.empty());
}

TEST_CASE("an ore capture drops what was destroyed", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  BufferDesc scratch;
  scratch.usage = BufferUsage::uniform;
  scratch.size = 8;
  recordMakeBuffer(setup, kScratch, 1, scratch);
  consume(tracker, setup);
  CHECK(tracker.liveCount() == 5);

  OreCommandBuffer later;
  // A stale destroy for an id since recycled leaves the new resource alone.
  recordDestroyResource(later, kVertices, 7);
  recordDestroyResource(later, kScratch, 1);
  consume(tracker, later);
  CHECK(tracker.liveCount() == 4);

  OreCommandBuffer frame;
  for (const Walked& command : walk(capture(tracker, frame)).commands)
  {
    if (command.type == CommandType::makeBuffer)
    {
      CHECK(as<MakeResourcePOD>(command).id == kVertices);
    }
  }
}

TEST_CASE(
    "an ore capture keeps a destroyed module its pipeline was made from",
    "[ore][cmd]")
{
  enum : ResourceHandle
  {
    kModule = 10,
    kMade,
  };
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  ShaderModuleDesc module;
  module.label = "quad shader";
  recordMakeShaderModule(setup, kModule, 1, module);
  recordMakePipeline(
      setup,
      kMade,
      1,
      PipelineDesc{},
      kModule,
      kModule,
      Span<const ResourceHandle>());
  // The module goes and its id comes back as something else.
  recordDestroyResource(setup, kModule, 1);
  BufferDesc buffer;
  buffer.size = 8;
  recordMakeBuffer(setup, kModule, 2, buffer);
  consume(tracker, setup);
  CHECK(tracker.liveCount() == 2);

  auto prelude = [&] {
    std::vector<CommandType> types;
    OreCommandBuffer frame;
    for (const Walked& command : walk(capture(tracker, frame)).commands)
    {
      types.push_back(command.type);
    }
    return types;
  };
  CHECK(
      prelude() == std::vector<CommandType>{
                       CommandType::makeShaderModule,
                       CommandType::makePipeline,
                       CommandType::destroyResource,
                       CommandType::makeBuffer});

  // With the pipeline gone nothing needs the module.
  OreCommandBuffer later;
  recordDestroyResource(later, kMade, 1);
  consume(tracker, later);
  CHECK(prelude() == std::vector<CommandType>{CommandType::makeBuffer});
}

TEST_CASE(
    "an ore capture keeps what a buffer was made with between its writes",
    "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  const uint8_t made[12] = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7};
  BufferDesc buffer;
  buffer.size = sizeof(made);
  buffer.data = made;
  recordMakeBuffer(setup, kVertices, 1, buffer);
  const uint8_t head[4] = {1, 1, 1, 1};
  const uint8_t tail[4] = {2, 2, 2, 2};
  recordBufferUpdate(setup, kVertices, head, sizeof(head), 0);
  recordBufferUpdate(setup, kVertices, tail, sizeof(tail), 8);
  consume(tracker, setup);

  OreCommandBuffer frame;
  Reading reading = walk(capture(tracker, frame));
  REQUIRE(reading.commands[1].type == CommandType::bufferUpdate);
  CHECK(
      reading.bytes(as<BufferUpdatePOD>(reading.commands[1]).bytes) ==
      std::vector<uint8_t>{1, 1, 1, 1, 7, 7, 7, 7, 2, 2, 2, 2});
}

TEST_CASE(
    "an ore capture names the storage a render pass binds for writing",
    "[ore][cmd]")
{
  enum : ResourceHandle
  {
    kLayout = 10,
    kReadOnly,
    kWritable,
    kGroup,
  };
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  BindGroupLayoutEntry entries[2];
  entries[0].binding = 0;
  entries[0].kind = BindingKind::storageBufferRO;
  entries[1].binding = 1;
  entries[1].kind = BindingKind::storageBufferRW;
  BindGroupLayoutDesc layout;
  layout.entries = entries;
  layout.entryCount = 2;
  recordMakeBindGroupLayout(setup, kLayout, 1, layout);
  BufferDesc buffer;
  buffer.usage = BufferUsage::storage;
  buffer.size = 8;
  recordMakeBuffer(setup, kReadOnly, 1, buffer);
  recordMakeBuffer(setup, kWritable, 1, buffer);
  BindGroupDesc::StorageEntry storage[2];
  storage[0].slot = 0;
  storage[1].slot = 1;
  BindGroupDesc group;
  group.storageBuffers = storage;
  group.storageBufferCount = 2;
  const ResourceHandle buffers[2] = {kReadOnly, kWritable};
  recordMakeBindGroup(
      setup,
      kGroup,
      1,
      group,
      kLayout,
      Span<const ResourceHandle>(),
      Span<const ResourceHandle>(),
      Span<const ResourceHandle>(),
      Span<const ResourceHandle>(buffers, 2));
  consume(tracker, setup);

  OreCommandBuffer frame;
  recordDraw(frame);
  frame.append(CommandType::setBindGroup, SetBindGroupCmd{0, kGroup, 0, 0, 0});
  consume(tracker, frame);
  CHECK(
      capture(tracker, frame).gpuWritten ==
      std::vector<ResourceHandle>{kTexture, kView, kWritable});
}

TEST_CASE("a blob offset that wraps reads nothing", "[ore][cmd]")
{
  const uint8_t blobs[8] = {};
  OreCommandReader reader(
      Span<const uint8_t>(),
      Span<const uint8_t>(blobs, sizeof(blobs)));
  CHECK(reader.blobAt(4, 4).size() == 4);
  CHECK(reader.blobAt(UINT64_MAX - 1, 4).empty());
  CHECK(reader.blobAt(6, 4).empty());
}

TEST_CASE(
    "an ore capture keeps the uploads a texture still shows",
    "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  std::vector<uint8_t> texels(4 * 4 * 4, 0x11);
  auto upload = [&](OreCommandBuffer& frame, uint32_t size, uint8_t value) {
    std::fill(texels.begin(), texels.end(), value);
    TextureDataDesc data;
    data.data = texels.data();
    data.bytesPerRow = size * 4;
    data.rowsPerImage = size;
    data.width = size;
    data.height = size;
    recordTextureUpload(frame, kTexture, data, TextureFormat::rgba8unorm);
  };
  // A corner, the same corner again, then the whole level.
  upload(setup, 2, 0x11);
  upload(setup, 2, 0x22);
  consume(tracker, setup);

  auto uploads = [&] {
    OreCommandBuffer frame;
    Reading reading = walk(capture(tracker, frame));
    std::vector<uint8_t> firstBytes;
    for (const Walked& command : reading.commands)
    {
      if (command.type == CommandType::textureUpload)
      {
        firstBytes.push_back(
            reading.bytes(as<TextureUploadPOD>(command).bytes)[0]);
      }
    }
    return firstBytes;
  };
  CHECK(uploads() == std::vector<uint8_t>{0x22});

  OreCommandBuffer later;
  upload(later, 4, 0x33);
  consume(tracker, later);
  CHECK(uploads() == std::vector<uint8_t>{0x33});
}

TEST_CASE("an ore capture names what the GPU wrote", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  consume(tracker, setup);
  OreCommandBuffer frame;
  recordDraw(frame);

  // Nothing drew into the texture before the captured frame began.
  CHECK(capture(tracker, frame).gpuWritten.empty());
  consume(tracker, frame);
  CHECK(
      capture(tracker, frame).gpuWritten ==
      std::vector<ResourceHandle>{kTexture, kView});
}

TEST_CASE("an ore capture survives its file form", "[ore][cmd]")
{
  OreCaptureTracker tracker;
  OreCommandBuffer setup;
  recordSetup(setup);
  consume(tracker, setup);
  OreCommandBuffer frame;
  recordDraw(frame);
  consume(tracker, frame);
  OreCapture written = capture(tracker, frame);
  written.hostInfo = {'{', '}'};
  written.hostSurfaces = {{7, 0, 640, 360}, {2, 1, 32, 16}};
  written.shaderTarget = ShaderTarget::spirv;

  std::vector<uint8_t> file;
  serializeCapture(written, file);
  OreCapture read;
  REQUIRE(
      parseCapture(Span<const uint8_t>(file.data(), file.size()), read) ==
      nullptr);
  CHECK(read.commands == written.commands);
  CHECK(read.blobs == written.blobs);
  CHECK(read.frameBegin == written.frameBegin);
  CHECK(read.gpuWritten == written.gpuWritten);
  REQUIRE(read.hostSurfaces.size() == 2);
  CHECK(read.hostSurfaces[1].hostId == 2);
  CHECK(read.hostSurfaces[1].image == 1);
  CHECK(read.hostSurfaces[1].width == 32);
  CHECK(read.hostSurfaces[1].height == 16);
  CHECK(read.hostInfo == written.hostInfo);
  CHECK(read.shaderTarget == ShaderTarget::spirv);

  // Short of any section, and from a build with another wire layout.
  for (size_t size : {size_t(0), sizeof(CaptureHeader) - 1, file.size() - 1})
  {
    CHECK(
        parseCapture(Span<const uint8_t>(file.data(), size), read) != nullptr);
  }
  file[offsetof(CaptureHeader, wireHash)] ^= 1;
  CHECK(
      std::string(
          parseCapture(Span<const uint8_t>(file.data(), file.size()), read)) ==
      "written by a different version of rive");
  // As is an older version's file, whose header was shorter than this one.
  file[offsetof(CaptureHeader, wireHash)] ^= 1;
  file[offsetof(CaptureHeader, version)] = 2;
  file.resize(sizeof(CaptureHeader) - 8);
  CHECK(
      std::string(
          parseCapture(Span<const uint8_t>(file.data(), file.size()), read)) ==
      "written by a different version of rive");
}

TEST_CASE("the capture tap hands over the next frame only", "[ore][cmd]")
{
  OreCaptureTap tap;
  OreCommandBuffer setup;
  recordSetup(setup);
  tap.onFrame(setup.commandBytes(), setup.blobBytes());

  int captures = 0;
  uint64_t frameBegin = 0;
  tap.request([&](OreCapture capture) {
    captures++;
    frameBegin = capture.frameBegin;
  });
  OreCommandBuffer frame;
  recordDraw(frame);
  tap.onFrame(frame.commandBytes(), frame.blobBytes());
  tap.onFrame(frame.commandBytes(), frame.blobBytes());
  CHECK(captures == 1);
  CHECK(frameBegin != 0);
}
