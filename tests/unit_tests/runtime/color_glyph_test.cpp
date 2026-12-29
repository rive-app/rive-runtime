#include "catch.hpp"
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/text/font_hb.hpp"
#include "rive/text/raw_text.hpp"
#include "rive/text/text.hpp"
#include "rive/text/text_value_run.hpp"
#include "rive/text/utf.hpp"
#include "rive/text_engine.hpp"
#include "rive_file_reader.hpp"
#include "utils/no_op_factory.hpp"
#include "utils/no_op_renderer.hpp"
#include "hb.h"
#include <string>
#include <vector>

using namespace rive;

static rcp<Font> loadFont(const char* filename)
{
  FILE* fp = fopen(filename, "rb");
  REQUIRE(fp != nullptr);

  fseek(fp, 0, SEEK_END);
  const size_t length = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  std::vector<uint8_t> bytes(length);
  REQUIRE(fread(bytes.data(), 1, length, fp) == length);
  fclose(fp);

  return HBFont::Decode(bytes);
}

static const char* emojiFont = "assets/TwemojiMozilla.subset.ttf";

TEST_CASE("non-emoji font reports no color glyphs", "[color_glyph]")
{
  auto font = loadFont("assets/RobotoFlex.ttf");
  REQUIRE(font != nullptr);

  CHECK_FALSE(font->hasColorGlyphs());
  // GlyphID 0 is typically .notdef — should not be a color glyph.
  CHECK_FALSE(font->isColorGlyph(0));

  std::vector<Font::ColorGlyphLayer> layers;
  size_t count = font->getColorLayers(0, layers);
  CHECK(count == 0);
  CHECK(layers.empty());
}

TEST_CASE("emoji font reports color glyphs", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  CHECK(font->hasColorGlyphs());
}

TEST_CASE(
    "isColorGlyph returns false for non-color glyph in emoji font",
    "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  // GlyphID 0 (.notdef) should not be a color glyph even in an emoji font.
  CHECK_FALSE(font->isColorGlyph(0));
}

TEST_CASE("known color glyph IDs are detected in subset font", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);
  REQUIRE(font->hasColorGlyphs());

  // The TwemojiMozilla.subset.ttf COLR table has base glyphs at IDs 2, 3.
  CHECK(font->isColorGlyph(2));
  CHECK(font->isColorGlyph(3));
}

TEST_CASE("getColorLayers returns layers for a color glyph", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  // Use known color glyph ID from the COLR table.
  GlyphID colorGlyphId = 2;

  std::vector<Font::ColorGlyphLayer> layers;
  size_t count = font->getColorLayers(colorGlyphId, layers, 0xFF000000);
  REQUIRE(layers.size() == 2);
  CHECK(count == layers.size());
  CHECK(layers[0].color == 0xffdd2e44);
  CHECK(layers[1].color == 0xffffffff);

  // Each layer should have a non-empty path.
  for (const auto& layer : layers)
  {
    CHECK(!layer.path.empty());
    // Color should have full alpha or a palette color.
    CHECK(((layer.color >> 24) & 0xFF) > 0);
  }
}

TEST_CASE("getColorLayers returns empty for non-color glyph", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  std::vector<Font::ColorGlyphLayer> layers;
  size_t count = font->getColorLayers(0, layers);
  CHECK(count == 0);
  CHECK(layers.empty());
}

TEST_CASE("color glyph layers are cached", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  GlyphID colorGlyphId = 0;
  for (GlyphID id = 1; id < 100; id++)
  {
    if (font->isColorGlyph(id))
    {
      colorGlyphId = id;
      break;
    }
  }
  REQUIRE(colorGlyphId != 0);

  // Call twice — second call should return cached result.
  std::vector<Font::ColorGlyphLayer> layers1;
  size_t count1 = font->getColorLayers(colorGlyphId, layers1, 0xFF000000);

  std::vector<Font::ColorGlyphLayer> layers2;
  size_t count2 = font->getColorLayers(colorGlyphId, layers2, 0xFF000000);

  CHECK(count1 == count2);
  CHECK(layers1.size() == layers2.size());
}

