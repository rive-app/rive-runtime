/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/cmd/ore_command_buffer.hpp"
#include "rive/renderer/ore/cmd/ore_commands.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "rive/renderer/rive_render_image.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

// Consumer half of the ordered ore stream: the resident table plus the
// lifecycle replay arms. Pass arms live in ore_replay.hpp. The table is dense
// and bounded by the live high water mark; a stale destroy for a recycled id
// is dropped by the generation check.
namespace rive::ore::cmd
{

// Tells a new failure from one that repeats every frame. Replay thread.
class FailureRepeats
{
public:
  using Clock = std::chrono::steady_clock;

  // False within kQuiet of the failure last being new, and for one more
  // than the kMost followed.
  bool isNew(const std::string& failure, Clock::time_point now = Clock::now())
  {
    auto said = m_said.find(failure);
    if (said != m_said.end())
    {
      if (now - said->second < kQuiet)
      {
        return false;
      }
      said->second = now;
      return true;
    }
    if (m_said.size() >= kMost)
    {
      for (auto it = m_said.begin(); it != m_said.end();)
      {
        it = now - it->second < kQuiet ? std::next(it) : m_said.erase(it);
      }
      if (m_said.size() >= kMost)
      {
        return false;
      }
    }
    m_said.emplace(failure, now);
    return true;
  }

  static constexpr size_t kMost = 64;
  static constexpr std::chrono::seconds kQuiet{2};

private:
  std::unordered_map<std::string, Clock::time_point> m_said;
};

// Reads the refusal of the one call made in its scope, and puts back an
// earlier refusal that call left alone.
class OwnRefusal
{
public:
  explicit OwnRefusal(Context& ctx) : m_ctx(ctx), m_earlier(ctx.lastError())
  {
    ctx.clearLastError();
  }
  ~OwnRefusal()
  {
    if (m_ctx.lastError().empty() && !m_earlier.empty())
    {
      m_ctx.setLastError("%s", m_earlier.c_str());
    }
  }

private:
  Context& m_ctx;
  std::string m_earlier;
};

inline std::string refusalReason(const std::string& why)
{
  return why.empty() ? "the device refused it" : why;
}

inline std::string describeLabelled(const std::string& what, const char* label)
{
  return label != nullptr && label[0] != 0 ? what + " '" + label + "'" : what;
}

// Slot type tag: one allocator serves every resource type, so an id race
// under churn can put a differently typed object in a referenced slot. A
// kind checked lookup turns that into an unresolved dependency instead of a
// garbage cast.
enum class OreKind : uint8_t
{
  none,
  buffer,
  texture,
  textureView,
  sampler,
  shaderModule,
  bindGroupLayout,
  pipeline,
  bindGroup,
  computePipeline,
};

struct OreResident
{
  std::vector<rcp<rive::gpu::GPUResource>> objects;
  std::vector<uint32_t> generations;
  std::vector<OreKind> kinds;
  // Why a slot is null — label plus reason captured when a make fails or
  // is skipped — so pass replay names the resource, not a bare handle.
  struct FailureNote
  {
    std::string text;
    // The host has yet to ready it, which only stderr hears of.
    bool notReady;
  };
  std::unordered_map<ResourceHandle, FailureNote> failureNotes;

  void noteFailure(ResourceHandle id, std::string note, bool notReady = false)
  {
    failureNotes[id] = {std::move(note), notReady};
  }
  const char* failureNote(ResourceHandle id) const
  {
    auto it = failureNotes.find(id);
    return it != failureNotes.end() ? it->second.text.c_str() : nullptr;
  }
  bool notReady(ResourceHandle id) const
  {
    auto it = failureNotes.find(id);
    return it != failureNotes.end() && it->second.notReady;
  }

  // Where the recording thread hears of a failure, when it listens.
  ReplayFailures* failures = nullptr;
  FailureRepeats repeats;
  void fail(std::string message, bool notReady = false)
  {
    if (!repeats.isNew(message))
    {
      return;
    }
    if (failures != nullptr && !notReady)
    {
      failures->add(std::move(message));
    }
    else
    {
      ReplayFailures::say(message);
    }
  }

