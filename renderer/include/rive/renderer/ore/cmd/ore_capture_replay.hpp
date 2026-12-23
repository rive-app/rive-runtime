/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_capture.hpp"
#include "rive/renderer/ore/cmd/ore_make_recording.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace rive::ore::cmd
{

// More ids than any frame holds, so a file cannot ask for a table of any size.
constexpr ResourceHandle kMaxCaptureResources = 1u << 20;

// A capture's commands through the first `events` events of its frame, made
// to run with none of the host's own: a texture of the same size stands in
// for each canvas or image a wrap names. A pass left open at the end is
// finished, so what it drew so far lands in its targets. A pass into the
// host's target or one of its outputs, which nothing stands in for, is left
// out and named in `unplayed`. Returns how many ids the stream names.
inline ResourceHandle standaloneThrough(
    const OreCapture& capture,
    size_t events,
    TextureFormat canvasFormat,
    CaptureStream& out,
    std::vector<std::string>* unplayed = nullptr)
{
  Span<const uint8_t> commands(
      capture.commands.data(),
      capture.commands.size());
  Span<const uint8_t> blobs(capture.blobs.data(), capture.blobs.size());
  ResourceHandle idCount = 0;
  CommandType type;
  for (OreCommandReader ids(commands, blobs); ids.next(type);)
  {
    if (mintsResource(type))
    {
      idCount = std::max(idCount, ids.read<MakeResourcePOD>().id + 1);
      ids.skip(orePayloadSizeOf(type) - sizeof(MakeResourcePOD));
    }
    else
    {
      ids.skip(orePayloadSizeOf(type));
    }
  }
  // Every wrap of a surface views the one texture standing in for it.
  std::vector<ResourceHandle> standIns(
      capture.hostSurfaces.size(),
      kInvalidHandle);
  auto standIn = [&](const WrapCanvasViewPOD& wrap) {
    const uint32_t image = wrap.mode ==
                           static_cast<uint32_t>(WrapCanvasViewMode::imageView);
    for (size_t i = 0; i < standIns.size(); ++i)
    {
      const HostSurface& surface = capture.hostSurfaces[i];
      if (surface.hostId != wrap.canvasId || surface.image != image)
      {
        continue;
      }
      OreCommandBuffer made;
      if (standIns[i] == kInvalidHandle)
      {
        TextureDesc texture;
        texture.width = surface.width;
        texture.height = surface.height;
        texture.format = canvasFormat;
        texture.renderTarget = image == 0;
        standIns[i] = idCount++;
        recordMakeTexture(made, standIns[i], 1, texture);
      }
      recordMakeTextureView(
          made,
          wrap.id,
          wrap.generation,
          TextureViewDesc{},
          standIns[i]);
      copyStream(made.commandBytes(), made.blobBytes(), out);
      return true;
    }
    return false;
  };
  // The wraps of the host's target and outputs, by id, with their mode.
  std::unordered_map<ResourceHandle, uint32_t> hostHeld;
  // The mode of the first of a pass's targets the host holds, or null.
  auto heldBy = [&](const BeginRenderPassCmd& begin) {
    const uint32_t* mode = nullptr;
    auto look = [&](ResourceHandle view) {
      auto held = hostHeld.find(view);
      if (mode == nullptr && held != hostHeld.end())
      {
        mode = &held->second;
      }
    };
    for (uint32_t i = 0; i < begin.colorCount && i < kMaxColorAttachments; ++i)
    {
      look(begin.colors[i].view);
      look(begin.colors[i].resolveTarget);
    }
    look(begin.depthStencil.view);
    return mode;
  };
  OreCommandReader reader(commands, blobs);
  bool passOpen = false, passUnplayed = false;
  size_t event = 0;
  for (size_t at = 0; reader.next(type); at = reader.position())
  {
    if (at >= capture.frameBegin && events-- == 0)
    {
      break;
    }
    const size_t eventAt = at >= capture.frameBegin ? event++ : 0;
    OreCommandReader ahead = reader;
    if (mintsResource(type))
    {
      hostHeld.erase(ahead.read<MakeResourcePOD>().id);
    }
    if (type == CommandType::wrapCanvasView)
    {
      auto wrap = reader.read<WrapCanvasViewPOD>();
      if (wrap.mode >= static_cast<uint32_t>(WrapCanvasViewMode::targetView))
      {
        hostHeld[wrap.id] = wrap.mode;
      }
      else if (!standIn(wrap))
      {
        out.opcode(type);
        out.payload(wrap);
      }
      continue;
    }
    if (type == CommandType::beginRenderPass)
    {
      auto begin = ahead.read<BeginRenderPassCmd>();
      const uint32_t* mode = heldBy(begin);
      passUnplayed = mode != nullptr;
      if (passUnplayed && unplayed != nullptr)
      {
        unplayed->push_back(
            describeLabelled("render pass", blobCString(reader, begin.label)) +
            " at event " + std::to_string(eventAt) +
            " was not drawn again: it draws into " +
            (isOutputWrap(*mode) ? "one of the host's outputs"
                                 : "the host's target") +
            ", which a capture does not hold");
      }
    }
    if (passUnplayed && isPassCommand(type))
    {
      reader.skip(orePayloadSizeOf(type));
      passUnplayed = type != CommandType::finish;
      continue;
    }
    if (!copyCommand(type, reader, out))
    {
      break;
    }
    if (type == CommandType::beginRenderPass ||
        type == CommandType::beginComputePass)
    {
      passOpen = true;
    }
    else if (type == CommandType::finish)
    {
      passOpen = false;
    }
  }
  if (passOpen)
  {
    out.opcode(CommandType::finish);
  }
  return idCount;
}

// Whether a device that takes `shaders` can replay the capture: any other
// would be handed shader code that is not its own.
inline bool replaysOn(const OreCapture& capture, ShaderTarget shaders)
{
  return capture.shaderTarget == shaders;
}

// Replays a capture on a live context, inside a frame the caller opened,
// through the first `events` events of its frame. What it makes lands in
// `table` under the ids the capture names, and each pass it leaves out among
// the table's failures. False when the capture names more resources than a
// frame can hold, or the device is not one that replays it.
inline bool replayCapture(
    Context& ctx,
    const OreCapture& capture,
    size_t events,
    OreResident& table)
{
  if (!replaysOn(capture, ctx.shaderTarget()))
  {
    return false;
  }
  CaptureStream stream;
  std::vector<std::string> unplayed;
  const ResourceHandle idCount = standaloneThrough(
      capture,
      events,
      ctx.canvasTargetFormat(),
      stream,
      &unplayed);
  if (idCount > kMaxCaptureResources)
  {
    return false;
  }
  for (std::string& pass : unplayed)
  {
    table.fail(std::move(pass));
  }
  // A capture holds only what was live, so its ids have gaps a table that
  // grows one id at a time would refuse.
  table.objects.resize(idCount);
  table.generations.resize(idCount);
  table.kinds.resize(idCount);
  replayOreStream(ctx, stream.commandBytes(), stream.blobBytes(), table);
  return true;
}

// One level of a texture asked back from the device. `read` is done once
// frames enough have gone by.
struct TextureReadback
{
  rcp<Buffer> buffer;
  rcp<BufferRead> read;
  TextureFormat format = TextureFormat::rgba8unorm;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t bytesPerRow = 0;

  // The level's texels with its rows packed tight, taken from a done read.
  std::vector<uint8_t> texels()
  {
    const std::vector<uint8_t> spaced = read->take();
    const size_t rowBytes = static_cast<size_t>(width) *
                            textureFormatBytesPerTexel(format);
    std::vector<uint8_t> tight(rowBytes * height);
    for (uint32_t y = 0; y < height; ++y)
    {
      const size_t from = static_cast<size_t>(y) * bytesPerRow;
      if (from + rowBytes > spaced.size())
      {
        break;
      }
      memcpy(tight.data() + y * rowBytes, spaced.data() + from, rowBytes);
    }
    return tight;
  }
};

// Asks for one mip level of one layer of a texture, inside an open frame.
// False with the device's reason when it refuses.
inline bool readTextureBack(
    Context& ctx,
    Texture* texture,
    uint32_t mipLevel,
    uint32_t layer,
    TextureReadback& out,
    std::string* outError)
{
  const uint32_t texelBytes = textureFormatBytesPerTexel(texture->format());
  out.format = texture->format();
  out.width = std::max(1u, texture->width() >> mipLevel);
  out.height = std::max(1u, texture->height() >> mipLevel);
  // WebGPU's rule for a copy of more than one row.
  out.bytesPerRow = (out.width * texelBytes + 255u) & ~255u;
  BufferDesc desc{};
  desc.usage = BufferUsage::readback;
  desc.size = out.bytesPerRow * (out.height - 1) + out.width * texelBytes;
  out.buffer = ctx.makeBuffer(desc);
  if (out.buffer == nullptr)
  {
    if (outError != nullptr)
    {
      *outError = ctx.lastError();
    }
    return false;
  }
  TextureCopySide from;
  from.texture = texture;
  from.mipLevel = mipLevel;
  from.z = layer;
  out.read = make_rcp<BufferRead>();
  return ctx.copyTextureToBuffer(
             from,
             {out.width, out.height, 1},
             out.buffer.get(),
             {0, out.bytesPerRow, out.height},
             outError) &&
         ctx.readBuffer(
             out.buffer.get(),
             0,
             out.buffer->size(),
             out.read,
             outError);
}

} // namespace rive::ore::cmd