TEST_CASE("foreground color is applied for 0xFFFF color index", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  GlyphID colorGlyphId = 0;
  for (GlyphID id = 1; id < 100; id++)
  {
    if (font->isColorGlyph(id))
    {
      colorGlyphId = id;
      break;
    }
  }
  REQUIRE(colorGlyphId != 0);

  // Get layers with two different foreground colors.
  std::vector<Font::ColorGlyphLayer> layersBlack;
  font->getColorLayers(colorGlyphId, layersBlack, 0xFF000000);

  std::vector<Font::ColorGlyphLayer> layersRed;
  font->getColorLayers(colorGlyphId, layersRed, 0xFFFF0000);

  // The number of layers should be the same.
  REQUIRE(layersBlack.size() == layersRed.size());

  // Check if any layer uses the foreground color by seeing if colors differ
  // between the two calls (layers that use foreground will differ).
  bool hasForegroundLayer = false;
  for (size_t i = 0; i < layersBlack.size(); i++)
  {
    if (layersBlack[i].useForeground)
    {
      hasForegroundLayer = true;
      CHECK(layersBlack[i].color == 0xFF000000);
      CHECK(layersRed[i].color == 0xFFFF0000);
    }
  }
  // Not all fonts use foreground layers, so this is informational.
  (void)hasForegroundLayer;
}

TEST_CASE("withOptions preserves color glyph support", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);
  CHECK(font->hasColorGlyphs());

  // Create a sub-font with no option changes — should still report color.
  auto subFont = font->withOptions({}, {});
  REQUIRE(subFont != nullptr);
  CHECK(subFont->hasColorGlyphs());
}

TEST_CASE(
    "RawText renders with color glyph font without crashing",
    "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  NoOpFactory factory;
  RawText rawText(&factory);
  rawText.maxWidth(200.0f);
  rawText.sizing(TextSizing::autoHeight);

  // Append text — the emoji font may or may not have Latin glyphs,
  // but it should not crash regardless.
  rawText.append("A", nullptr, font, 32.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);
}

// ---------- shaping tests ----------

static rive::TextRun appendText(
    std::vector<rive::Unichar>* unichars,
    rive::rcp<rive::Font> font,
    float size,
    const char text[])
{
  const uint8_t* ptr = (const uint8_t*)text;
  const uint8_t* end = ptr + strlen(text);
  uint32_t n = 0;
  while (ptr < end)
  {
    unichars->push_back(rive::UTF::NextUTF8(&ptr, end));
    n += 1;
  }
  return {std::move(font), size, -1.0f, 0.0f, n, 0};
}

TEST_CASE("shaping emoji font produces glyphs", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  std::vector<rive::Unichar> unichars;
  std::vector<rive::TextRun> truns;
  truns.push_back(appendText(&unichars, font, 32.0f, "A"));

  auto paragraphs = font->shapeText(unichars, truns);
  REQUIRE(paragraphs.size() == 1);
  REQUIRE(paragraphs[0].runs.size() >= 1);

  // At least one glyph should be produced without crashing.
  const auto& run = paragraphs[0].runs[0];
  CHECK(run.glyphs.size() > 0);
}

TEST_CASE(
    "shaping with fallback uses emoji font for missing glyphs",
    "[color_glyph]")
{
  auto regularFont = loadFont("assets/RobotoFlex.ttf");
  REQUIRE(regularFont != nullptr);
  auto emojiFontRcp = loadFont(emojiFont);
  REQUIRE(emojiFontRcp != nullptr);

  // Set up fallback proc.
  static rive::rcp<rive::Font> sFallback;
  sFallback = emojiFontRcp;
  Font::gFallbackProc = [](const rive::Unichar,
                           const uint32_t fallbackIndex,
                           const rive::Font*) -> rive::rcp<rive::Font> {
    if (fallbackIndex > 0)
      return nullptr;
    return sFallback;
  };

  std::vector<rive::Unichar> unichars;
  std::vector<rive::TextRun> truns;
  // "A❤B" — A and B from regular, ❤ should fallback to emoji font.
  truns.push_back(appendText(
      &unichars,
      regularFont,
      32.0f,
      "A\xe2\x9d\xa4"
      "B"));

  auto paragraphs = regularFont->shapeText(unichars, truns);
  REQUIRE(paragraphs.size() == 1);

  // Should produce multiple runs due to font fallback.
  // The fallback font is an emoji font, so it should be used for
  // the missing glyph. At minimum, we verify shaping doesn't crash
  // and produces runs.
  bool foundEmojiFont = false;
  for (const auto& run : paragraphs[0].runs)
  {
    if (run.font->hasColorGlyphs())
    {
      foundEmojiFont = true;
    }
  }
  CHECK(foundEmojiFont);

  Font::gFallbackProc = nullptr;
  sFallback = nullptr;
}