  void set(
      ResourceHandle id,
      rcp<rive::gpu::GPUResource> obj,
      uint32_t generation,
      OreKind kind)
  {
    // Ids recycle across generations; any new make supersedes the note,
    // which the instrumented makes re-record after this set.
    failureNotes.erase(id);
    if (id > objects.size())
    {
      // The producer mints ids sequentially, so a fresh id may only
      // append. Anything further ahead is a corrupt stream.
      assert(false);
      return;
    }
    if (id == objects.size())
    {
      objects.push_back(std::move(obj));
      generations.push_back(generation);
      kinds.push_back(kind);
      return;
    }
    objects[id] = std::move(obj);
    generations[id] = generation;
    kinds[id] = kind;
  }
  void destroy(ResourceHandle id, uint32_t generation)
  {
    if (id < objects.size() && generations[id] == generation)
    {
      objects[id] = nullptr;
      failureNotes.erase(id);
      stopBuilding(id);
    }
  }
  rive::gpu::GPUResource* get(ResourceHandle id) const
  {
    return id < objects.size() ? objects[id].get() : nullptr;
  }
  rive::gpu::GPUResource* getAs(ResourceHandle id, OreKind kind) const
  {
    return id < objects.size() && kinds[id] == kind ? objects[id].get()
                                                    : nullptr;
  }
  // Make replay skips live slots, so repeated replays do not recompile.
  bool alive(ResourceHandle id, uint32_t generation) const
  {
    return id < objects.size() && objects[id] != nullptr &&
           generations[id] == generation;
  }

  // A wrapped host target must not outlive its frame: the host may resize
  // or present the image once the frame ends.
  std::vector<ResourceHandle> frameTargets;
  // The host's numbered outputs for the Ore run being replayed, unset when
  // the run has none.
  std::function<rive::gpu::RenderTarget*(uint32_t slot)> outputTarget;
  std::function<rcp<TextureView>(uint32_t slot)> outputDepth;
  // Preferred over outputTarget where it answers, as for a layered output.
  std::function<rcp<TextureView>(uint32_t slot)> outputColor;
  // The wrapped color outputs of the run with the slot each names, and a
  // bit per slot a replayed pass began on.
  std::vector<std::pair<ResourceHandle, uint32_t>> frameOutputs;
  uint32_t outputsBegun = 0;
  void noteOutputBegun(ResourceHandle view)
  {
    for (const auto& [id, slot] : frameOutputs)
    {
      if (id == view && slot < 32)
      {
        outputsBegun |= 1u << slot;
      }
    }
  }
  void releaseFrameTargets()
  {
    for (ResourceHandle id : frameTargets)
    {
      objects[id] = nullptr;
    }
    frameTargets.clear();
    frameOutputs.clear();
  }

  // Links still running, oldest first, with the name a failure reports.
  struct PendingPipeline
  {
    ResourceHandle id;
    uint32_t generation;
    std::string what;
  };
  std::vector<PendingPipeline> pendingPipelines;
  // Per slot: whether pendingPipelines holds it.
  std::vector<uint8_t> building;

