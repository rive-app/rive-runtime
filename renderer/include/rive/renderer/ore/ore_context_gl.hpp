/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_context.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct GLCapabilities;

namespace rive::gpu
{
class TextureRenderTargetGL;
} // namespace rive::gpu

// Note: load_gles_extensions.hpp (glad) is intentionally NOT included here.
// The private GL state only needs 'int' (GLint is always int), keeping this
// header free of glad so it can be included without glad in the search path.

namespace rive::ore
{

class RenderPassGL;
class BindGroupGL;
class TextureGL;
class PipelineGL;
class BufferGL;
struct GLArriving;

// GL names whose build was still running when their object died. ANGLE waits
// for a running build before it deletes one, so these wait for a poll.
struct ParkedGLNames
{
  std::vector<unsigned int> programs;
  std::vector<unsigned int> shaders;
  // Once the context is gone nothing polls, so names are deleted at once.
  bool contextAlive = true;
};

class ContextGL : public Context
{
public:
  // Compute stays off without `capabilities`.
  static std::unique_ptr<ContextGL> Make(
      const GLCapabilities* capabilities = nullptr);

  ~ContextGL() override;

  /**
   * Discards framebuffer objects cached by completed Ore render passes.
   *
   * This must be called with the owning GL context current and with no Ore
   * render pass active. Cached VAOs are unaffected because they do not
   * reference framebuffer or drawable state.
   */
  void invalidateScratchFramebuffers();

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override;
  rcp<Texture> makeTexture(const TextureDesc& desc) override;
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override;
  rcp<Sampler> makeSampler(const SamplerDesc& desc) override;
  rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc& desc) override;
  rcp<BindGroupLayout> makeBindGroupLayout(
      const BindGroupLayoutDesc& desc) override;
  rcp<Pipeline> makePipeline(
      const PipelineDesc& desc,
      std::string* outError = nullptr) override;
  rcp<BindGroup> makeBindGroup(const BindGroupDesc& desc) override;

  std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError = nullptr) override;
  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override;
#ifdef RIVE_DESKTOP_GL
  bool copyTextureImpl(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError) override;
#endif

  bool copyTextureToBufferImpl(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout,
      std::string* outError) override;
  bool copyBufferImpl(
      Buffer* source,
      uint32_t sourceOffset,
      Buffer* destination,
      uint32_t destinationOffset,
      uint32_t size,
      std::string* outError) override;
  bool readBufferImpl(
      Buffer* buffer,
      uint32_t offset,
      uint32_t size,
      const rcp<BufferRead>& read,
      std::string* outError) override;
  void earlierFramesSubmitted() override;
  void beginFrame(const FrameDescriptor&) override;
  void endFrame() override;
  void waitForGPU() override;
  void flushGpuPassTimings() override;

  // GL stays on per pass inline replay: it has no command buffer so no
  // natural frame boundary drain, and the ore frame is not reliably driven.
  // TODO: whole frame GL deferral.
  bool usesDeferredFrameReplay() const override { return false; }

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget* target) override;
  // Leaves the framebuffer bindings changed.
  bool copyLayerToCanvas(
      Texture* source,
      uint32_t layer,
      gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) override;

  ShaderTarget shaderTarget() const override { return ShaderTarget::glsl; }

  bool defersBuildChecks() const override { return m_parallelShaderCompile; }
  bool neverWaitsOnBuilds() const override
  {
    return m_parallelShaderCompile && m_neverWaitsOnBuilds;
  }
  BuildStatus pipelineStatus(
      Pipeline* pipeline,
      bool wait,
      std::string* outError) override;

  void reapParkedBuilds() override;
  bool hasParkedBuilds() const override
  {
    return !m_parked->programs.empty() || !m_parked->shaders.empty();
  }

  // On in a browser (RIVE_WEBGL); tests turn it on natively.
  void setNeverWaitsOnBuilds(bool never) { m_neverWaitsOnBuilds = never; }

  ContextGL(const ContextGL&) = delete;
  ContextGL& operator=(const ContextGL&) = delete;

protected:
  rcp<ComputePipeline> makeComputePipelineImpl(
      const ComputePipelineDesc& desc,
      std::string* outError) override;

