/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_types.hpp"
#include "rive/renderer/ore/cmd/ore_handle.hpp"
#include "rive/renderer/ore/cmd/ore_resource_commands.hpp"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// Recorded form of the ore RenderPass interface, written as [opcode][POD]
// into a flat byte stream. Structs hold no pointers, so a recorded buffer is
// movable across threads and doubles as the silver artifact. Resources are
// referenced by ResourceHandle.
namespace rive::ore::cmd
{

enum class CommandType : uint32_t
{
  beginRenderPass,
  setPipeline,
  setVertexBuffer,
  setIndexBuffer,
  setBindGroup,
  setViewport,
  setScissorRect,
  setStencilReference,
  setBlendColor,
  draw,
  drawIndexed,
  finish,

  // Resource lifecycle interleaved in stream order, so a create precedes
  // every use and id reuse is safe on the consumer.
  makeBuffer,
  makeTexture,
  makeSampler,
  makeShaderModule,
  makeBindGroupLayout,
  makeTextureView,
  makePipeline,
  makeBindGroup,
  bufferUpdate,
  textureUpload,
  destroyResource,
  // Reserve a canvas view; the consumer wraps at replay. No device touch on
  // record.
  wrapCanvasView,

  // A compute pass shares setBindGroup and finish with a render pass.
  beginComputePass,
  setComputePipeline,
  dispatchWorkgroups,
  makeComputePipeline,

  drawIndirect,
  dispatchWorkgroupsIndirect,

