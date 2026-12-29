/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_command_buffer.hpp"
#include "rive/renderer/ore/cmd/ore_commands.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <vector>

// One frame of the ore stream made to stand alone: the commands that recreate
// every resource live when the frame began, then the frame itself. A tool
// reads or replays it with no session behind it.
namespace rive::ore::cmd
{

// A stream a capture is assembled into.
class CaptureStream : public rive::cmd::CommandByteStream
{
public:
  void opcode(CommandType type) { writeRaw(&type, sizeof(type)); }

  template <typename POD> void payload(const POD& pod)
  {
    static_assert(std::is_trivially_copyable<POD>::value);
    writeRaw(&pod, sizeof(pod));
  }

  BlobRef blob(Span<const uint8_t> bytes)
  {
    uint32_t size = static_cast<uint32_t>(bytes.size());
    return {appendBlob(bytes.data(), size), size, 0};
  }
};

// Copies a blob out of the stream being read and points its reference at the
// copy.
struct BlobMover
{
  const OreCommandReader& from;
  CaptureStream& to;

  void operator()(BlobRef& ref) const
  {
    if (ref.absent())
    {
      return;
    }
    Span<const uint8_t> bytes = from.blobAt(ref.offset, ref.size);
    ref = bytes.size() == ref.size ? to.blob(bytes) : kNoBlob;
  }
};

// Deleted for a payload not listed below, so a new command has to say which
// blobs it carries before a capture can hold it.
template <typename POD> void moveBlobs(POD&, const BlobMover&) = delete;

#define RIVE_ORE_NO_BLOBS(POD)                                                 \
  inline void moveBlobs(POD&, const BlobMover&) {}
RIVE_ORE_NO_BLOBS(MakeResourcePOD)
RIVE_ORE_NO_BLOBS(TextureViewDescPOD)
RIVE_ORE_NO_BLOBS(DestroyResourcePOD)
RIVE_ORE_NO_BLOBS(WrapCanvasViewPOD)
RIVE_ORE_NO_BLOBS(SetPipelineCmd)
RIVE_ORE_NO_BLOBS(SetVertexBufferCmd)
RIVE_ORE_NO_BLOBS(SetIndexBufferCmd)
RIVE_ORE_NO_BLOBS(SetViewportCmd)
RIVE_ORE_NO_BLOBS(SetScissorRectCmd)
RIVE_ORE_NO_BLOBS(SetStencilReferenceCmd)
RIVE_ORE_NO_BLOBS(SetBlendColorCmd)
RIVE_ORE_NO_BLOBS(DrawCmd)
RIVE_ORE_NO_BLOBS(DrawIndexedCmd)
RIVE_ORE_NO_BLOBS(DrawIndirectCmd)
RIVE_ORE_NO_BLOBS(DispatchWorkgroupsCmd)
RIVE_ORE_NO_BLOBS(DispatchIndirectCmd)
RIVE_ORE_NO_BLOBS(CopyTextureCmd)
RIVE_ORE_NO_BLOBS(CopyBufferCmd)
RIVE_ORE_NO_BLOBS(ReadBufferCmd)
RIVE_ORE_NO_BLOBS(CopyTextureToBufferCmd)
#undef RIVE_ORE_NO_BLOBS

inline void moveBlobs(BufferDescPOD& p, const BlobMover& move)
{
  move(p.data);
  move(p.label);
}
inline void moveBlobs(TextureDescPOD& p, const BlobMover& move)
{
  move(p.label);
}
inline void moveBlobs(SamplerDescPOD& p, const BlobMover& move)
{
  move(p.label);
}
inline void moveBlobs(ShaderModuleDescPOD& p, const BlobMover& move)
{
  move(p.code);
  move(p.label);
  move(p.hlslSource);
  move(p.hlslEntryPoint);
  move(p.bindingMapBytes);
  move(p.texSamplerPairBytes);
  move(p.glFixupBytes);
  move(p.entryBindingBytes);
  move(p.workgroupBytes);
  move(p.fragmentOutputBytes);
  move(p.entryRegisterBytes);
  move(p.entrySlotBytes);
}
inline void moveBlobs(BindGroupLayoutDescPOD& p, const BlobMover& move)
{
  move(p.entries);
  move(p.label);
}
inline void moveBlobs(PipelineDescPOD& p, const BlobMover& move)
{
  move(p.vertexEntryPoint);
  move(p.fragmentEntryPoint);
  move(p.bindGroupLayouts);
  move(p.label);
  // Each vertex buffer layout points at a blob of its own.
  Span<const uint8_t> layouts = move.from.blobAt(
      p.vertexBuffers.offset,
      p.vertexBuffers.absent() ? 0 : p.vertexBuffers.size);
  std::vector<VertexBufferLayoutPOD> moved(
      layouts.size() / sizeof(VertexBufferLayoutPOD));
  if (moved.empty())
  {
    move(p.vertexBuffers);
    return;
  }
  size_t size = moved.size() * sizeof(VertexBufferLayoutPOD);
  memcpy(moved.data(), layouts.data(), size);
  for (VertexBufferLayoutPOD& layout : moved)
  {
    move(layout.attributes);
  }
  p.vertexBuffers = move.to.blob(Span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(moved.data()),
      size));
}
inline void moveBlobs(ComputePipelineDescPOD& p, const BlobMover& move)
{
  move(p.entryPoint);
  move(p.bindGroupLayouts);
  move(p.label);
}
inline void moveBlobs(BindGroupDescPOD& p, const BlobMover& move)
{
  move(p.ubos);
  move(p.textures);
  move(p.samplers);
  move(p.label);
  move(p.storageBuffers);
}
inline void moveBlobs(BufferUpdatePOD& p, const BlobMover& move)
{
  move(p.bytes);
}
inline void moveBlobs(TextureUploadPOD& p, const BlobMover& move)
{
  move(p.bytes);
}
inline void moveBlobs(BeginRenderPassCmd& p, const BlobMover& move)
{
  move(p.label);
}
inline void moveBlobs(BeginComputePassCmd& p, const BlobMover& move)
{
  move(p.label);
}
inline void moveBlobs(SetBindGroupCmd& p, const BlobMover& move)
{
  // Dynamic offsets ride as a bare offset and count, not a BlobRef.
  BlobRef offsets = {
      p.dynamicOffsetStart,
      static_cast<uint32_t>(p.dynamicOffsetCount * sizeof(uint32_t)),
      0};
  move(offsets);
  if (offsets.absent())
  {
    p.dynamicOffsetCount = 0;
  }
  p.dynamicOffsetStart = offsets.offset;
}

