/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/cmd/command_stream.hpp"
#include "rive/renderer/cmd/recording_thread.hpp"
#include "rive/renderer/ore/cmd/ore_commands.hpp"
#include "rive/renderer/gpu_resource.hpp"
#include "rive/refcnt.hpp"
#include "rive/span.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <unordered_map>
#include "rive/renderer/cmd/id_allocator.hpp"
#include <vector>

// A host may define `check` as a macro -- Unreal does -- which would eat the
// RecordingThread calls here. Keep the name resolving to the method, and hand
// the macro back untouched at the end of the header.
#ifdef check
#pragma push_macro("check")
#undef check
#define RIVE_ORE_COMMAND_BUFFER_RESTORE_CHECK
#endif

// Records the ore RenderPass call stream into a flat byte stream (see
// ore_commands.hpp). Upload payloads live in a companion blob arena. Both
// vectors are reused across frames via reset, keeping capacity.
namespace rive::ore::cmd
{

class OreCommandBuffer : public rive::cmd::CommandByteStream
{
public:
  // Claim this stream for the calling thread; every append after it must
  // come from the same one. Deferred producers call it, an inline or
  // backend owned buffer leaves it unbound. Debug only, see RecordingThread.
  void bindRecordingThread() { m_recordingThread.bind(); }

  // When set, capture returns the provider's stable handle instead of a
  // buffer local keep alive index and does not retain the resource here.
  // Only reached for a resource that is not one of the recorder's own
  // deferred objects; those report their handle themselves.
  std::function<ResourceHandle(rive::gpu::GPUResource*)> realHandleProvider;

  // Dedups by pointer so repeated binds cost one ref. Callers must have
  // ruled out a deferred object first: this retains res and hands back an
  // index into the keep alive table, which replay reads as a real resource.
  ResourceHandle capture(rive::gpu::GPUResource* res)
  {
    if (res == nullptr)
    {
      return kInvalidHandle;
    }
    m_recordingThread.check();
    if (realHandleProvider)
    {
      return realHandleProvider(res);
    }
    auto it = m_resourceIds.find(res);
    if (it != m_resourceIds.end())
    {
      return it->second;
    }
    ResourceHandle h = static_cast<ResourceHandle>(m_keepAlive.size());
    m_keepAlive.push_back(rive::ref_rcp(res));
    m_resourceIds.emplace(res, h);
    return h;
  }

  template <typename POD> void append(CommandType type, const POD& pod)
  {
    m_recordingThread.check();
    appendUnchecked(type, pod);
  }

  void appendOpcode(CommandType type)
  {
    m_recordingThread.check();
    writeRaw(&type, sizeof(type));
  }

  // Payload with no opcode, e.g. a make descriptor after its header.
  template <typename POD> void appendPayload(const POD& pod)
  {
    static_assert(std::is_trivially_copyable<POD>::value);
    m_recordingThread.check();
    writeRaw(&pod, sizeof(pod));
  }

  // absent records a null source as distinct from an empty payload.
  BlobRef appendBlobRef(const void* data, uint32_t size, bool absent)
  {
    return appendBlobRef(data, size, absent, size);
  }
  // Only the first copied bytes come from data, the rest are zero.
  BlobRef appendBlobRef(
      const void* data,
      uint32_t size,
      bool absent,
      uint32_t copied)
  {
    if (absent)
    {
      return kNoBlob;
    }
    assert(copied <= size);
    uint64_t offset = appendBlob(data, copied);
    m_blobs.resize(m_blobs.size() + (size - copied), 0);
    return {offset, size, 0};
  }
  // A null pointer maps to absent.
  BlobRef appendStringRef(const char* s)
  {
    if (s == nullptr)
    {
      return kNoBlob;
    }
    uint32_t len = static_cast<uint32_t>(std::strlen(s)) + 1; // include NUL
    return appendBlobRef(s, len, false);
  }

  // Dart finalizers destroy on GC threads, so destroys queue and drain on
  // the recording thread. The erase is generation checked.
  struct PendingDestroy
  {
    ResourceHandle handle;
    uint32_t generation;
    rive::IdAllocator<ResourceHandle>* allocator;
  };

private:
  template <typename POD> void appendUnchecked(CommandType type, const POD& p)
  {
    static_assert(std::is_trivially_copyable<POD>::value);
    writeRaw(&type, sizeof(type));
    writeRaw(&p, sizeof(p));
  }