  // Between passes: stream order places it after the draws it copies from.
  copyTexture,
  copyBuffer,
  readBuffer,
  copyTextureToBuffer,
};

// Precedes each make descriptor; the consumer stores the real resource at
// {id, generation}.
struct MakeResourcePOD
{
  ResourceHandle id;
  uint32_t generation;
};

struct BufferUpdatePOD
{
  ResourceHandle handle;
  uint32_t offset;
  BlobRef bytes;
};

// Fields are fixed width so the layout is identical on 32 bit wasm and 64 bit
// native.
struct TextureUploadPOD
{
  ResourceHandle handle;
  uint32_t bytesPerRow;
  uint32_t rowsPerImage;
  uint32_t mipLevel;
  uint32_t layer;
  uint32_t x, y, z;
  uint32_t width, height, depth;
  uint32_t pad; // keeps the 8-aligned BlobRef free of implicit padding
  BlobRef bytes;
};
static_assert(
    sizeof(TextureUploadPOD) == 16 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// Selects how the consumer wraps a reserved canvas view at replay.
enum class WrapCanvasViewMode : uint32_t
{
  colorView = 0,  // the canvas's own render target view
  sampleView = 1, // sampling wrap, on GL needs the top up mirror
  imageView = 2,  // decoded image, canvasId carries the 2D image id
  targetView = 3, // the replaying context's renderTarget, wrapped per frame
  // A numbered host output, wrapped per frame. The mode carries the slot and
  // depth as outputView + slot * 2 + depth so the POD stays as is.
  outputView = 4,
};

inline uint32_t outputWrapMode(uint32_t slot, bool depth = false)
{
  return static_cast<uint32_t>(WrapCanvasViewMode::outputView) + slot * 2 +
         static_cast<uint32_t>(depth);
}
inline bool isOutputWrap(uint32_t mode)
{
  return mode >= static_cast<uint32_t>(WrapCanvasViewMode::outputView);
}
inline uint32_t outputWrapSlot(uint32_t mode)
{
  return (mode - static_cast<uint32_t>(WrapCanvasViewMode::outputView)) / 2;
}
inline bool outputWrapIsDepth(uint32_t mode)
{
  return ((mode - static_cast<uint32_t>(WrapCanvasViewMode::outputView)) & 1) !=
         0;
}

// A script recorded against this size, so replay skips a target that differs.
inline uint32_t packTargetSize(uint32_t width, uint32_t height)
{
  assert(width <= 0xffff && height <= 0xffff);
  return width << 16 | height;
}

struct WrapCanvasViewPOD
{
  ResourceHandle id;
  uint32_t generation;
  // Canvas id, the 2D image id for imageView, or the recorded size packed
  // by packTargetSize for targetView and outputView.
  uint32_t canvasId;
  uint32_t mode; // WrapCanvasViewMode
};

// The consumer clears the slot only when the generation matches, so a stale
// destroy for a recycled id is ignored.
struct DestroyResourcePOD
{
  ResourceHandle handle;
  uint32_t generation;
};

// resolveTarget == kInvalidHandle means none.
struct ColorAttachmentPOD
{
  ResourceHandle view;
  ResourceHandle resolveTarget;
  float clearR;
  float clearG;
  float clearB;
  float clearA;
  LoadOp loadOp;
  StoreOp storeOp;
  uint8_t pad[2];
  uint32_t depthSlice = kDepthSliceUndefined;
};
static_assert(
    sizeof(ColorAttachmentPOD) == 8 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// view == kInvalidHandle means no depth stencil attachment.
struct DepthStencilAttachmentPOD
{
  ResourceHandle view;
  float depthClearValue;
  uint32_t stencilClearValue;
  LoadOp depthLoadOp;
  StoreOp depthStoreOp;
  LoadOp stencilLoadOp;
  StoreOp stencilStoreOp;
};
static_assert(
    sizeof(DepthStencilAttachmentPOD) == 4 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// Fixed 4 slot color array keeps the command a flat POD.
struct BeginRenderPassCmd
{
  BlobRef label; // absent when the pass carries none
  uint32_t colorCount;
  ColorAttachmentPOD colors[4];
  DepthStencilAttachmentPOD depthStencil;
  uint32_t multiview;
};
static_assert(
    sizeof(BeginRenderPassCmd) == 42 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

struct SetPipelineCmd
{
  ResourceHandle pipeline;
};

struct SetVertexBufferCmd
{
  uint32_t slot;
  ResourceHandle buffer;
  uint32_t offset;
};

// pad trails the real fields so a brace init can leave it out.
struct SetIndexBufferCmd
{
  ResourceHandle buffer;
  uint32_t offset;
  IndexFormat format;
  uint8_t pad[3];
};
static_assert(
    sizeof(SetIndexBufferCmd) == 3 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// Dynamic offsets live in the blob arena at dynamicOffsetStart.
struct SetBindGroupCmd
{
  uint32_t groupIndex;
  ResourceHandle bindGroup;
  uint64_t dynamicOffsetStart;
  uint32_t dynamicOffsetCount;
  uint32_t pad;
};
static_assert(
    sizeof(SetBindGroupCmd) == 6 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

struct SetViewportCmd
{
  float x;
  float y;
  float width;
  float height;
  float minDepth;
  float maxDepth;
};

struct SetScissorRectCmd
{
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
};

struct SetStencilReferenceCmd
{
  uint32_t ref;
};

struct SetBlendColorCmd
{
  float r;
  float g;
  float b;
  float a;
};

struct DrawCmd
{
  uint32_t vertexCount;
  uint32_t instanceCount;
  uint32_t firstVertex;
  uint32_t firstInstance;
};

struct DrawIndexedCmd
{
  uint32_t indexCount;
  uint32_t instanceCount;
  uint32_t firstIndex;
  int32_t baseVertex;
  uint32_t firstInstance;
};

// A draw whose arguments the GPU reads from `buffer` at `offset`.
struct DrawIndirectCmd
{
  ResourceHandle buffer;
  uint32_t offset;
  uint32_t indexed; // 0 or 1
};

struct BeginComputePassCmd
{
  BlobRef label; // absent when the pass carries none
};

struct DispatchWorkgroupsCmd
{
  uint32_t x;
  uint32_t y;
  uint32_t z;
};

// A dispatch whose counts the GPU reads from `buffer` at `offset`.
struct DispatchIndirectCmd
{
  ResourceHandle buffer;
  uint32_t offset;
};

// A box of texels copied between two texture levels.
struct CopyTextureCmd
{
  ResourceHandle source;
  ResourceHandle destination;
  uint32_t sourceMip;
  uint32_t destinationMip;
  uint32_t sourceOrigin[3];
  uint32_t destinationOrigin[3];
  uint32_t size[3];
};
static_assert(
    sizeof(CopyTextureCmd) == 13 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// Bytes copied between two buffers.
struct CopyBufferCmd
{
  ResourceHandle source;
  ResourceHandle destination;
  uint32_t sourceOffset;
  uint32_t destinationOffset;
  uint32_t size;
};

// A buffer's bytes handed to the read that `ticket`, a BufferReadTicket
// among the frame's real resources, holds.
struct ReadBufferCmd
{
  ResourceHandle buffer;
  ResourceHandle ticket;
  uint32_t offset;
  uint32_t size;
};

// A box of texels copied from a texture level into a buffer.
struct CopyTextureToBufferCmd
{
  ResourceHandle source;
  ResourceHandle destination;
  uint32_t mip;
  uint32_t origin[3];
  uint32_t size[3];
  uint32_t offset;
  uint32_t bytesPerRow;
  uint32_t rowsPerImage;
};
static_assert(
    sizeof(CopyTextureToBufferCmd) == 12 * sizeof(uint32_t),
    "wire POD must be pointer-free and padding-free");

// Intentionally no union node type; readers switch on CommandType and memcpy
// the POD, avoiding the union's worst case padding.

// Opcode to payload table, one X(opcode, POD, DescPOD) per command; void
// means no payload in that slot. make* carries MakeResourcePOD then its
// descriptor. Every size a skip walk uses derives from here, so a new command
// cannot desync it. Blobs ride separately and never affect sizes.
#define RIVE_ORE_CMD_TABLE(X)                                                  \
  X(beginRenderPass, BeginRenderPassCmd, void)                                 \
  X(setPipeline, SetPipelineCmd, void)                                         \
  X(setVertexBuffer, SetVertexBufferCmd, void)                                 \
  X(setIndexBuffer, SetIndexBufferCmd, void)                                   \
  X(setBindGroup, SetBindGroupCmd, void)                                       \
  X(setViewport, SetViewportCmd, void)                                         \
  X(setScissorRect, SetScissorRectCmd, void)                                   \
  X(setStencilReference, SetStencilReferenceCmd, void)                         \
  X(setBlendColor, SetBlendColorCmd, void)                                     \
  X(draw, DrawCmd, void)                                                       \
  X(drawIndexed, DrawIndexedCmd, void)                                         \
  X(finish, void, void)                                                        \
  X(makeBuffer, MakeResourcePOD, BufferDescPOD)                                \
  X(makeTexture, MakeResourcePOD, TextureDescPOD)                              \
  X(makeSampler, MakeResourcePOD, SamplerDescPOD)                              \
  X(makeShaderModule, MakeResourcePOD, ShaderModuleDescPOD)                    \
  X(makeBindGroupLayout, MakeResourcePOD, BindGroupLayoutDescPOD)              \
  X(makeTextureView, MakeResourcePOD, TextureViewDescPOD)                      \
  X(makePipeline, MakeResourcePOD, PipelineDescPOD)                            \
  X(makeBindGroup, MakeResourcePOD, BindGroupDescPOD)                          \
  X(bufferUpdate, BufferUpdatePOD, void)                                       \
  X(textureUpload, TextureUploadPOD, void)                                     \
  X(destroyResource, DestroyResourcePOD, void)                                 \
  X(wrapCanvasView, WrapCanvasViewPOD, void)                                   \
  X(beginComputePass, BeginComputePassCmd, void)                               \
  X(setComputePipeline, SetPipelineCmd, void)                                  \
  X(dispatchWorkgroups, DispatchWorkgroupsCmd, void)                           \
  X(makeComputePipeline, MakeResourcePOD, ComputePipelineDescPOD)              \
  X(drawIndirect, DrawIndirectCmd, void)                                       \
  X(dispatchWorkgroupsIndirect, DispatchIndirectCmd, void)                     \
  X(copyTexture, CopyTextureCmd, void)                                         \
  X(copyBuffer, CopyBufferCmd, void)                                           \
  X(readBuffer, ReadBufferCmd, void)                                           \
  X(copyTextureToBuffer, CopyTextureToBufferCmd, void)

namespace detail
{
template <typename POD> constexpr size_t orePayloadSizeOfPOD()
{
  return sizeof(POD);
}
template <> constexpr size_t orePayloadSizeOfPOD<void>() { return 0; }
} // namespace detail

constexpr size_t orePayloadSizeOf(CommandType c)
{
  switch (c)
  {
#define RIVE_ORE_CMD_SIZE_CASE(cmd, POD, DESC)                                 \
  case CommandType::cmd:                                                       \
    return detail::orePayloadSizeOfPOD<POD>() +                                \
           detail::orePayloadSizeOfPOD<DESC>();
    RIVE_ORE_CMD_TABLE(RIVE_ORE_CMD_SIZE_CASE)
#undef RIVE_ORE_CMD_SIZE_CASE
  }
  return 0;
}

// True for a command that claims a resource id: every make, read off the
// table so a new one cannot be missed, and a wrap. Replay takes a fresh id
// only in the order ids were minted.
constexpr bool mintsResource(CommandType c)
{
  switch (c)
  {
#define RIVE_ORE_CMD_MINTS_CASE(cmd, POD, DESC)                                \
  case CommandType::cmd:                                                       \
    return std::is_same<POD, MakeResourcePOD>::value ||                        \
           std::is_same<POD, WrapCanvasViewPOD>::value;
    RIVE_ORE_CMD_TABLE(RIVE_ORE_CMD_MINTS_CASE)
#undef RIVE_ORE_CMD_MINTS_CASE
  }
  return false;
}

// Hands on what a pass wrote, so a frame that holds its passes holds these.
constexpr bool carriesPassOutput(CommandType c)
{
  return c == CommandType::copyTexture || c == CommandType::copyBuffer ||
         c == CommandType::copyTextureToBuffer || c == CommandType::readBuffer;
}

// Pass level, as opposed to the resource lifecycle interleaved with them.
constexpr bool isPassCommand(CommandType c)
{
  switch (c)
  {
    case CommandType::beginRenderPass:
    case CommandType::setPipeline:
    case CommandType::setVertexBuffer:
    case CommandType::setIndexBuffer:
    case CommandType::setBindGroup:
    case CommandType::setViewport:
    case CommandType::setScissorRect:
    case CommandType::setStencilReference:
    case CommandType::setBlendColor:
    case CommandType::draw:
    case CommandType::drawIndexed:
    case CommandType::finish:
    case CommandType::beginComputePass:
    case CommandType::setComputePipeline:
    case CommandType::dispatchWorkgroups:
    case CommandType::drawIndirect:
    case CommandType::dispatchWorkgroupsIndirect:
      return true;
    default:
      return false;
  }
}

} // namespace rive::ore::cmd