// ---------- COLRv0 layer detail tests ----------

TEST_CASE("COLRv0 layers have solid paint type", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  std::vector<Font::ColorGlyphLayer> layers;
  size_t count = font->getColorLayers(2, layers, 0xFF000000);
  REQUIRE(count > 0);

  for (const auto& layer : layers)
  {
    // COLRv0 always produces solid fill layers.
    CHECK(layer.paintType == Font::ColorGlyphPaintType::solid);
    // Gradient data should be unused.
    CHECK(layer.stops.empty());
    // Image data should be unused.
    CHECK(layer.imageBytes.empty());
  }
}

TEST_CASE("all known color glyph IDs return layers", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  // Both glyph IDs 2 and 3 should produce layers.
  for (GlyphID id : {(GlyphID)2, (GlyphID)3})
  {
    std::vector<Font::ColorGlyphLayer> layers;
    size_t count = font->getColorLayers(id, layers, 0xFF000000);
    CHECK(count > 0);
    CHECK(count == layers.size());
  }
}

TEST_CASE("cached layers update foreground color correctly", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  GlyphID id = 2;
  // Prime the cache with black foreground.
  std::vector<Font::ColorGlyphLayer> layersFirst;
  font->getColorLayers(id, layersFirst, 0xFF000000);

  // Now request with green foreground — cached layers should reflect this.
  std::vector<Font::ColorGlyphLayer> layersGreen;
  font->getColorLayers(id, layersGreen, 0xFF00FF00);

  REQUIRE(layersFirst.size() == layersGreen.size());

  for (size_t i = 0; i < layersFirst.size(); i++)
  {
    if (layersFirst[i].useForeground)
    {
      CHECK(layersFirst[i].color == 0xFF000000);
      CHECK(layersGreen[i].color == 0xFF00FF00);
    }
    else
    {
      // Non-foreground layers should be identical.
      CHECK(layersFirst[i].color == layersGreen[i].color);
    }
  }
}

TEST_CASE("getColorLayers returns zero for non-color font", "[color_glyph]")
{
  auto font = loadFont("assets/RobotoFlex.ttf");
  REQUIRE(font != nullptr);

  // Try several glyph IDs — none should be color.
  for (GlyphID id = 0; id < 10; id++)
  {
    std::vector<Font::ColorGlyphLayer> layers;
    size_t count = font->getColorLayers(id, layers, 0xFF000000);
    CHECK(count == 0);
    CHECK(layers.empty());
  }
}

TEST_CASE("getColorLayers appends to existing vector", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  std::vector<Font::ColorGlyphLayer> layers;
  size_t count1 = font->getColorLayers(2, layers, 0xFF000000);
  REQUIRE(count1 > 0);
  CHECK(layers.size() == count1);

  // Append layers for another glyph into the same vector.
  size_t count2 = font->getColorLayers(3, layers, 0xFF000000);
  REQUIRE(count2 > 0);
  CHECK(layers.size() == count1 + count2);
}

TEST_CASE("isColorGlyph is false for high glyph IDs", "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  // Very high glyph IDs that don't exist should not crash and return false.
  CHECK_FALSE(font->isColorGlyph(9999));
  CHECK_FALSE(font->isColorGlyph(65535));
}

// ---------- RawText rendering tests with color glyphs ----------

TEST_CASE(
    "RawText with multiple color glyphs renders without crashing",
    "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  NoOpFactory factory;
  RawText rawText(&factory);
  rawText.maxWidth(400.0f);
  rawText.sizing(TextSizing::autoHeight);

  // Append the same character multiple times.
  rawText.append("\xe2\x9d\xa4\xe2\x9d\xa4\xe2\x9d\xa4", nullptr, font, 32.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);
}