private:
  friend class RenderPassGL;
  friend class ComputePassGL;
  friend class BufferGL;
  friend class BindGroupGL;
  friend class TextureGL;

  ContextGL() : Context(nullptr) {}

  // No compute pass begins outside a frame.
  bool m_glFrameOpen = false;
  bool m_glComputeOpen = false;
  bool glPassOpen() const { return m_scratchFBOLent || m_glComputeOpen; }

  rcp<TextureView> glWrapTarget(gpu::TextureRenderTargetGL* target);

  // Reads the link status, then fixes up bindings or fills outError.
  BuildStatus finishLink(
      PipelineGL* pipeline,
      ShaderModule* vsModule,
      ShaderModule* fsModule,
      std::string* outError);

  GLBindingPoints m_bindingPoints;

  // KHR_parallel_shader_compile: builds run off-thread and can be polled.
  bool m_parallelShaderCompile = false;
  bool m_neverWaitsOnBuilds = false;
  // Shared with the objects that park into it, which can outlive the context.
  std::shared_ptr<ParkedGLNames> m_parked = std::make_shared<ParkedGLNames>();

  // An incomplete framebuffer repeats every frame; print each message once.
  std::string m_lastReportedError;

  // Attachment sets already found complete. Checking again is a GPU sync on
  // WebGL, and a scene reattaches the same sets every frame.
  std::unordered_set<uint64_t> m_completeAttachmentKeys;

  // ── Scratch pass objects ───────────────────────────────────────────
  //
  // A pass's FBO and VAO carry nothing between passes: the FBO is
  // reattached from the descriptor every time and the VAO exists only to
  // keep Ore's attrib state off the host renderer's. Minting a pair per
  // pass therefore burns two GL names per pass, and on WebGL emscripten
  // never recycles a name, so a replayed frame ratchets GL.framebuffers
  // and GL.vaos for the life of the page. One of each per context is
  // enough, because Ore has exactly one pass open at a time. A pass that
  // opens while the pair is out on loan still mints its own, so nesting
  // stays correct rather than aliasing one FBO across two passes.
  //
  // These are GLuints; the header stays free of glad (see note above).
  unsigned int acquireScratchFBO();
  unsigned int acquireScratchVAO();
  unsigned int scratchResolveFBO();
  // The copy a shader reads in place of multisampled `texture`, made on its
  // first use holding what has been drawn so far.
  TextureGL* resolvedCopy(TextureGL* texture);
  // Blits the bound read framebuffer's attachment at `point` into `texture`,
  // a sample a pixel.
  void resolveAttachment(
      unsigned int point,
      unsigned int texture,
      uint32_t width,
      uint32_t height);
  void releaseScratchFBO(uint32_t colorCount, unsigned int depthAttachment);
  // Zeroes the new textures but for what the clears of a pass with a
  // `complete` framebuffer fill.
  void glZeroNewTextures(const RenderPassDesc& desc, bool complete);
  void glZeroRenderbuffer(TextureGL* texture);
  // Readback buffers with texels still to land, and the reads that wait.
  std::vector<rcp<Buffer>> m_glLanding;
  struct GLWaitingRead
  {
    rcp<Buffer> buffer;
    uint32_t offset;
    uint32_t size;
    rcp<BufferRead> read;
  };
  std::vector<GLWaitingRead> m_glWaitingReads;
  // Queues `copy` to land in readback buffer `to` once the GPU is done.
  void glArrive(BufferGL* to, GLArriving&& copy);
  // False while the GPU has yet to fill a pack buffer.
  bool glLand(BufferGL* buffer);
  void glSettleReads();
  // Per pass elapsed time behind gpuProfiling(), where the driver has timer
  // queries. One query a pass; a frame publishes once all of its have
  // landed.
  struct GLProfileFrame
  {
    uint64_t tag = 0;
    std::vector<std::pair<unsigned int, std::string>> passes;
  };
  bool m_glTimerQueries = false;
  // The GLES extension also says when a timing was interrupted.
  bool m_glTimerDisjoint = false;
  bool m_glProfileFrameOpen = false;
  // Only one elapsed time query runs at a time.
  bool m_glProfileQueryActive = false;
  bool m_glProfileUnavailableWarned = false;
  GLProfileFrame m_glProfileFrame;
  std::vector<GLProfileFrame> m_glProfileSubmitted; // oldest first
  std::vector<unsigned int> m_glProfileIdle;        // queries to reuse
  void glBeginProfileFrame();
  // Starts timing a pass; returns its query, or 0 when it goes unmeasured.
  unsigned int glBeginProfilePass(std::string label);
  void glEndProfilePass(unsigned int query);
  // Publishes the frames whose queries have landed; `wait` blocks for the
  // rest.
  void glResolveProfileFrames(bool wait);

  // Formats found to read back. Asking again is a GPU sync on WebGL.
  uint64_t m_glReadableFormats = 0;
  void releaseScratchVAO();

  unsigned int m_scratchFBO = 0;
  unsigned int m_scratchVAO = 0;
  unsigned int m_scratchResolveFBO = 0;
  bool m_scratchFBOLent = false;
  bool m_scratchVAOLent = false;
  // What the last borrower attached, so the next one is handed an FBO as
  // empty as a freshly minted one and cannot inherit a stale attachment.
  uint32_t m_scratchFBOColorCount = 0;
  unsigned int m_scratchFBODepthAttachment = 0; // GLenum, 0 when none

  // GL state tracking for save/restore at frame boundaries.
  // NOTE: GL_ELEMENT_ARRAY_BUFFER is intentionally excluded — it is VAO
  // state, so restoring the VAO implicitly restores the element buffer.
  struct GLSavedState
  {
    int program = 0;
    int arrayBuffer = 0;
    int uniformBuffer = 0;
    int framebuffer = 0;
    int vertexArray = 0;
  } m_savedState;
};

} // namespace rive::ore
