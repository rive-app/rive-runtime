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
#include <vector>

namespace rive::ore::cmd
{

// More ids than any frame holds, so a file cannot ask for a table of any size.
constexpr ResourceHandle kMaxCaptureResources = 1u << 20;

// A capture's commands through the first `events` events of its frame, made
// to run with none of the host's own: a texture of the same size stands in
// for each canvas or image a wrap names. A pass left open at the end is
// finished, so what it drew so far lands in its targets. Returns how many
// ids the stream names.
inline ResourceHandle standaloneThrough(
    const OreCapture& capture,
    size_t events,
    TextureFormat canvasFormat,
    CaptureStream& out)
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
  auto standIn = [&](const WrapCanvasViewPOD& wrap) {
    const uint32_t image = wrap.mode ==
                           static_cast<uint32_t>(WrapCanvasViewMode::imageView);
    for (const HostSurface& surface : capture.hostSurfaces)
    {
      if (surface.hostId != wrap.canvasId || surface.image != image ||
          wrap.mode >= static_cast<uint32_t>(WrapCanvasViewMode::targetView))
      {
        continue;
      }
      TextureDesc texture;
      texture.width = surface.width;
      texture.height = surface.height;
      texture.format = canvasFormat;
      texture.renderTarget = image == 0;
      OreCommandBuffer made;
      recordMakeTexture(made, idCount, 1, texture);
      recordMakeTextureView(
          made,
          wrap.id,
          wrap.generation,
          TextureViewDesc{},
          idCount++);
      copyStream(made.commandBytes(), made.blobBytes(), out);
      return true;
    }
    return false;
  };
  OreCommandReader reader(commands, blobs);
  bool passOpen = false;
  for (size_t at = 0; reader.next(type); at = reader.position())
  {
    if (at >= capture.frameBegin && events-- == 0)
    {
      break;
    }
    if (type == CommandType::wrapCanvasView)
    {
      auto wrap = reader.read<WrapCanvasViewPOD>();
      if (!standIn(wrap))
      {
        out.opcode(type);
        out.payload(wrap);
      }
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

// Replays a capture on a live context, inside a frame the caller opened,
// through the first `events` events of its frame. What it makes lands in
// `table` under the ids the capture names. The host's target is the
// context's. False when the capture names more resources than a frame can
// hold.
inline bool replayCapture(
    Context& ctx,
    const OreCapture& capture,
    size_t events,
    OreResident& table)
{
  CaptureStream stream;
  const ResourceHandle idCount = standaloneThrough(
      capture,
      events,
      ctx.canvasTargetFormat(),
      stream);
  if (idCount > kMaxCaptureResources)
  {
    return false;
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