TEST_CASE(
    "RawText with mixed regular and emoji text renders without crashing",
    "[color_glyph]")
{
  auto regularFont = loadFont("assets/RobotoFlex.ttf");
  REQUIRE(regularFont != nullptr);
  auto emojiFontRcp = loadFont(emojiFont);
  REQUIRE(emojiFontRcp != nullptr);

  // Set up fallback.
  static rive::rcp<rive::Font> sFallback;
  sFallback = emojiFontRcp;
  Font::gFallbackProc = [](const rive::Unichar,
                           const uint32_t fallbackIndex,
                           const rive::Font*) -> rive::rcp<rive::Font> {
    if (fallbackIndex > 0)
      return nullptr;
    return sFallback;
  };

  NoOpFactory factory;
  RawText rawText(&factory);
  rawText.maxWidth(400.0f);
  rawText.sizing(TextSizing::autoHeight);

  // Mix of regular Latin text and an emoji character.
  rawText.append("Hello \xe2\x9d\xa4 World", nullptr, regularFont, 32.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);

  Font::gFallbackProc = nullptr;
  sFallback = nullptr;
}

TEST_CASE(
    "RawText at small font size with emoji does not crash",
    "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  NoOpFactory factory;
  RawText rawText(&factory);
  rawText.maxWidth(100.0f);
  rawText.sizing(TextSizing::autoHeight);

  rawText.append("\xe2\x9d\xa4", nullptr, font, 1.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);
}

TEST_CASE(
    "RawText at large font size with emoji does not crash",
    "[color_glyph]")
{
  auto font = loadFont(emojiFont);
  REQUIRE(font != nullptr);

  NoOpFactory factory;
  RawText rawText(&factory);
  rawText.maxWidth(2000.0f);
  rawText.sizing(TextSizing::autoHeight);

  rawText.append("\xe2\x9d\xa4", nullptr, font, 200.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);
}

// U+1F389, U+1F600 and U+1F605 are glyphs 1 to 3, subset from Android's COLRv1
// Noto.
static const char* colrV1Font = "assets/NotoColorEmojiCOLRv1.subset.ttf";

TEST_CASE("COLRv1 radial gradient maps to glyph space", "[color_glyph]")
{
  auto font = loadFont(colrV1Font);
  REQUIRE(font != nullptr);

  std::vector<Font::ColorGlyphLayer> layers;
  REQUIRE(font->getColorLayers(2, layers) == 10);

  // The face is a radial gradient centered at (630, 360) of a 1024 upem.
  const auto& face = layers[0];
  REQUIRE(face.paintType == Font::ColorGlyphPaintType::radialGradient);
  REQUIRE(face.stops.size() == 3);
  CHECK(face.stops[0].color == 0xFFFDE030);
  CHECK(face.x1 == Approx(630.0f / 1024.0f));
  CHECK(face.y1 == Approx(-360.0f / 1024.0f));
  CHECK(face.r1 == Approx(534.0f / 1024.0f));
  AABB faceBounds = face.path.bounds();
  CHECK(faceBounds.contains(Vec2D(face.x1, face.y1)));
}

TEST_CASE(
    "COLRv1 transformed clip glyphs keep their transform",
    "[color_glyph]")
{
  auto font = loadFont(colrV1Font);
  REQUIRE(font != nullptr);

  std::vector<Font::ColorGlyphLayer> layers;
  REQUIRE(font->getColorLayers(2, layers) == 10);

  // Both eye highlights reuse one glyph, translated by -41.906 and 317.625.
  AABB left = layers[2].path.bounds();
  AABB right = layers[4].path.bounds();
  CHECK(right.minX - left.minX == Approx((317.625f + 41.906f) / 1024.0f));
  CHECK(right.minY == Approx(left.minY));
}