namespace detail
{
template <typename POD>
void copyPayload(OreCommandReader& reader, CaptureStream& to)
{
  if constexpr (!std::is_void<POD>::value)
  {
    POD pod = reader.read<POD>();
    moveBlobs(pod, BlobMover{reader, to});
    to.payload(pod);
  }
}
} // namespace detail

// Copies the command the reader stands on into `to`, blobs included. False
// for an opcode this build does not know, which ends the walk.
inline bool copyCommand(
    CommandType type,
    OreCommandReader& reader,
    CaptureStream& to)
{
  switch (type)
  {
#define RIVE_ORE_CMD_COPY_CASE(cmd, POD, DESC)                                 \
  case CommandType::cmd:                                                       \
    to.opcode(type);                                                           \
    detail::copyPayload<POD>(reader, to);                                      \
    detail::copyPayload<DESC>(reader, to);                                     \
    return true;
    RIVE_ORE_CMD_TABLE(RIVE_ORE_CMD_COPY_CASE)
#undef RIVE_ORE_CMD_COPY_CASE
  }
  return false;
}

inline void copyStream(
    Span<const uint8_t> commands,
    Span<const uint8_t> blobs,
    CaptureStream& to)
{
  OreCommandReader reader(commands, blobs);
  CommandType type;
  while (reader.next(type) && copyCommand(type, reader, to))
  {
  }
}

// Changes whenever a command is added or a payload changes size, which is
// when a capture written by another build stops being readable.
constexpr uint32_t oreWireHash()
{
  uint32_t hash = 2166136261u;
#define RIVE_ORE_CMD_HASH(cmd, POD, DESC)                                      \
  hash = (hash ^ static_cast<uint32_t>(CommandType::cmd)) * 16777619u;         \
  hash = (hash ^ static_cast<uint32_t>(orePayloadSizeOf(CommandType::cmd))) *  \
         16777619u;
  RIVE_ORE_CMD_TABLE(RIVE_ORE_CMD_HASH)
#undef RIVE_ORE_CMD_HASH
  return hash;
}