  bool isBuilding(ResourceHandle id) const
  {
    return id < building.size() && building[id] != 0;
  }
  void startBuilding(PendingPipeline p)
  {
    if (p.id >= building.size())
      building.resize(p.id + 1);
    building[p.id] = 1;
    pendingPipelines.push_back(std::move(p));
  }
  void stopBuilding(ResourceHandle id)
  {
    if (!isBuilding(id))
      return;
    building[id] = 0;
    pendingPipelines.erase(
        std::remove_if(
            pendingPipelines.begin(),
            pendingPipelines.end(),
            [id](const PendingPipeline& p) { return p.id == id; }),
        pendingPipelines.end());
  }
};

inline void failMake(
    OreResident& table,
    ResourceHandle id,
    uint32_t generation,
    OreKind kind,
    const std::string& desc,
    const std::string& why)
{
  table.set(id, nullptr, generation, kind);
  std::string note = desc + " failed: " + refusalReason(why);
  table.fail(note);
  table.noteFailure(id, std::move(note));
}

// False while the link runs. A failure lands as a failed make would.
inline bool settlePendingPipeline(
    Context& ctx,
    OreResident& table,
    const OreResident::PendingPipeline& p,
    bool wait)
{
  if (!table.alive(p.id, p.generation))
  {
    return true;
  }
  auto* pipeline = static_cast<Pipeline*>(table.getAs(p.id, OreKind::pipeline));
  std::string why;
  switch (ctx.pipelineStatus(pipeline, wait, &why))
  {
    case BuildStatus::pending:
      return false;
    case BuildStatus::failed:
      failMake(table, p.id, p.generation, OreKind::pipeline, p.what, why);
      break;
    case BuildStatus::ready:
      break;
  }
  return true;
}

// A few per ore run, as each costs driver round trips. Links finish about in
// order, so the first one still running ends the scan.
inline void pollPendingPipelines(Context& ctx, OreResident& table)
{
  ctx.reapParkedBuilds();
  constexpr size_t kMaxSettles = 8;
  auto& pending = table.pendingPipelines;
  const size_t limit = std::min(pending.size(), kMaxSettles);
  size_t settled = 0;
  while (settled < limit &&
         settlePendingPipeline(ctx, table, pending[settled], false))
  {
    table.building[pending[settled].id] = 0;
    ++settled;
  }
  pending.erase(pending.begin(), pending.begin() + settled);
}

// Settles a bound pipeline's build, waiting for it if wait. False while it's
// still building.
inline bool settleBuilding(
    Context& ctx,
    OreResident& table,
    ResourceHandle id,
    bool wait)
{
  if (!table.isBuilding(id))
    return true;
  for (const OreResident::PendingPipeline& p : table.pendingPipelines)
  {
    if (p.id == id)
    {
      if (!settlePendingPipeline(ctx, table, p, wait))
        return false;
      break;
    }
  }
  table.stopBuilding(id);
  return true;
}

// The first bind waits for the link, unless the context never waits. False
// when it failed.
inline bool settlePipelineAtBind(
    Context& ctx,
    OreResident& table,
    ResourceHandle id)
{
  // Ids not building include real flagged ones, which the table never holds.
  if (!table.isBuilding(id))
    return true;
  settleBuilding(ctx, table, id, true);
  return table.getAs(id, OreKind::pipeline) != nullptr;
}

// A flagged id is an already real resource; any other id indexes the resident
// table.
using OreHandleResolve = std::function<rive::gpu::GPUResource*(ResourceHandle)>;

// Kind checked resolve used by makes and passes; real flagged ids stay
// unchecked since the real side table is typed by construction.
using OreKindResolve = std::function<
    rive::gpu::GPUResource*(ResourceHandle, OreKind)>;

// Resolves a shared canvas id to its real RenderCanvas at replay.
using OreCanvasResolve = std::function<rive::gpu::RenderCanvas*(uint32_t)>;

// Resolves a 2D image id to its resident RenderImage at replay.
using OreImageResolve = std::function<rive::RenderImage*(uint32_t)>;

// Resolve a stream reference: a real flagged id hits the caller's side table,
// a bare id the resident table.
inline rive::gpu::GPUResource* resolveOre(
    const OreResident& session,
    const OreHandleResolve& real,
    ResourceHandle h,
    OreKind kind)
{
  if (h == kInvalidHandle)
  {
    return nullptr;
  }
  if (h & kRealResourceFlag)
  {
    return real ? real(h) : nullptr;
  }
  return session.getAs(h, kind);
}

// Recorded strings carry their NUL, so the blob reads in place.
inline const char* blobCString(const OreCommandReader& reader, BlobRef ref)
{
  return ref.absent() ? nullptr
                      : reinterpret_cast<const char*>(
                            reader.blobAt(ref.offset, ref.size).data());
}

// Returns false for a pass command so the caller's pass switch takes it.
inline bool replayOreLifecycle(
    Context& ctx,
    OreResident& table,
    CommandType type,
    OreCommandReader& reader,
    const OreKindResolve& resolve,
    const OreCanvasResolve& canvasAt = {},
    const OreImageResolve& imageAt = {})
{
  auto blob = [&](BlobRef ref) -> Span<const uint8_t> {
    return ref.absent() ? Span<const uint8_t>(nullptr, 0)
                        : reader.blobAt(ref.offset, ref.size);
  };
  auto cstr = [&](BlobRef ref) { return blobCString(reader, ref); };
  auto bytesOf = [&](BlobRef ref) -> const void* {
    return ref.absent() ? nullptr : blob(ref).data();
  };

  // A dependency that should resolve but comes back null was churned under a
  // straddling frame. Skip the make since a null crashes some backends.
  bool unresolvedDep = false;
  auto req = [&](ResourceHandle h, OreKind kind) -> rive::gpu::GPUResource* {
    auto* r = resolve(h, kind);
    if (r == nullptr && h != kInvalidHandle)
    {
      unresolvedDep = true;
    }
    return r;
  };
  auto layoutsAt = [&](const BlobRef& ref, uint32_t count) {
    const ResourceHandle* handles = reinterpret_cast<const ResourceHandle*>(
        blob(ref).data());
    std::vector<BindGroupLayout*> layouts(count);
    for (uint32_t i = 0; i < count; ++i)
    {
      layouts[i] = static_cast<BindGroupLayout*>(
          req(handles[i], OreKind::bindGroupLayout));
    }
    return layouts;
  };
  // The null slot keeps the dense table aligned with minted ids; skipping
  // the set would discard every later make behind the hole.
  auto skipUnresolvedMake = [&](ResourceHandle id,
                                uint32_t generation,
                                const std::string& what,
                                const char* label,
                                bool notReady = false) -> bool {
    std::string note = describeLabelled(what, label) +
                       " skipped, unresolved dependency";
    table.set(id, nullptr, generation, OreKind::none);
    table.fail(note, notReady);
    table.noteFailure(id, std::move(note), notReady);
    return true; // empty slot, downstream draws drop
  };
  // Lands the made object in the table; a null remembers why, so a later
  // bind names the resource instead of a bare handle.
  auto setMade = [&](ResourceHandle id,
                     uint32_t generation,
                     OreKind kind,
                     rcp<rive::gpu::GPUResource> obj,
                     const std::string& what,
                     const char* label,
                     const std::string& why) {
    if (obj == nullptr)
    {
      failMake(table, id, generation, kind, describeLabelled(what, label), why);
      return;
    }
    table.set(id, std::move(obj), generation, kind);
  };

  switch (type)
  {
    case CommandType::makeBuffer:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<BufferDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      BufferDesc d{};
      d.usage = pod.usage;
      d.extraUsage = pod.extraUsage;
      d.size = pod.size;
      d.immutable = pod.immutable;
      d.data = bytesOf(pod.data);
      d.label = cstr(pod.label);
      OwnRefusal refusal(ctx);
      auto buffer = ctx.makeBuffer(d);
      setMade(
          m.id,
          m.generation,
          OreKind::buffer,
          std::move(buffer),
          "buffer of " + std::to_string(d.size) + " bytes",
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::makeTexture:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<TextureDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      TextureDesc d{};
      d.width = pod.width;
      d.height = pod.height;
      d.depthOrArrayLayers = pod.depthOrArrayLayers;
      d.format = pod.format;
      d.type = pod.type;
      d.renderTarget = pod.renderTarget;
      d.storageBinding = pod.storageBinding;
      d.numMipmaps = pod.numMipmaps;
      d.sampleCount = pod.sampleCount;
      d.label = cstr(pod.label);
      OwnRefusal refusal(ctx);
      rcp<Texture> texture;
      if (std::string refused; !validateScriptTexture(&ctx, d, &refused))
        ctx.setLastError("%s", refused.c_str());
      else
        texture = ctx.makeTexture(d);
      setMade(
          m.id,
          m.generation,
          OreKind::texture,
          std::move(texture),
          "texture of " + std::to_string(d.width) + " by " +
              std::to_string(d.height) + " by " +
              std::to_string(d.depthOrArrayLayers),
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::makeSampler:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<SamplerDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      SamplerDesc d{};
      d.minFilter = pod.minFilter;
      d.magFilter = pod.magFilter;
      d.mipmapFilter = pod.mipmapFilter;
      d.wrapU = pod.wrapU;
      d.wrapV = pod.wrapV;
      d.wrapW = pod.wrapW;
      d.compare = pod.compare;
      d.minLod = pod.minLod;
      d.maxLod = pod.maxLod;
      d.maxAnisotropy = pod.maxAnisotropy;
      d.label = cstr(pod.label);
      OwnRefusal refusal(ctx);
      rcp<Sampler> sampler;
      if (std::string refused; !validateSamplerDesc(&ctx, d, &refused))
        ctx.setLastError("%s", refused.c_str());
      else
        sampler = ctx.makeSampler(d);
      setMade(
          m.id,
          m.generation,
          OreKind::sampler,
          std::move(sampler),
          "sampler",
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::makeShaderModule:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<ShaderModuleDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      ShaderModuleDesc d{};
      d.code = bytesOf(pod.code);
      d.codeSize = static_cast<uint32_t>(blob(pod.code).size());
      d.language = pod.language;
      d.stage = pod.stage;
      d.label = cstr(pod.label);
      d.hlslSource = cstr(pod.hlslSource);
      d.hlslSourceSize = static_cast<uint32_t>(blob(pod.hlslSource).size());
      d.hlslEntryPoint = cstr(pod.hlslEntryPoint);
      d.bindingMapBytes = static_cast<const uint8_t*>(
          bytesOf(pod.bindingMapBytes));
      d.bindingMapSize = static_cast<uint32_t>(
          blob(pod.bindingMapBytes).size());
      d.texSamplerPairBytes = static_cast<const uint8_t*>(
          bytesOf(pod.texSamplerPairBytes));
      d.texSamplerPairSize = static_cast<uint32_t>(
          blob(pod.texSamplerPairBytes).size());
      d.glFixupBytes = static_cast<const uint8_t*>(bytesOf(pod.glFixupBytes));
      d.glFixupSize = static_cast<uint32_t>(blob(pod.glFixupBytes).size());
      d.entryBindingBytes = static_cast<const uint8_t*>(
          bytesOf(pod.entryBindingBytes));
      d.entryBindingSize = static_cast<uint32_t>(
          blob(pod.entryBindingBytes).size());
      d.workgroupBytes = static_cast<const uint8_t*>(
          bytesOf(pod.workgroupBytes));
      d.workgroupBytesSize = static_cast<uint32_t>(
          blob(pod.workgroupBytes).size());
      d.fragmentOutputBytes = static_cast<const uint8_t*>(
          bytesOf(pod.fragmentOutputBytes));
      d.fragmentOutputBytesSize = static_cast<uint32_t>(
          blob(pod.fragmentOutputBytes).size());
      d.entryRegisterBytes = static_cast<const uint8_t*>(
          bytesOf(pod.entryRegisterBytes));
      d.entryRegisterSize = static_cast<uint32_t>(
          blob(pod.entryRegisterBytes).size());
      d.entrySlotBytes = static_cast<const uint8_t*>(
          bytesOf(pod.entrySlotBytes));
      d.entrySlotSize = static_cast<uint32_t>(blob(pod.entrySlotBytes).size());
      d.shaderAssetId = pod.shaderAssetId;
      d.deferBuildCheck = true;
      // The note carries full compiler output; deferred recording
      // accepted this module, so replay is where the failure exists.
      OwnRefusal refusal(ctx);
      rcp<ShaderModule> module;
      if (ctx.featuresKnown() && declaresMissingStorageTexture(
                                     ctx.features(),
                                     d.bindingMapBytes,
                                     d.bindingMapSize))
        ctx.setLastError("%s", kNoShaderStorageTextures);
      else
        module = ctx.makeShaderModule(d);
      setMade(
          m.id,
          m.generation,
          OreKind::shaderModule,
          std::move(module),
          "shader module",
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::makeBindGroupLayout:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<BindGroupLayoutDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      BindGroupLayoutDesc d{};
      d.groupIndex = pod.groupIndex;
      d.entryCount = pod.entryCount;
      d.entries = reinterpret_cast<const BindGroupLayoutEntry*>(
          bytesOf(pod.entries));
      d.label = cstr(pod.label);
      OwnRefusal refusal(ctx);
      auto layout = ctx.makeBindGroupLayout(d);
      setMade(
          m.id,
          m.generation,
          OreKind::bindGroupLayout,
          std::move(layout),
          "bind group layout",
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::makeTextureView:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<TextureViewDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      TextureViewDesc d{};
      d.texture = static_cast<Texture*>(req(pod.texture, OreKind::texture));
      d.dimension = pod.dimension;
      d.aspect = pod.aspect;
      d.baseMipLevel = pod.baseMipLevel;
      d.mipCount = pod.mipCount;
      d.baseLayer = pod.baseLayer;
      d.layerCount = pod.layerCount;
      if (unresolvedDep)
        return skipUnresolvedMake(m.id, m.generation, "textureView", nullptr);
      OwnRefusal refusal(ctx);
      auto view = ctx.makeTextureView(d);
      setMade(
          m.id,
          m.generation,
          OreKind::textureView,
          std::move(view),
          "textureView",
          nullptr,
          ctx.lastError());
      return true;
    }
    case CommandType::makePipeline:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<PipelineDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      Span<const uint8_t> vbBlob = blob(pod.vertexBuffers);
      const VertexBufferLayoutPOD*
          vbPods = reinterpret_cast<const VertexBufferLayoutPOD*>(
              vbBlob.data());
      std::vector<VertexBufferLayout> vbs(pod.vertexBufferCount);
      for (uint32_t i = 0; i < pod.vertexBufferCount; ++i)
      {
        vbs[i].stride = vbPods[i].stride;
        vbs[i].stepMode = vbPods[i].stepMode;
        vbs[i].attributeCount = vbPods[i].attributeCount;
        vbs[i].attributes = reinterpret_cast<const VertexAttribute*>(
            blob(vbPods[i].attributes).data());
      }
      std::vector<BindGroupLayout*> bgls = layoutsAt(
          pod.bindGroupLayouts,
          pod.bindGroupLayoutCount);

      PipelineDesc d{};
      d.vertexModule = static_cast<ShaderModule*>(
          req(pod.vertexModule, OreKind::shaderModule));
      d.vertexEntryPoint = cstr(pod.vertexEntryPoint);
      d.fragmentModule = static_cast<ShaderModule*>(
          req(pod.fragmentModule, OreKind::shaderModule));
      d.fragmentEntryPoint = cstr(pod.fragmentEntryPoint);
      d.vertexBuffers = vbs.empty() ? nullptr : vbs.data();
      d.vertexBufferCount = pod.vertexBufferCount;
      d.topology = pod.topology;
      d.indexFormat = pod.indexFormat;
      d.cullMode = pod.cullMode;
      d.winding = pod.winding;
      d.unclippedDepth = pod.unclippedDepth != 0;
      d.multiview = pod.multiview;
      for (uint32_t i = 0; i < 4; ++i)
      {
        d.colorTargets[i] = pod.colorTargets[i];
      }
      d.colorCount = pod.colorCount;
      d.depthStencil = pod.depthStencil;
      d.stencilFront = pod.stencilFront;
      d.stencilBack = pod.stencilBack;
      d.stencilReadMask = pod.stencilReadMask;
      d.stencilWriteMask = pod.stencilWriteMask;
      d.sampleCount = pod.sampleCount;
      d.bindGroupLayouts = bgls.empty() ? nullptr : bgls.data();
      d.bindGroupLayoutCount = pod.bindGroupLayoutCount;
      d.label = cstr(pod.label);
      d.deferBuildCheck = true;
      // Unlabeled pipelines go by their vertex entry point in failures.
      const char* name = d.label != nullptr ? d.label : d.vertexEntryPoint;
      if (unresolvedDep)
        return skipUnresolvedMake(m.id, m.generation, "pipeline", name);
      std::string pipelineError;
      rcp<Pipeline> pipeline;
      if (validateScriptPipeline(&ctx, d, &pipelineError))
        pipeline = ctx.makePipeline(d, &pipelineError);
      const bool linking = pipeline != nullptr && ctx.defersBuildChecks();
      setMade(
          m.id,
          m.generation,
          OreKind::pipeline,
          std::move(pipeline),
          "pipeline",
          name,
          pipelineError);
      if (linking)
      {
        table.startBuilding(
            {m.id, m.generation, describeLabelled("pipeline", name)});
      }
      return true;
    }
    case CommandType::makeComputePipeline:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<ComputePipelineDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      std::vector<BindGroupLayout*> bgls = layoutsAt(
          pod.bindGroupLayouts,
          pod.bindGroupLayoutCount);
      ComputePipelineDesc d{};
      d.module = static_cast<ShaderModule*>(
          req(pod.module, OreKind::shaderModule));
      d.entryPoint = cstr(pod.entryPoint);
      d.bindGroupLayouts = bgls.empty() ? nullptr : bgls.data();
      d.bindGroupLayoutCount = pod.bindGroupLayoutCount;
      d.label = cstr(pod.label);
      const char* name = d.label != nullptr ? d.label : d.entryPoint;
      if (unresolvedDep)
        return skipUnresolvedMake(m.id, m.generation, "compute pipeline", name);
      std::string pipelineError;
      auto pipeline = ctx.makeComputePipeline(d, &pipelineError);
      setMade(
          m.id,
          m.generation,
          OreKind::computePipeline,
          std::move(pipeline),
          "compute pipeline",
          name,
          pipelineError);
      return true;
    }
    case CommandType::makeBindGroup:
    {
      auto m = reader.read<MakeResourcePOD>();
      auto pod = reader.read<BindGroupDescPOD>();
      if (table.alive(m.id, m.generation))
      {
        return true;
      }
      auto bufferEntries = [&](const BlobRef& ref, uint32_t count) {
        const UBOEntryPOD* pods = reinterpret_cast<const UBOEntryPOD*>(
            blob(ref).data());
        std::vector<BindGroupDesc::UBOEntry> entries(count);
        for (uint32_t i = 0; i < count; ++i)
        {
          entries[i].slot = pods[i].slot;
          entries[i].buffer = static_cast<Buffer*>(
              req(pods[i].buffer, OreKind::buffer));
          entries[i].offset = pods[i].offset;
          entries[i].size = pods[i].size;
        }
        return entries;
      };
      std::vector<BindGroupDesc::UBOEntry> ubos = bufferEntries(
          pod.ubos,
          pod.uboCount);
      std::vector<BindGroupDesc::UBOEntry> storage = bufferEntries(
          pod.storageBuffers,
          pod.storageBufferCount);
      const TexEntryPOD* texPods = reinterpret_cast<const TexEntryPOD*>(
          blob(pod.textures).data());
      std::vector<BindGroupDesc::TexEntry> texs(pod.textureCount);
      for (uint32_t i = 0; i < pod.textureCount; ++i)
      {
        texs[i].slot = texPods[i].slot;
        texs[i].view = static_cast<TextureView*>(
            req(texPods[i].view, OreKind::textureView));
      }
      const SampEntryPOD* sampPods = reinterpret_cast<const SampEntryPOD*>(
          blob(pod.samplers).data());
      std::vector<BindGroupDesc::SampEntry> samps(pod.samplerCount);
      for (uint32_t i = 0; i < pod.samplerCount; ++i)
      {
        samps[i].slot = sampPods[i].slot;
        samps[i].sampler = static_cast<Sampler*>(
            req(sampPods[i].sampler, OreKind::sampler));
      }

      BindGroupDesc d{};
      d.layout = static_cast<BindGroupLayout*>(
          req(pod.layout, OreKind::bindGroupLayout));
      d.ubos = ubos.empty() ? nullptr : ubos.data();
      d.uboCount = pod.uboCount;
      d.textures = texs.empty() ? nullptr : texs.data();
      d.textureCount = pod.textureCount;
      d.samplers = samps.empty() ? nullptr : samps.data();
      d.samplerCount = pod.samplerCount;
      d.label = cstr(pod.label);
      d.storageBuffers = storage.empty() ? nullptr : storage.data();
      d.storageBufferCount = pod.storageBufferCount;
      if (unresolvedDep)
        return skipUnresolvedMake(m.id, m.generation, "bindGroup", d.label);
      OwnRefusal refusal(ctx);
      auto bindGroup = ctx.makeBindGroup(d);
      setMade(
          m.id,
          m.generation,
          OreKind::bindGroup,
          std::move(bindGroup),
          "bind group",
          d.label,
          ctx.lastError());
      return true;
    }
    case CommandType::bufferUpdate:
    {
      auto pod = reader.read<BufferUpdatePOD>();
      Span<const uint8_t> b = blob(pod.bytes);
      if (auto* buf = static_cast<Buffer*>(
              table.getAs(pod.handle, OreKind::buffer)))
      {
        buf->update(b.data(), static_cast<uint32_t>(b.size()), pod.offset);
      }
      return true;
    }
    case CommandType::textureUpload:
    {
      auto pod = reader.read<TextureUploadPOD>();
      Span<const uint8_t> b = blob(pod.bytes);
      TextureDataDesc d{};
      d.data = b.empty() ? nullptr : b.data();
      d.dataSize = static_cast<uint32_t>(b.size());
      d.bytesPerRow = pod.bytesPerRow;
      d.rowsPerImage = pod.rowsPerImage;
      d.mipLevel = pod.mipLevel;
      d.layer = pod.layer;
      d.x = pod.x;
      d.y = pod.y;
      d.z = pod.z;
      d.width = pod.width;
      d.height = pod.height;
      d.depth = pod.depth;
      if (auto* tex = static_cast<Texture*>(
              table.getAs(pod.handle, OreKind::texture)))
      {
        // Too late for the script: the reason is left where a host looks.
        std::string error;
        if (!tex->upload(d, &error))
        {
          ctx.setLastError("%s", error.c_str());
          table.fail("texture upload refused: " + error);
        }
      }
      return true;
    }
    case CommandType::copyTexture:
    {
      auto cmd = reader.read<CopyTextureCmd>();
      auto* source = static_cast<Texture*>(
          resolve(cmd.source, OreKind::texture));
      auto* destination = static_cast<Texture*>(
          resolve(cmd.destination, OreKind::texture));
      if (source != nullptr && destination != nullptr)
      {
        if (!ctx.copyTextureToTexture(
                {source,
                 cmd.sourceMip,
                 cmd.sourceOrigin[0],
                 cmd.sourceOrigin[1],
                 cmd.sourceOrigin[2]},
                {destination,
                 cmd.destinationMip,
                 cmd.destinationOrigin[0],
                 cmd.destinationOrigin[1],
                 cmd.destinationOrigin[2]},
                {cmd.size[0], cmd.size[1], cmd.size[2]}))
        {
          table.fail(std::string("texture copy refused: ") + ctx.lastError());
        }
      }
      return true;
    }
    case CommandType::copyBuffer:
    {
      auto cmd = reader.read<CopyBufferCmd>();
      auto* source = static_cast<Buffer*>(resolve(cmd.source, OreKind::buffer));
      auto* destination = static_cast<Buffer*>(
          resolve(cmd.destination, OreKind::buffer));
      if (source != nullptr && destination != nullptr)
      {
        if (!ctx.copyBufferToBuffer(
                source,
                cmd.sourceOffset,
                destination,
                cmd.destinationOffset,
                cmd.size))
        {
          table.fail(std::string("buffer copy refused: ") + ctx.lastError());
        }
      }
      return true;
    }
    case CommandType::copyTextureToBuffer:
    {
      auto cmd = reader.read<CopyTextureToBufferCmd>();
      auto* source = static_cast<Texture*>(
          resolve(cmd.source, OreKind::texture));
      auto* destination = static_cast<Buffer*>(
          resolve(cmd.destination, OreKind::buffer));
      if (source != nullptr && destination != nullptr)
      {
        if (!ctx.copyTextureToBuffer(
                {source, cmd.mip, cmd.origin[0], cmd.origin[1], cmd.origin[2]},
                {cmd.size[0], cmd.size[1], cmd.size[2]},
                destination,
                {cmd.offset, cmd.bytesPerRow, cmd.rowsPerImage}))
        {
          table.fail(
              std::string("texture to buffer copy refused: ") +
              ctx.lastError());
        }
      }
      return true;
    }
    case CommandType::readBuffer:
    {
      auto cmd = reader.read<ReadBufferCmd>();
      auto* buffer = static_cast<Buffer*>(resolve(cmd.buffer, OreKind::buffer));
      auto* ticket = static_cast<BufferReadTicket*>(
          resolve(cmd.ticket, OreKind::none));
      if (ticket != nullptr && ticket->read()->claim() &&
          (buffer == nullptr || !ctx.readBuffer(
                                    buffer,
                                    cmd.offset,
                                    cmd.size,
                                    ref_rcp(ticket->read()))))
      {
        ticket->read()->failOnDevice();
      }
      return true;
    }
    case CommandType::wrapCanvasView:
    {
      // The consumer performs the real wrap reserved at record time.
      auto pod = reader.read<WrapCanvasViewPOD>();
      const bool isOutput = isOutputWrap(pod.mode);
      if (isOutput && outputWrapIsDepth(pod.mode))
      {
        rcp<TextureView> depth = table.outputDepth != nullptr
                                     ? table.outputDepth(
                                           outputWrapSlot(pod.mode))
                                     : nullptr;
        if (depth == nullptr ||
            packTargetSize(depth->width(), depth->height()) != pod.canvasId)
        {
          return skipUnresolvedMake(
              pod.id,
              pod.generation,
              "outputDepthView",
              nullptr,
              true);
        }
        table.set(
            pod.id,
            std::move(depth),
            pod.generation,
            OreKind::textureView);
        table.frameTargets.push_back(pod.id);
        return true;
      }
      if (isOutput ||
          pod.mode == static_cast<uint32_t>(WrapCanvasViewMode::targetView))
      {
        const char* what = isOutput ? "outputView" : "targetView";
        rcp<TextureView> wrapped = isOutput && table.outputColor != nullptr
                                       ? table.outputColor(
                                             outputWrapSlot(pod.mode))
                                       : nullptr;
        rive::gpu::RenderTarget* target = nullptr;
        if (wrapped == nullptr)
        {
          target = !isOutput ? ctx.renderTarget()
                   : table.outputTarget != nullptr
                       ? table.outputTarget(outputWrapSlot(pod.mode))
                       : nullptr;
        }
        const uint32_t size = wrapped != nullptr ? packTargetSize(
                                                       wrapped->width(),
                                                       wrapped->height())
                              : target != nullptr ? packTargetSize(
                                                        target->width(),
                                                        target->height())
                                                  : ~pod.canvasId;
        // Recorded again every frame, so a target that is absent or of
        // another size is only awaited.
        if (size != pod.canvasId)
        {
          return skipUnresolvedMake(
              pod.id,
              pod.generation,
              what,
              nullptr,
              true);
        }
        OwnRefusal refusal(ctx);
        if (wrapped == nullptr)
        {
          wrapped = ctx.wrapRenderTarget(target);
        }
        if (wrapped != nullptr)
        {
          table.frameTargets.push_back(pod.id);
          if (isOutput)
          {
            table.frameOutputs.emplace_back(pod.id, outputWrapSlot(pod.mode));
          }
        }
        setMade(
            pod.id,
            pod.generation,
            OreKind::textureView,
            std::move(wrapped),
            what,
            nullptr,
            ctx.lastError());
        return true;
      }
      if (table.alive(pod.id, pod.generation))
      {
        return true;
      }
      if (pod.mode == static_cast<uint32_t>(WrapCanvasViewMode::imageView))
      {
        // A null image, still decoding or churned, leaves the slot
        // empty so downstream draws drop instead of binding a null.
        rive::RenderImage* image = imageAt ? imageAt(pod.canvasId) : nullptr;
        auto* riveImage = image ? lite_rtti_cast<rive::RiveRenderImage*>(image)
                                : nullptr;
        rive::gpu::Texture* tex = riveImage ? riveImage->getTexture() : nullptr;
        OwnRefusal refusal(ctx);
        rcp<TextureView> wrapped;
        if (tex != nullptr)
        {
          wrapped = ctx.wrapRiveTexture(tex, image->width(), image->height());
        }
        else
        {
          // Owns the slot and the note; the set below would erase
          // the note it just recorded.
          return skipUnresolvedMake(
              pod.id,
              pod.generation,
              "wrapImageView",
              nullptr);
        }
        setMade(
            pod.id,
            pod.generation,
            OreKind::textureView,
            std::move(wrapped),
            "wrapImageView",
            nullptr,
            ctx.lastError());
        return true;
      }
      rive::gpu::RenderCanvas* canvas = canvasAt ? canvasAt(pod.canvasId)
                                                 : nullptr;
      if (canvas == nullptr)
      {
        // Not churn, so the pass that binds it names the real cause.
        setMade(
            pod.id,
            pod.generation,
            OreKind::textureView,
            nullptr,
            "wrapCanvasView",
            nullptr,
            "canvas unregistered or unbacked");
        return true;
      }
      rcp<TextureView> wrapped = pod.mode == static_cast<uint32_t>(
                                                 WrapCanvasViewMode::sampleView)
                                     ? ctx.wrapCanvasSampleView(canvas)
                                     : ctx.wrapCanvasTexture(canvas);
      setMade(
          pod.id,
          pod.generation,
          OreKind::textureView,
          std::move(wrapped),
          "wrapCanvasView",
          nullptr,
          "the backend could not wrap the canvas");
      return true;
    }
    case CommandType::destroyResource:
    {
      auto pod = reader.read<DestroyResourcePOD>();
      table.destroy(pod.handle, pod.generation);
      return true;
    }
    default:
      return false; // a pass command
  }
}

// Consumes one command's payload without executing it, for tooling.
inline void skipOreCommand(CommandType type, OreCommandReader& reader)
{
  reader.skip(orePayloadSizeOf(type));
}

} // namespace rive::ore::cmd
