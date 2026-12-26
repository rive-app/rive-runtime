#ifndef _RIVE_TEXT_STYLE_PAINT_HPP_
#define _RIVE_TEXT_STYLE_PAINT_HPP_
#include "rive/generated/text/text_style_paint_base.hpp"
#include "rive/shapes/shape_paint_container.hpp"
#include "rive/shapes/shape_paint_path.hpp"
#include "rive/text/text_style_geometry.hpp"
#include "rive/lazy_vector.hpp"
#include <vector>

namespace rive
{
class TextStyleBackground;
class TextStyleDecoration;

class TextStylePaint : public TextStylePaintBase, public ShapePaintContainer
{
public:
  TextStylePaint();
  bool addPath(
      const RawPath& rawPath,
      float opacity,
      const Mat2D* transform = nullptr);
  void rewindPath();
  /// Makes room in this paint's glyph paths (see TextStyleGeometry::reserve).
  void reservePath(size_t verbs, size_t points, bool allOpaque)
  {
    m_geometry.reserve(verbs, points, allOpaque);
  }
  /// [imageBounds] is what a paint image fits to, in the glyphs' space: the
  /// drawing Text's layout box (see Text::glyphSpaceBounds).
  void draw(
      Renderer* renderer,
      const Mat2D& worldTransform,
      const AABB& imageBounds);

  /// Draws [geometry] (some Text's glyphs) with this paint. A paint shared
  /// by several Texts draws each one's own geometry, modulated by that
  /// Text's opacity ([opacityModifier]), without touching its own render
  /// paints; 1 draws this paint's own glyphs as it always has.
  void drawGeometry(
      Renderer* renderer,
      const Mat2D& worldTransform,
      TextStyleGeometry& geometry,
      float opacityModifier,
      const AABB& imageBounds);

  /// Whether this is the paint of a style instance every Text using it
  /// draws (see SharedTextStyle): it never holds any Text's glyphs, each
  /// Text draws its own geometry with it.
  bool isShared() const { return m_isShared; }
  void isShared(bool value) { m_isShared = value; }

  void background(TextStyleBackground* value) { m_background = value; }
  TextStyleBackground* background() const { return m_background; }

  void addDecoration(TextStyleDecoration* value)
  {
    // onAddedDirty can run again for the same object (the editor re-adding
    // it), and a duplicate would draw twice.
    m_decorations.pushUnique(value);
  }
#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
  /// TextStyleDecoration::editorParentChanged calls this when a decoration
  /// leaves this style, or is deleted.
  void removeDecorationForEditor(TextStyleDecoration* value);
#endif
  /// Underlines and strikethroughs, in child order.
  const std::vector<TextStyleDecoration*>& decorations() const
  {
    return m_decorations.view();
  }

  /// A local paint resolves to itself.
  TextStylePaint* resolvedPaint() override { return this; }

  /// Returns the foreground color from the first solid fill, or black if
  /// none.
  ColorInt foregroundColor() const;

  // Implemented for ShapePaintContainer.
  const Mat2D& shapeWorldTransform() const override;
  Component* pathBuilder() override;
  ShapePaintPath* localPath() override { return m_geometry.path(); }
  ShapePaintPath* localClockwisePath() override { return m_geometry.path(); }
  Core* clone() const override;

private:
  Artboard* getArtboard() override { return artboard(); }
  // The glyphs of the Text this paint belongs to.
  TextStyleGeometry m_geometry;
  TextStyleBackground* m_background = nullptr;
  // Most styles have none: 8 bytes until the first one.
  LazyVector<TextStyleDecoration*> m_decorations;
  bool m_isShared = false;
};
} // namespace rive

#endif