// A canvas or image the host owned and a wrap names: the stream holds only
// its id, so a replay needs its size to stand something in for it.
struct HostSurface
{
  uint32_t hostId;
  uint32_t image; // 1 for an image, 0 for a canvas
  uint32_t width;
  uint32_t height;
};

struct OreCapture
{
  std::vector<uint8_t> commands, blobs;
  // Commands before this recreate what was live; the frame follows.
  uint64_t frameBegin = 0;
  // Live resources the GPU wrote, so their contents are not in here.
  std::vector<ResourceHandle> gpuWritten;
  std::vector<HostSurface> hostSurfaces;
  // Its shaders are this kind's, so only such a device replays it.
  ShaderTarget shaderTarget = ShaderTarget::wgsl;
  // The host's own notes about the frame, opaque here.
  std::vector<uint8_t> hostInfo;
};

constexpr uint8_t kCaptureMagic[8] = {'R', 'I', 'V', 'E', 'G', 'P', 'U', 'C'};
constexpr uint32_t kCaptureVersion = 3;

struct CaptureHeader
{
  uint8_t magic[8];
  uint32_t version;
  uint32_t wireHash;
  uint64_t frameBegin;
  uint64_t commandsSize;
  uint64_t blobsSize;
  uint64_t gpuWrittenCount;
  uint64_t hostSurfaceCount;
  uint64_t hostInfoSize;
  uint32_t shaderTarget;
  uint32_t pad;
};
static_assert(sizeof(CaptureHeader) == 72, "file header must be padding-free");

inline void serializeCapture(
    const OreCapture& capture,
    std::vector<uint8_t>& out)
{
  CaptureHeader header{};
  memcpy(header.magic, kCaptureMagic, sizeof(kCaptureMagic));
  header.version = kCaptureVersion;
  header.wireHash = oreWireHash();
  header.frameBegin = capture.frameBegin;
  header.commandsSize = capture.commands.size();
  header.blobsSize = capture.blobs.size();
  header.gpuWrittenCount = capture.gpuWritten.size();
  header.hostSurfaceCount = capture.hostSurfaces.size();
  header.hostInfoSize = capture.hostInfo.size();
  header.shaderTarget = static_cast<uint32_t>(capture.shaderTarget);
  auto append = [&out](const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
  };
  append(&header, sizeof(header));
  append(capture.commands.data(), capture.commands.size());
  append(capture.blobs.data(), capture.blobs.size());
  append(
      capture.gpuWritten.data(),
      capture.gpuWritten.size() * sizeof(ResourceHandle));
  append(
      capture.hostSurfaces.data(),
      capture.hostSurfaces.size() * sizeof(HostSurface));
  append(capture.hostInfo.data(), capture.hostInfo.size());
}

// Null on success, else why the bytes are not a capture this build reads.
inline const char* parseCapture(Span<const uint8_t> bytes, OreCapture& out)
{
  CaptureHeader header{};
  // Every version opens with its magic, version and hash, whatever follows.
  if (bytes.size() >= offsetof(CaptureHeader, frameBegin))
  {
    memcpy(&header, bytes.data(), std::min(bytes.size(), sizeof(header)));
  }
  if (memcmp(header.magic, kCaptureMagic, sizeof(kCaptureMagic)) != 0)
  {
    return "not a GPU capture";
  }
  if (header.version != kCaptureVersion || header.wireHash != oreWireHash())
  {
    return "written by a different version of rive";
  }
  if (bytes.size() < sizeof(header))
  {
    return "truncated";
  }
  // Each size is checked against what is left, so their sum cannot wrap.
  uint64_t left = bytes.size() - sizeof(header);
  const uint8_t* at = bytes.data() + sizeof(header);
  auto take = [&](uint64_t size, const uint8_t*& section) {
    if (size > left)
    {
      return false;
    }
    section = at;
    at += size;
    left -= size;
    return true;
  };
  const uint8_t *commands, *blobs, *written, *surfaces, *hostInfo;
  if (header.gpuWrittenCount > left / sizeof(ResourceHandle) ||
      header.hostSurfaceCount > left / sizeof(HostSurface) ||
      !take(header.commandsSize, commands) || !take(header.blobsSize, blobs) ||
      !take(header.gpuWrittenCount * sizeof(ResourceHandle), written) ||
      !take(header.hostSurfaceCount * sizeof(HostSurface), surfaces) ||
      !take(header.hostInfoSize, hostInfo) ||
      header.frameBegin > header.commandsSize)
  {
    return "truncated";
  }
  out.frameBegin = header.frameBegin;
  out.shaderTarget = static_cast<ShaderTarget>(header.shaderTarget);
  out.commands.assign(commands, commands + header.commandsSize);
  out.blobs.assign(blobs, blobs + header.blobsSize);
  auto entries = [](auto& to, const uint8_t* from, uint64_t count) {
    to.resize(static_cast<size_t>(count));
    if (!to.empty())
    {
      memcpy(to.data(), from, to.size() * sizeof(to[0]));
    }
  };
  entries(out.gpuWritten, written, header.gpuWrittenCount);
  entries(out.hostSurfaces, surfaces, header.hostSurfaceCount);
  out.hostInfo.assign(hostInfo, hostInfo + header.hostInfoSize);
  return nullptr;
}