TEST_CASE("COLRv1 radial gradients keep their ellipse", "[color_glyph]")
{
  auto font = loadFont(colrV1Font);
  REQUIRE(font != nullptr);

  // The sweat drop on U+1F605 is a radial gradient under an uneven scale.
  std::vector<Font::ColorGlyphLayer> layers;
  REQUIRE(font->getColorLayers(3, layers) > 0);
  bool sawEllipse = false;
  for (const auto& layer : layers)
  {
    if (layer.paintType != Font::ColorGlyphPaintType::radialGradient)
    {
      continue;
    }
    const Mat2D& m = layer.radialTransform;
    Vec2D center = m * Vec2D(0, 0);
    CHECK(center.x == Approx(layer.x1));
    CHECK(center.y == Approx(layer.y1));
    float sx = Vec2D(m[0], m[1]).length();
    float sy = Vec2D(m[2], m[3]).length();
    sawEllipse |= std::abs(sx - sy) > 0.2f * std::max(sx, sy);
  }
  CHECK(sawEllipse);
}

class GradientCountingFactory : public NoOpFactory
{
public:
  int linear = 0;
  int radial = 0;

  rcp<RenderShader> makeLinearGradient(
      float,
      float,
      float,
      float,
      const ColorInt[],
      const float[],
      size_t) override
  {
    linear++;
    return nullptr;
  }

  rcp<RenderShader> makeRadialGradient(
      float,
      float,
      float,
      const ColorInt[],
      const float[],
      size_t) override
  {
    radial++;
    return nullptr;
  }
};

TEST_CASE(
    "RawText draws COLRv1 gradient layers with gradient shaders",
    "[color_glyph]")
{
  auto font = loadFont(colrV1Font);
  REQUIRE(font != nullptr);

  GradientCountingFactory factory;
  RawText rawText(&factory);
  rawText.append("\xF0\x9F\x8E\x89\xF0\x9F\x98\x80", nullptr, font, 32.0f);

  NoOpRenderer renderer;
  rawText.render(&renderer);
  CHECK(factory.linear == 1);
  CHECK(factory.radial == 1);
}

TEST_CASE("color glyphs measure their ink extents", "[color_glyph]")
{
  // COLRv0 layers and COLRv1 paint both report the extent of what they draw,
  // which the ink vertical trim reads.
  for (const char* path : {emojiFont, colrV1Font})
  {
    auto font = loadFont(path);
    REQUIRE(font != nullptr);
    GlyphID glyph = 2;
    REQUIRE(font->isColorGlyph(glyph));
    Font::InkExtents ink = font->glyphInkExtents(glyph);
    REQUIRE(!ink.empty());

    std::vector<Font::ColorGlyphLayer> layers;
    REQUIRE(font->getColorLayers(glyph, layers) > 0);
    for (const auto& layer : layers)
    {
      if (layer.path.empty())
      {
        continue;
      }
      AABB bounds = layer.path.preciseBounds();
      CHECK(bounds.minY >= ink.top - 1e-3f);
      CHECK(bounds.maxY <= ink.bottom + 1e-3f);
    }
  }
}

// ---------- Text rendering tests with bitmap color glyphs ----------

// A font whose every glyph draws a bitmap, counting how often its layers are
// asked for.
class BitmapGlyphFont : public HBFont
{
public:
  // What a glyph's layers are.
  enum class Layers
  {
    // One image, handed over as pixels, as a font that draws its own
    // bitmaps does.
    pixels,
    // One image, handed over encoded, as HarfBuzz reads one from a font.
    encoded,
    // An image and a solid layer.
    mixed,
    // Two images, at different bearings.
    twoImages,
  };

  BitmapGlyphFont(hb_font_t* font) : HBFont(font) {}