  void applyDestroy(const PendingDestroy& p)
  {
    // Unchecked: the last drain of a session's life runs from wherever
    // the host posted its teardown, which on threaded wasm is the replay
    // worker rather than the recording thread.
    appendUnchecked(
        CommandType::destroyResource,
        DestroyResourcePOD{p.handle, p.generation});
    if (p.allocator != nullptr)
    {
      p.allocator->release(p.handle, p.generation);
    }
  }

public:
  void queueDestroy(const PendingDestroy& pending)
  {
    std::lock_guard<std::mutex> lock(m_destroyMutex);
    m_pendingDestroys.push_back(pending);
  }

  // The id goes straight back, so the next create in this same stream may
  // retake it. Safe because a consumer replays whole frames in stream order
  // and every resident slot is generation checked: the retake's create
  // stamps a new generation, so this destroy no-ops when it replays and a
  // snapshot recorded before it still resolves its own generation out of its
  // own byte copy.
  void drainDestroys()
  {
    std::vector<PendingDestroy> pending;
    {
      std::lock_guard<std::mutex> lock(m_destroyMutex);
      pending.swap(m_pendingDestroys);
    }
    for (const auto& p : pending)
    {
      applyDestroy(p);
    }
  }

  static bool holds(Span<const ResourceHandle> handles, ResourceHandle handle)
  {
    return std::find(handles.begin(), handles.end(), handle) != handles.end();
  }

  // True when the commands from `from` up to `to` make the buffer `handle`.
  bool makesBuffer(size_t from, size_t to, ResourceHandle handle) const
  {
    assert(from <= to && to <= m_commands.size());
    for (size_t pos = from; pos < to;)
    {
      CommandType type;
      memcpy(&type, m_commands.data() + pos, sizeof(type));
      pos += sizeof(type);
      if (type == CommandType::makeBuffer)
      {
        MakeResourcePOD make;
        memcpy(&make, m_commands.data() + pos, sizeof(make));
        if (make.id == handle)
        {
          return true;
        }
      }
      pos += orePayloadSizeOf(type);
    }
    return false;
  }

  // Moves the commands from `from` on ahead of `to`. Returns their size.
  size_t moveTailAhead(size_t to, size_t from)
  {
    m_recordingThread.check();
    assert(to <= from && from <= m_commands.size());
    std::rotate(
        m_commands.begin() + to,
        m_commands.begin() + from,
        m_commands.end());
    return m_commands.size() - from;
  }

  // A pass that finished inside another moves ahead of it, lifecycle
  // commands between their begins stay put. An update of a buffer in
  // `updated` keeps its place among the enclosing pass's draws unless the
  // nested pass `reads` it. Returns the enclosing begin.
  size_t hoistNestedPass(
      size_t outerBegin,
      size_t innerBegin,
      Span<const ResourceHandle> updated = {},
      Span<const ResourceHandle> reads = {})
  {
    m_recordingThread.check();
    assert(outerBegin < innerBegin && innerBegin <= m_commands.size());
    std::vector<uint8_t> kept, outer;
    // The enclosing begin sits first. Pass commands after it are its own
    // unless inside a nested pass that already settled here.
    int depth = -1;
    size_t pos = outerBegin;
    while (pos < innerBegin)
    {
      CommandType type;
      memcpy(&type, m_commands.data() + pos, sizeof(type));
      size_t size = sizeof(type) + orePayloadSizeOf(type);
      bool own = false;
      if (isPassCommand(type))
      {
        if (type == CommandType::beginRenderPass ||
            type == CommandType::beginComputePass)
        {
          depth++;
        }
        own = depth == 0;
        if (type == CommandType::finish)
        {
          depth--;
        }
      }
      else if (type == CommandType::bufferUpdate && depth == 0)
      {
        BufferUpdatePOD update;
        memcpy(&update, m_commands.data() + pos + sizeof(type), sizeof(update));
        own = holds(updated, update.handle) && !holds(reads, update.handle);
      }
      appendBytes(own ? outer : kept, m_commands.data() + pos, size);
      pos += size;
    }
    assert(pos == innerBegin);
    std::vector<uint8_t> nested(
        m_commands.begin() + innerBegin,
        m_commands.end());
    m_commands.resize(outerBegin);
    appendBytes(m_commands, kept.data(), kept.size());
    appendBytes(m_commands, nested.data(), nested.size());
    appendBytes(m_commands, outer.data(), outer.size());
    return outerBegin + kept.size() + nested.size();
  }