// Follows the stream frame by frame and keeps what it takes to recreate
// every live resource: its create command, the bytes last written to a
// buffer, the uploads a texture still shows. A destroyed resource stays for
// as long as a live one was made from it. It has to see every frame from the
// first, since a create it missed is a resource it cannot recreate.
class OreCaptureTracker
{
public:
  void consume(Span<const uint8_t> commands, Span<const uint8_t> blobs)
  {
    OreCommandReader reader(commands, blobs);
    CommandType type;
    while (reader.next(type))
    {
      if (mintsResource(type))
      {
        if (!create(type, reader))
        {
          break;
        }
        continue;
      }
      switch (type)
      {
        case CommandType::bufferUpdate:
        {
          auto c = reader.read<BufferUpdatePOD>();
          if (!c.bytes.absent())
          {
            write(c, reader.blobAt(c.bytes.offset, c.bytes.size));
          }
          break;
        }
        case CommandType::textureUpload:
        {
          auto c = reader.read<TextureUploadPOD>();
          if (!c.bytes.absent())
          {
            upload(c, reader.blobAt(c.bytes.offset, c.bytes.size));
          }
          break;
        }
        case CommandType::destroyResource:
        {
          auto c = reader.read<DestroyResourcePOD>();
          Resident* resident = live(c.handle);
          if (resident != nullptr && resident->generation == c.generation)
          {
            destroy(*resident);
          }
          break;
        }
        case CommandType::beginRenderPass:
        {
          auto c = reader.read<BeginRenderPassCmd>();
          for (uint32_t i = 0; i < c.colorCount && i < kMaxColorAttachments;
               ++i)
          {
            markGpuWritten(c.colors[i].view);
            markGpuWritten(c.colors[i].resolveTarget);
          }
          markGpuWritten(c.depthStencil.view);
          break;
        }
        case CommandType::setBindGroup:
          markStorageWritten(reader.read<SetBindGroupCmd>().bindGroup);
          break;
        case CommandType::copyTexture:
          markGpuWritten(reader.read<CopyTextureCmd>().destination);
          break;
        case CommandType::copyBuffer:
          markGpuWritten(reader.read<CopyBufferCmd>().destination);
          break;
        case CommandType::copyTextureToBuffer:
          markGpuWritten(reader.read<CopyTextureToBufferCmd>().destination);
          break;
        default:
          reader.skip(orePayloadSizeOf(type));
          break;
      }
    }
  }