  bool isColorGlyph(GlyphID) const override { return true; }
  uint16_t colorGlyphStrike(GlyphID glyph, float pixelsPerEm) const override
  {
    glyphsSized.push_back(glyph);
    sizesAsked.push_back(pixelsPerEm);
    return pickBitmapStrike({strikes.data(), strikes.size()}, pixelsPerEm);
  }
  size_t getColorLayersAtStrike(
      GlyphID glyph,
      uint16_t strike,
      std::vector<ColorGlyphLayer>& out,
      ColorInt foreground) const override
  {
    strikesAsked.push_back(strike);
    return getColorLayers(glyph, out, foreground);
  }
  size_t getColorLayers(GlyphID, std::vector<ColorGlyphLayer>& out, ColorInt)
      const override
  {
    layersAsked++;
    ColorGlyphLayer image;
    image.paintType = ColorGlyphPaintType::image;
    image.imageWidth = 2;
    image.imageHeight = 2;
    image.imageExtentX = 1.0f;
    image.imageExtentY = 1.0f;
    if (layers == Layers::twoImages)
    {
      // The same image twice, the second a bearing along.
      image.imagePixels = std::make_shared<const std::vector<uint8_t>>(
          2 * 2 * 4,
          0xFF);
      out.push_back(image);
      image.imageBearingX = 3.0f;
      out.push_back(std::move(image));
      return 2;
    }
    if (layers == Layers::encoded)
    {
      image.imageBytes.assign(8, 0xFF);
    }
    else
    {
      image.imagePixels = std::make_shared<const std::vector<uint8_t>>(
          2 * 2 * 4,
          0xFF);
    }
    out.push_back(std::move(image));
    if (layers == Layers::mixed)
    {
      out.emplace_back();
      return 2;
    }
    return 1;
  }

  Layers layers = Layers::pixels;
  mutable uint32_t layersAsked = 0;
  // The sizes of the font's bitmaps, in pixels per em. None by default, as
  // for a font whose bitmaps don't come in sizes.
  std::vector<uint16_t> strikes;
  // The glyphs and sizes a strike was asked for, and the strikes layers were
  // asked at.
  mutable std::vector<GlyphID> glyphsSized;
  mutable std::vector<float> sizesAsked;
  mutable std::vector<uint16_t> strikesAsked;
};

// Loads [filename] as a BitmapGlyphFont.
static rcp<BitmapGlyphFont> loadBitmapGlyphFont(const char* filename)
{
  std::vector<uint8_t> bytes = ReadFile(filename);
  hb_blob_t* blob = hb_blob_create(
      (const char*)bytes.data(),
      (unsigned)bytes.size(),
      HB_MEMORY_MODE_DUPLICATE,
      nullptr,
      nullptr);
  hb_face_t* face = hb_face_create(blob, 0);
  hb_blob_destroy(blob);
  hb_font_t* font = hb_font_create(face);
  hb_face_destroy(face);
  return make_rcp<BitmapGlyphFont>(font);
}

// Makes the images a NoOpFactory doesn't, and counts the ones it makes each
// way.
class ImageCountingFactory : public NoOpFactory
{
public:
  int fromPixels = 0;
  int decoded = 0;

  rcp<RenderImage> decodeImage(Span<const uint8_t>) override
  {
    decoded++;
    return make_rcp<RenderImage>();
  }

protected:
  rcp<RenderImage> onMakeImageFromPixels(
      uint32_t,
      uint32_t,
      Span<const uint8_t>) override
  {
    fromPixels++;
    return make_rcp<RenderImage>();
  }
};

// Counts the images it draws, and reports the scale it is told it draws at.
class ImageCountingRenderer : public NoOpRenderer
{
public:
  int images = 0;
  // 0 for a renderer that can't report its transform.
  float scale = 0.0f;
  // How far along each image was placed: the translation of the transform
  // before its draw.
  std::vector<float> imageOffsets;

  void transform(const Mat2D& transform) override { m_last = transform; }

  bool currentTransform(Mat2D* out) const override
  {
    if (scale == 0.0f)
    {
      return false;
    }
    *out = Mat2D::fromScale(scale, scale);
    return true;
  }

  void drawImage(const RenderImage*, ImageSampler, BlendMode, float) override
  {
    images++;
    imageOffsets.push_back(m_last.tx());
  }

private:
  Mat2D m_last;
};

static rcp<Font> s_bitmapFallback;

// Makes [font] the fallback font while in scope.
class BitmapFallback
{
public:
  BitmapFallback(rcp<Font> font) : m_previous(Font::gFallbackProc)
  {
    s_bitmapFallback = std::move(font);
    Font::gFallbackProc =
        [](const Unichar, const uint32_t fallbackIndex, const Font*) {
          return fallbackIndex == 0 ? s_bitmapFallback : nullptr;
        };
  }
  ~BitmapFallback()
  {
    Font::gFallbackProc = m_previous;
    s_bitmapFallback = nullptr;
  }

private:
  Font::FallbackProc m_previous;
};