  // Moves the commands from `tail` on ahead of the pass begun at
  // `outerBegin`, and with them, in order, the uploads to the two textures
  // recorded since. Where one of them was made since, its make goes too, and
  // every make before it, as replay takes fresh ids in the order they were
  // minted. Returns the pass's begin.
  size_t hoistWithTextures(
      size_t outerBegin,
      size_t tail,
      ResourceHandle first,
      ResourceHandle second)
  {
    m_recordingThread.check();
    assert(outerBegin < tail && tail <= m_commands.size());
    // The texture a command makes or uploads to, when it is one of the two.
    auto textureAt = [&](size_t pos, CommandType type) {
      const uint8_t* payload = m_commands.data() + pos + sizeof(type);
      ResourceHandle texture = kInvalidHandle;
      if (type == CommandType::makeTexture)
      {
        MakeResourcePOD make;
        memcpy(&make, payload, sizeof(make));
        texture = make.id;
      }
      else if (type == CommandType::textureUpload)
      {
        TextureUploadPOD upload;
        memcpy(&upload, payload, sizeof(upload));
        texture = upload.handle;
      }
      return texture != kInvalidHandle &&
             (texture == first || texture == second);
    };
    auto typeAt = [&](size_t pos) {
      CommandType type;
      memcpy(&type, m_commands.data() + pos, sizeof(type));
      return type;
    };
    // The end of the last make of either texture.
    size_t madeBy = outerBegin;
    for (size_t pos = outerBegin; pos < tail;)
    {
      const CommandType type = typeAt(pos);
      const size_t size = sizeof(type) + orePayloadSizeOf(type);
      if (type == CommandType::makeTexture && textureAt(pos, type))
        madeBy = pos + size;
      pos += size;
    }
    std::vector<uint8_t> moved, kept;
    for (size_t pos = outerBegin; pos < tail;)
    {
      const CommandType type = typeAt(pos);
      const size_t size = sizeof(type) + orePayloadSizeOf(type);
      const bool goes = mintsResource(type) ? pos < madeBy
                                            : textureAt(pos, type);
      appendBytes(goes ? moved : kept, m_commands.data() + pos, size);
      pos += size;
    }
    const std::vector<uint8_t> ahead(
        m_commands.begin() + tail,
        m_commands.end());
    m_commands.resize(outerBegin);
    appendBytes(m_commands, moved.data(), moved.size());
    appendBytes(m_commands, ahead.data(), ahead.size());
    appendBytes(m_commands, kept.data(), kept.size());
    return outerBegin + moved.size() + ahead.size();
  }

  // Keeps capacity for reuse across frames.
  void reset()
  {
    m_recordingThread.check();
    clearBytes();
    m_keepAlive.clear();
    m_resourceIds.clear();
  }

  const std::vector<rcp<rive::gpu::GPUResource>>& keepAlive() const
  {
    return m_keepAlive;
  }

private:
  rive::cmd::RecordingThread m_recordingThread;
  std::mutex m_destroyMutex;
  std::vector<PendingDestroy> m_pendingDestroys;
  std::vector<rcp<rive::gpu::GPUResource>> m_keepAlive;
  std::unordered_map<rive::gpu::GPUResource*, ResourceHandle> m_resourceIds;
};

// Sequential reader shared by backend replay, the silver comparator, and a
// viewer.
using OreCommandReader = rive::cmd::CommandReader<CommandType>;

} // namespace rive::ore::cmd
#ifdef RIVE_ORE_COMMAND_BUFFER_RESTORE_CHECK
#pragma pop_macro("check")
#undef RIVE_ORE_COMMAND_BUFFER_RESTORE_CHECK
#endif