  // What is live now, then the frame about to be consumed.
  OreCapture capture(
      Span<const uint8_t> frameCommands,
      Span<const uint8_t> frameBlobs) const
  {
    std::vector<const Resident*> ordered;
    ordered.reserve(m_made.size());
    for (const auto& made : m_made)
    {
      ordered.push_back(&made.second);
    }
    // Creation order, so every reference names something already made.
    std::sort(
        ordered.begin(),
        ordered.end(),
        [](const Resident* a, const Resident* b) {
          return a->order < b->order;
        });

    OreCapture capture;
    CaptureStream stream;
    // Destroyed residents made so far, which go once what was made from
    // them exists, and before their id is made again.
    std::vector<const Resident*> gone;
    auto destroyGone = [&](ResourceHandle id) {
      for (size_t i = gone.size(); i-- > 0;)
      {
        if (id == kInvalidHandle || gone[i]->id == id)
        {
          stream.opcode(CommandType::destroyResource);
          stream.payload(DestroyResourcePOD{gone[i]->id, gone[i]->generation});
          gone.erase(gone.begin() + i);
        }
      }
    };
    for (const Resident* resident : ordered)
    {
      destroyGone(resident->id);
      copyStream(
          resident->create.commandBytes(),
          resident->create.blobBytes(),
          stream);
      if (resident->writtenEnd > resident->writtenBegin)
      {
        Span<const uint8_t> bytes(
            resident->bytes.data() + resident->writtenBegin,
            resident->writtenEnd - resident->writtenBegin);
        stream.opcode(CommandType::bufferUpdate);
        stream.payload(BufferUpdatePOD{
            resident->id,
            resident->writtenBegin,
            stream.blob(bytes)});
      }
      for (const Upload& upload : resident->uploads)
      {
        TextureUploadPOD pod = upload.pod;
        pod.bytes = stream.blob(
            Span<const uint8_t>(upload.bytes.data(), upload.bytes.size()));
        stream.opcode(CommandType::textureUpload);
        stream.payload(pod);
      }
      if (resident->destroyed)
      {
        gone.push_back(resident);
      }
      else if (resident->gpuWritten)
      {
        capture.gpuWritten.push_back(resident->id);
      }
    }
    destroyGone(kInvalidHandle);
    capture.frameBegin = stream.commandBytes().size();
    copyStream(frameCommands, frameBlobs, stream);
    stream.takeBytes(capture.commands, capture.blobs);
    return capture;
  }

  size_t liveCount() const { return m_live.size(); }

  // A buffer as the stream wrote it. Bytes past `written` and short of
  // `size` are zero. A pass or a copy that wrote it too is not shown.
  struct BufferContents
  {
    Span<const uint8_t> written;
    uint32_t size = 0;
    bool gpuWritten = false;
  };

  // False for what is no live buffer. What it hands back lasts until the
  // next consume.
  bool bufferContents(ResourceHandle handle, BufferContents& out) const
  {
    auto found = m_live.find(handle);
    if (found == m_live.end())
    {
      return false;
    }
    const Resident& buffer = m_made.find(found->second)->second;
    if (buffer.make != CommandType::makeBuffer)
    {
      return false;
    }
    out.size = madeWith(buffer, out.written);
    if (!buffer.bytes.empty())
    {
      out.written = Span<const uint8_t>(
          buffer.bytes.data(),
          buffer.bytes.size());
    }
    out.gpuWritten = buffer.gpuWritten;
    return true;
  }

private:
  struct Upload
  {
    TextureUploadPOD pod;
    std::vector<uint8_t> bytes;
  };

  struct Resident
  {
    ResourceHandle id = kInvalidHandle;
    uint32_t generation = 0;
    uint64_t order = 0;
    CommandType make = CommandType::makeBuffer;
    CaptureStream create;
    // A view's texture, so a pass that draws into the view marks it.
    ResourceHandle texture = kInvalidHandle;
    TextureDescPOD textureDesc{};
    // A buffer's bytes as last written, and the range written at all.
    std::vector<uint8_t> bytes;
    uint32_t writtenBegin = 0;
    uint32_t writtenEnd = 0;
    std::vector<Upload> uploads;
    bool gpuWritten = false;
    // The residents this one was made from, by order, and how many were
    // made from this one.
    std::vector<uint64_t> uses;
    uint32_t users = 0;
    bool destroyed = false;
  };

  Resident* live(ResourceHandle handle)
  {
    auto found = m_live.find(handle);
    return found == m_live.end() ? nullptr
                                 : &m_made.find(found->second)->second;
  }

  void destroy(Resident& resident)
  {
    m_live.erase(resident.id);
    resident.destroyed = true;
    forget(resident.order);
  }

  // Drops a destroyed resident once nothing made from it is left.
  void forget(uint64_t order)
  {
    // A list, since a chain of them can be as long as a file says.
    std::vector<uint64_t> unused{order};
    while (!unused.empty())
    {
      auto found = m_made.find(unused.back());
      unused.pop_back();
      if (found->second.users != 0)
      {
        continue;
      }
      std::vector<uint64_t> uses = std::move(found->second.uses);
      m_made.erase(found);
      for (uint64_t used : uses)
      {
        Resident& resident = m_made.find(used)->second;
        if (--resident.users == 0 && resident.destroyed)
        {
          unused.push_back(used);
        }
      }
    }
  }