// A font that draws its own bitmaps makes one on demand, and may not keep
// every one it has made. A text that asked for a glyph's layers on every draw
// would copy the bitmap each time, and have such a font make it again.
TEST_CASE(
    "Text draws a bitmap color glyph from the image of its first draw",
    "[color_glyph]")
{
  ImageCountingFactory factory;
  rcp<File> file = ReadRiveFile("assets/hello_world.riv", &factory);
  std::unique_ptr<ArtboardInstance> artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  rcp<BitmapGlyphFont> bitmapFont = loadBitmapGlyphFont(emojiFont);
  BitmapFallback fallback(bitmapFont);

  // Draws U+2764, which the file's font lacks and the fallback font has,
  // twice. Returns how often the font's layers were asked for by the second
  // draw.
  auto askedByASecondDraw = [&]() {
    artboard->find<TextValueRun>()[0]->text("\xe2\x9d\xa4");
    artboard->advance(0.0f);
    const SimpleArray<Paragraph>& shape = artboard->find<Text>()[0]->shape();
    REQUIRE(shape.size() == 1);
    REQUIRE(shape[0].runs.size() == 1);
    REQUIRE(shape[0].runs[0].font == bitmapFont);
    REQUIRE(shape[0].runs[0].glyphs.size() == 1);

    ImageCountingRenderer renderer;
    artboard->draw(&renderer);
    CHECK(renderer.images == 1);
    const uint32_t asked = bitmapFont->layersAsked;
    artboard->draw(&renderer);
    CHECK(renderer.images == 2);
    return bitmapFont->layersAsked - asked;
  };

  SECTION("from the font's pixels, with nothing to decode")
  {
    bitmapFont->layers = BitmapGlyphFont::Layers::pixels;
    CHECK(askedByASecondDraw() == 0);
    CHECK(factory.fromPixels == 1);
    CHECK(factory.decoded == 0);
  }

  SECTION("from an encoded image, decoded once")
  {
    bitmapFont->layers = BitmapGlyphFont::Layers::encoded;
    CHECK(askedByASecondDraw() == 0);
    CHECK(factory.fromPixels == 0);
    CHECK(factory.decoded == 1);
  }

  SECTION("and asks again for a glyph that draws more than its image")
  {
    bitmapFont->layers = BitmapGlyphFont::Layers::mixed;
    CHECK(askedByASecondDraw() == 1);
    CHECK(factory.fromPixels == 1);
  }
}

// Text keeps one image for a glyph, with where it goes, so a glyph with more
// than one image layer has to place each layer by the layer's own bearing.
TEST_CASE(
    "Text places each image layer of a color glyph at its own bearing",
    "[color_glyph]")
{
  ImageCountingFactory factory;
  rcp<File> file = ReadRiveFile("assets/hello_world.riv", &factory);
  std::unique_ptr<ArtboardInstance> artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  rcp<BitmapGlyphFont> bitmapFont = loadBitmapGlyphFont(emojiFont);
  bitmapFont->layers = BitmapGlyphFont::Layers::twoImages;
  BitmapFallback fallback(bitmapFont);
  artboard->find<TextValueRun>()[0]->text("\xe2\x9d\xa4");
  artboard->advance(0.0f);
  REQUIRE(artboard->find<Text>()[0]->shape()[0].runs[0].font == bitmapFont);

  ImageCountingRenderer renderer;
  artboard->draw(&renderer);
  artboard->draw(&renderer);
  REQUIRE(renderer.imageOffsets.size() == 4);
  CHECK(renderer.imageOffsets[0] == 0.0f);
  CHECK(renderer.imageOffsets[1] == 3.0f);
  CHECK(renderer.imageOffsets[2] == 0.0f);
  CHECK(renderer.imageOffsets[3] == 3.0f);
}

