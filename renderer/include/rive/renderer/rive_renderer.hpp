/*
 * Copyright 2022 Rive
 */

#pragma once

#include "rive/block_allocated_stack.hpp"
#include "rive/inlined_vector.hpp"
#include "rive/math/raw_path.hpp"
#include "rive/renderer.hpp"
#include "rive/renderer/gpu.hpp"
#include "rive/renderer/draw.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/rive_renderer_state.hpp"
#include <vector>

namespace rive
{
class GrInnerFanTriangulator;
class RiveRenderPath;
class RiveRenderPaint;

// Renderer implementation for Rive's pixel local storage renderer.
class RiveRenderer : public Renderer
{
public:
  RiveRenderer(gpu::RenderContext*);
  ~RiveRenderer() override;

  void save() override;
  void restore() override;
  void transform(const Mat2D& matrix) override;
  void drawPath(RenderPath*, RenderPaint*) override;
  void clipPath(RenderPath*) override;
  void drawImage(const RenderImage*, ImageSampler, BlendMode, float opacity)
      override;
  void drawImage(
      const RenderImage*,
      ImageSampler,
      BlendMode,
      float opacity,
      float additiveness) override;

  void clipStroke(RenderPath*, const StrokeParams&) override;
  void drawImageMesh(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      BlendMode,
      float opacity) override;
  void drawImageMesh(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      BlendMode,
      float opacity,
      float additiveness) override;
  void drawImageMeshInstanced(
      const RenderImage*,
      ImageSampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      rcp<ImageMeshInstances>) override;
  void modulateOpacity(float opacity) override;
  void modulateColor(ColorInt color, bool replace = false) override;

  bool currentTransform(Mat2D* out) const override
  {
    *out = m_renderStateStack.back().matrix;
    return true;
  }

  bool currentModulatedOpacity(float* out) const override
  {
    *out = m_renderStateStack.back().modulatedOpacity;
    return true;
  }

  // Gives [dst] the clip this renderer currently applies, for a draw
  // re-issued through a fresh renderer. [dst] must be another renderer on the
  // same context with no clip of its own. Its transform is neither used nor
  // changed.
  void copyClipTo(RiveRenderer* dst) const;

  // Gives [dst] the color modulation this renderer currently applies, for
  // the same re-issued draw. The caller re-applies transform and opacity.
  void copyColorModulationTo(RiveRenderer* dst) const;

  // Determines if a path is an axis-aligned rectangle that can be represented
  // by rive::AABB.
  static bool IsAABB(const RawPath&, AABB* result);

#ifdef TESTING
  bool hasClipRect() const
  {
    return m_renderStateStack.back().clipRectInverseMatrix != nullptr;
  }
  const AABB& getClipRect() const { return m_renderStateStack.back().clipRect; }
  const Mat2D& getClipRectMatrix() const
  {
    return m_renderStateStack.back().clipRectMatrix;
  }
  const gpu::ClipRectInverseMatrix* getClipRectInverseMatrix() const
  {
    return m_renderStateStack.back().clipRectInverseMatrix;
  }
  float currentModulatedOpacity() const
  {
    return m_renderStateStack.back().modulatedOpacity;
  }
  ColorInt currentModulatedColor() const
  {
    return m_renderStateStack.back().modulatedColor;
  }
#endif

private:
  // This should be plenty large enough for non-pathological cases (with tons of
  // nested clips) to not have to reallocate the above vector class.
  static constexpr auto DrawBatchListInlineCount = 16;

  // The draw batch list is a container that is unlikely to grow super large and
  // we want to iterate it as a contiguous block of memory, so we'll use a
  // vector.
  using DrawBatchList = InlinedVector<
      gpu::DrawUniquePtr,
      DrawBatchListInlineCount,
      TrivialBlockAllocatorSTLWrapper<gpu::DrawUniquePtr>>;

  enum class ForceClosed : bool
  {
    no,
    yes,
  };

  void clipRectImpl(AABB, const RiveRenderPath* originalPath);
  void clipPathImpl(
      const RiveRenderPath*,
      std::optional<StrokeParams> = {},
      float feather = 0.0f,
      ForceClosed forceClosed = ForceClosed::no,
      IAABB* boundsOut = nullptr);

  // Clips and pushes the given draw to m_context. If the clipped draw is too
  // complex to be supported by the GPU buffers, even after a logical flush,
  // then nothing is drawn.
  void clipAndPushDraw(gpu::DrawUniquePtr);

  // Pushes any necessary clip updates to m_internalDrawBatch and sets the
  // Draw's clipID and clipRectInverseMatrix, if any. Returns failure if the
  // operation failed, at which point the caller should issue a logical flush
  // and try again.
  enum class ApplyClipResult
  {
    success,
    failure,
    fullyClipped,
  };
  [[nodiscard]] ApplyClipResult applyClip(gpu::Draw*, DrawBatchList& stack);

  using RenderState = detail::RiveRendererState;

  // Makes [state]'s clipRectInverseMatrix in the current epoch.
  void makeClipRectInverseMatrix(RenderState& state);

  // A draw's color with this scope's modulation folded in.
  ColorInt modulated(ColorInt color, float opacity) const;

  // Does the current transform collapse an axis (determinant exactly 0)?
  // Then whatever is drawn under it covers no area: strokes and feathers are
  // expanded before the transform, so they collapse too.
  bool transformCollapses() const;

  struct ClipElement
  {
    ClipElement() = default;
    ClipElement(
        const Mat2D&,
        const RiveRenderPath*,
        FillRule,
        IAABB pixelBounds,
        std::optional<StrokeParams>,
        float feather,
        bool forceClosed);
    ~ClipElement();

    void reset(
        const Mat2D&,
        const RiveRenderPath*,
        FillRule,
        IAABB pixelBounds,
        std::optional<StrokeParams>,
        float feather,
        bool forceClosed);
    bool isEquivalent(
        const Mat2D&,
        const RiveRenderPath*,
        std::optional<StrokeParams>,
        float feather,
        bool forceClosed) const;

    Mat2D matrix;
    uint64_t rawPathMutationID;
    AABB pathBounds;
    IAABB pixelBounds;
    rcp<const RiveRenderPath> path;
    FillRule fillRule; // Bc RiveRenderPath fillRule can mutate during the
                       // artboard draw process.
    uint32_t clipID;
    // The context's clipEpoch() when clipID was generated.
    uint32_t clipEpoch;

    std::optional<StrokeParams> stroke;
    float feather;
    bool forceClosed;
  };

  // This value should be large enough that, in practice, we'll never exceed it.
  static constexpr auto ClipStackInlineSize = 16u;
  InlinedVector<ClipElement, ClipStackInlineSize> m_clipStack;

  gpu::RenderContext* const m_context;

  using RendererStateAllocator = BlockPoolAllocatorSTLWrapper<
      RenderState,
      detail::RiveRendererStateStackBlockSize,
      detail::RiveRendererStateStackBlockAlignment>;

  std::shared_ptr<detail::RiveRendererStatePoolAllocator>
      m_renderStateAllocator;

  BlockAllocatedStack<
      RenderState,
      detail::RiveRendererStateBlockElementCount,
      RendererStateAllocator>
      m_renderStateStack;

  // Path of the rectangle [0, 0, 1, 1]. Used to draw images.
  rcp<RiveRenderPath> m_unitRectPath;
};
} // namespace rive