  // A buffer's size, and what it was made holding.
  static uint32_t madeWith(const Resident& buffer, Span<const uint8_t>& data)
  {
    OreCommandReader reader = describing(buffer.create);
    auto desc = reader.read<BufferDescPOD>();
    data = desc.data.absent() ? Span<const uint8_t>()
                              : reader.blobAt(desc.data.offset, desc.data.size);
    return desc.size;
  }

  // Past its opcode and its id, at its description.
  static OreCommandReader describing(const CaptureStream& create)
  {
    OreCommandReader reader(create.commandBytes(), create.blobBytes());
    CommandType type;
    reader.next(type);
    reader.read<MakeResourcePOD>();
    return reader;
  }

  // Every resource a create command names.
  template <typename Fn>
  static void forEachUse(CommandType type, const CaptureStream& create, Fn&& fn)
  {
    OreCommandReader reader = describing(create);
    auto handles = [&](const BlobRef& ref) {
      forEachEntry<ResourceHandle>(reader, ref, fn);
    };
    auto buffers = [&](const BlobRef& ref) {
      forEachEntry<UBOEntryPOD>(reader, ref, [&](const UBOEntryPOD& entry) {
        fn(entry.buffer);
      });
    };
    switch (type)
    {
      case CommandType::makeTextureView:
        fn(reader.read<TextureViewDescPOD>().texture);
        break;
      case CommandType::makePipeline:
      {
        auto desc = reader.read<PipelineDescPOD>();
        fn(desc.vertexModule);
        fn(desc.fragmentModule);
        handles(desc.bindGroupLayouts);
        break;
      }
      case CommandType::makeComputePipeline:
      {
        auto desc = reader.read<ComputePipelineDescPOD>();
        fn(desc.module);
        handles(desc.bindGroupLayouts);
        break;
      }
      case CommandType::makeBindGroup:
      {
        auto desc = reader.read<BindGroupDescPOD>();
        fn(desc.layout);
        buffers(desc.ubos);
        buffers(desc.storageBuffers);
        forEachEntry<TexEntryPOD>(
            reader,
            desc.textures,
            [&](const TexEntryPOD& entry) { fn(entry.view); });
        forEachEntry<SampEntryPOD>(
            reader,
            desc.samplers,
            [&](const SampEntryPOD& entry) { fn(entry.sampler); });
        break;
      }
      default:
        break;
    }
  }

  bool create(CommandType type, OreCommandReader& reader)
  {
    Resident made;
    if (!copyCommand(type, reader, made.create) || reader.overrun())
    {
      return false;
    }
    // Every minting payload opens with its id and generation.
    static_assert(
        offsetof(WrapCanvasViewPOD, id) == offsetof(MakeResourcePOD, id) &&
        offsetof(WrapCanvasViewPOD, generation) ==
            offsetof(MakeResourcePOD, generation));
    const uint8_t* payload = made.create.commandBytes().data() + sizeof(type);
    MakeResourcePOD header;
    memcpy(&header, payload, sizeof(header));
    payload += sizeof(header);
    made.id = header.id;
    made.generation = header.generation;
    made.order = m_nextOrder++;
    made.make = type;
    if (type == CommandType::makeTexture)
    {
      memcpy(&made.textureDesc, payload, sizeof(made.textureDesc));
    }
    else if (type == CommandType::makeTextureView)
    {
      TextureViewDescPOD view;
      memcpy(&view, payload, sizeof(view));
      made.texture = view.texture;
    }
    forEachUse(type, made.create, [&](ResourceHandle used) {
      if (Resident* resident = live(used))
      {
        resident->users++;
        made.uses.push_back(resident->order);
      }
    });
    if (Resident* replaced = live(made.id))
    {
      destroy(*replaced);
    }
    m_live[made.id] = made.order;
    m_made.emplace(made.order, std::move(made));
    return true;
  }