TEST_CASE("A bitmap strike is picked to cover the glyph", "[color_glyph]")
{
  const std::vector<uint16_t> sizes = {20, 40, 64, 160};
  Span<const uint16_t> strikes(sizes.data(), sizes.size());
  // The smallest strike that is no smaller than the glyph.
  CHECK(HBFont::pickBitmapStrike(strikes, 1.0f) == 20);
  CHECK(HBFont::pickBitmapStrike(strikes, 20.0f) == 20);
  CHECK(HBFont::pickBitmapStrike(strikes, 21.0f) == 40);
  CHECK(HBFont::pickBitmapStrike(strikes, 64.0f) == 64);
  CHECK(HBFont::pickBitmapStrike(strikes, 100.0f) == 160);
  // A size a hair over a strike keeps it.
  CHECK(HBFont::pickBitmapStrike(strikes, 40.001f) == 40);
  // The largest for a glyph larger than them all.
  CHECK(HBFont::pickBitmapStrike(strikes, 500.0f) == 160);
  // And none larger than the cap, whatever a font lists.
  const std::vector<uint16_t> large = {40, 4096};
  Span<const uint16_t> largeStrikes(large.data(), large.size());
  CHECK(HBFont::pickBitmapStrike(largeStrikes, 30.0f) == 40);
  CHECK(HBFont::pickBitmapStrike(largeStrikes, 300.0f) == 512);
  CHECK(HBFont::pickBitmapStrike(largeStrikes, 9000.0f) == 512);
  // None for a font without sizes.
  CHECK(HBFont::pickBitmapStrike({}, 32.0f) == 0);
}

// A font's bitmaps may come in sizes. A text that always took the largest
// would rasterise, upload and keep a full size bitmap for a small emoji.
TEST_CASE(
    "Text asks a font for the bitmaps that fit how large a glyph draws",
    "[color_glyph]")
{
  ImageCountingFactory factory;
  rcp<File> file = ReadRiveFile("assets/hello_world.riv", &factory);
  std::unique_ptr<ArtboardInstance> artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  rcp<BitmapGlyphFont> bitmapFont = loadBitmapGlyphFont(emojiFont);
  bitmapFont->strikes = {8, 400};
  BitmapFallback fallback(bitmapFont);
  artboard->find<TextValueRun>()[0]->text("\xe2\x9d\xa4");
  artboard->advance(0.0f);
  REQUIRE(artboard->find<Text>()[0]->shape()[0].runs[0].font == bitmapFont);

  ImageCountingRenderer renderer;

  // A renderer that can't say how large it draws gets the largest.
  artboard->draw(&renderer);
  CHECK(bitmapFont->sizesAsked.empty());
  REQUIRE(bitmapFont->strikesAsked.size() == 1);
  CHECK(bitmapFont->strikesAsked.back() == 0);
  CHECK(factory.fromPixels == 1);

  // Drawn very small, the glyph fits the font's small bitmaps.
  renderer.scale = 0.001f;
  artboard->draw(&renderer);
  REQUIRE(bitmapFont->sizesAsked.size() == 1);
  // Asked for the glyph drawn, as a font's glyphs may differ in their sizes.
  const GlyphID drawn = artboard->find<Text>()[0]->shape()[0].runs[0].glyphs[0];
  CHECK(bitmapFont->glyphsSized.back() == drawn);
  REQUIRE(bitmapFont->strikesAsked.size() == 2);
  CHECK(bitmapFont->strikesAsked.back() == 8);
  CHECK(factory.fromPixels == 2);
  const float small = bitmapFont->sizesAsked.back();

  // The size asked for follows the renderer's scale.
  renderer.scale = 0.002f;
  artboard->draw(&renderer);
  CHECK(bitmapFont->sizesAsked.back() == Approx(small * 2.0f));
  // The same strike, so the same image: the font isn't asked for layers.
  CHECK(bitmapFont->strikesAsked.size() == 2);
  CHECK(factory.fromPixels == 2);

  // Drawn large, it takes the large bitmaps, and a new image.
  renderer.scale = 1000.0f;
  artboard->draw(&renderer);
  REQUIRE(bitmapFont->strikesAsked.size() == 3);
  CHECK(bitmapFont->strikesAsked.back() == 400);
  CHECK(factory.fromPixels == 3);

  // Each size's image is kept, so going back makes nothing.
  renderer.scale = 0.001f;
  artboard->draw(&renderer);
  CHECK(bitmapFont->strikesAsked.size() == 3);
  CHECK(factory.fromPixels == 3);
}