  void write(const BufferUpdatePOD& update, Span<const uint8_t> bytes)
  {
    Resident* found = live(update.handle);
    if (found == nullptr || found->make != CommandType::makeBuffer ||
        bytes.size() != update.bytes.size)
    {
      return;
    }
    Resident& buffer = *found;
    uint64_t end = static_cast<uint64_t>(update.offset) + bytes.size();
    Span<const uint8_t> made;
    // A write past the buffer's end lands nowhere.
    if (end > madeWith(buffer, made))
    {
      return;
    }
    if (buffer.bytes.empty())
    {
      // What it was made with shows between the ranges written since.
      buffer.bytes.assign(made.begin(), made.end());
    }
    if (buffer.bytes.size() < end)
    {
      buffer.bytes.resize(static_cast<size_t>(end));
    }
    memcpy(buffer.bytes.data() + update.offset, bytes.data(), bytes.size());
    bool first = buffer.writtenEnd == buffer.writtenBegin;
    buffer.writtenBegin = first ? update.offset
                                : std::min(buffer.writtenBegin, update.offset);
    buffer.writtenEnd = std::max(buffer.writtenEnd, static_cast<uint32_t>(end));
  }

  static uint32_t mipExtent(uint32_t extent, uint32_t mip)
  {
    return std::max<uint32_t>(1, mip < 32 ? extent >> mip : 0);
  }

  void upload(const TextureUploadPOD& pod, Span<const uint8_t> bytes)
  {
    Resident* found = live(pod.handle);
    if (found == nullptr || found->make != CommandType::makeTexture ||
        bytes.size() != pod.bytes.size)
    {
      return;
    }
    Resident& texture = *found;
    const TextureDescPOD& desc = texture.textureDesc;
    uint32_t depth = desc.type == TextureType::texture3D
                         ? mipExtent(desc.depthOrArrayLayers, pod.mipLevel)
                         : 1;
    bool whole = pod.x == 0 && pod.y == 0 && pod.z == 0 &&
                 pod.width >= mipExtent(desc.width, pod.mipLevel) &&
                 pod.height >= mipExtent(desc.height, pod.mipLevel) &&
                 pod.depth >= depth;
    // An upload over the whole level, or over the same box as an earlier
    // one, leaves nothing of that one showing.
    auto hidden = [&](const Upload& earlier) {
      const TextureUploadPOD& e = earlier.pod;
      if (e.mipLevel != pod.mipLevel || e.layer != pod.layer)
      {
        return false;
      }
      return whole || (e.x == pod.x && e.y == pod.y && e.z == pod.z &&
                       e.width == pod.width && e.height == pod.height &&
                       e.depth == pod.depth);
    };
    texture.uploads.erase(
        std::remove_if(texture.uploads.begin(), texture.uploads.end(), hidden),
        texture.uploads.end());
    texture.uploads.push_back(
        {pod, std::vector<uint8_t>(bytes.data(), bytes.data() + bytes.size())});
  }

  void markGpuWritten(ResourceHandle handle)
  {
    Resident* resident = live(handle);
    if (resident == nullptr)
    {
      return;
    }
    resident->gpuWritten = true;
    if (resident->make == CommandType::makeTextureView)
    {
      if (Resident* texture = live(resident->texture))
      {
        texture->gpuWritten = true;
      }
    }
  }

  // A pass of either kind may write what its group binds for writing. A
  // group with no layout says nothing of that, so all its storage counts.
  void markStorageWritten(ResourceHandle bindGroup)
  {
    Resident* group = live(bindGroup);
    if (group == nullptr || group->make != CommandType::makeBindGroup)
    {
      return;
    }
    OreCommandReader reader = describing(group->create);
    auto desc = reader.read<BindGroupDescPOD>();
    std::vector<uint32_t> writableBuffers, storageTextures;
    Resident* layout = live(desc.layout);
    if (layout != nullptr && layout->make == CommandType::makeBindGroupLayout)
    {
      OreCommandReader layoutReader = describing(layout->create);
      forEachEntry<BindGroupLayoutEntry>(
          layoutReader,
          layoutReader.read<BindGroupLayoutDescPOD>().entries,
          [&](const BindGroupLayoutEntry& entry) {
            if (entry.kind == BindingKind::storageBufferRW)
            {
              writableBuffers.push_back(entry.binding);
            }
            else if (entry.kind == BindingKind::storageTexture)
            {
              storageTextures.push_back(entry.binding);
            }
          });
    }
    auto holds = [&](const std::vector<uint32_t>& slots, uint32_t slot) {
      return layout == nullptr ||
             std::find(slots.begin(), slots.end(), slot) != slots.end();
    };
    std::vector<ResourceHandle> written;
    forEachEntry<UBOEntryPOD>(
        reader,
        desc.storageBuffers,
        [&](const UBOEntryPOD& entry) {
          if (holds(writableBuffers, entry.slot))
          {
            written.push_back(entry.buffer);
          }
        });
    forEachEntry<TexEntryPOD>(
        reader,
        desc.textures,
        [&](const TexEntryPOD& entry) {
          Resident* view = live(entry.view);
          Resident* texture = view != nullptr ? live(view->texture) : nullptr;
          if (texture != nullptr && texture->textureDesc.storageBinding &&
              holds(storageTextures, entry.slot))
          {
            written.push_back(entry.view);
          }
        });
    for (ResourceHandle handle : written)
    {
      markGpuWritten(handle);
    }
  }

  template <typename Entry, typename Fn>
  static void forEachEntry(
      const OreCommandReader& reader,
      const BlobRef& entries,
      Fn&& fn)
  {
    if (entries.absent())
    {
      return;
    }
    Span<const uint8_t> bytes = reader.blobAt(entries.offset, entries.size);
    for (size_t at = 0; at + sizeof(Entry) <= bytes.size(); at += sizeof(Entry))
    {
      Entry entry;
      memcpy(&entry, bytes.data() + at, sizeof(entry));
      fn(entry);
    }
  }

  // By creation order: the live, and the destroyed a live one was made from.
  std::unordered_map<uint64_t, Resident> m_made;
  std::unordered_map<ResourceHandle, uint64_t> m_live;
  uint64_t m_nextOrder = 0;
};

// Captures the next frame for whoever asks. The replayer hands it every frame
// it replays, so it has to be bound before the first.
class OreCaptureTap
{
public:
  using Done = std::function<void(OreCapture)>;
  // The size of a canvas or image a wrap names, false when it is gone.
  using HostSize = std::function<
      bool(const WrapCanvasViewPOD&, uint32_t&, uint32_t&)>;

  // Any thread. `done` runs on the replay thread.
  void request(Done done)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_done = std::move(done);
  }

  void onFrame(
      Span<const uint8_t> commands,
      Span<const uint8_t> blobs,
      const HostSize& sizeOf = nullptr,
      ShaderTarget shaderTarget = ShaderTarget::wgsl)
  {
    Done done;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      done.swap(m_done);
    }
    if (done)
    {
      OreCapture capture = m_tracker.capture(commands, blobs);
      capture.shaderTarget = shaderTarget;
      if (sizeOf)
      {
        noteHostSurfaces(capture, sizeOf);
      }
      done(std::move(capture));
    }
    m_tracker.consume(commands, blobs);
  }

  // Destroys the host replays outside any frame.
  void onDestroys(Span<const uint8_t> commands)
  {
    m_tracker.consume(commands, Span<const uint8_t>());
  }

private:
  static void noteHostSurfaces(OreCapture& capture, const HostSize& sizeOf)
  {
    OreCommandReader reader(
        Span<const uint8_t>(capture.commands.data(), capture.commands.size()),
        Span<const uint8_t>());
    CommandType type;
    while (reader.next(type))
    {
      if (type != CommandType::wrapCanvasView)
      {
        reader.skip(orePayloadSizeOf(type));
        continue;
      }
      auto wrap = reader.read<WrapCanvasViewPOD>();
      HostSurface surface{};
      surface.hostId = wrap.canvasId;
      surface.image = wrap.mode ==
                      static_cast<uint32_t>(WrapCanvasViewMode::imageView);
      const bool known = std::any_of(
          capture.hostSurfaces.begin(),
          capture.hostSurfaces.end(),
          [&](const HostSurface& other) {
            return other.hostId == surface.hostId &&
                   other.image == surface.image;
          });
      // A target or output wrap carries its own size.
      if (wrap.mode < static_cast<uint32_t>(WrapCanvasViewMode::targetView) &&
          !known && sizeOf(wrap, surface.width, surface.height))
      {
        capture.hostSurfaces.push_back(surface);
      }
    }
  }

  std::mutex m_mutex;
  Done m_done;
  OreCaptureTracker m_tracker;
};

} // namespace rive::ore::cmd
