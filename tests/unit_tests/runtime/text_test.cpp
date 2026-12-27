#include "rive/text/text.hpp"
#include "rive/generated/core_registry.hpp"
#include "rive/text/text_style.hpp"
#include "rive/text/text_style_axis.hpp"
#include "rive/text/font_hb.hpp"
#include "rive/assets/font_asset.hpp"
#include "rive/text/text_style_paint.hpp"
#include "rive/text/text_value_run.hpp"
#include "rive_file_reader.hpp"
#include "rive_testing.hpp"
#include "rive/text/glyph_lookup.hpp"
#include "rive/text/text_modifier_range.hpp"
#include "utils/no_op_renderer.hpp"
#include "utils/no_op_factory.hpp"
#include "rive/shapes/paint/color.hpp"
#include "rive/text/utf.hpp"
#include "rive/text/text_modifier_group.hpp"
#include "rive/text/text_variation_modifier.hpp"
#include "utils/serializing_factory.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include "rive/viewmodel/viewmodel_instance_trigger.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/layout_component.hpp"
#include "rive/layout/layout_node_provider.hpp"
#include <functional>
#include <unordered_map>
#include <iostream>
#include <string>

TEST_CASE("file with text loads correctly", "[text]")
{
  auto file = ReadRiveFile("assets/new_text.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 5);

  auto styleObjects = artboard->find<rive::TextStyle>();
  REQUIRE(styleObjects.size() == 13);

  auto runObjects = artboard->find<rive::TextValueRun>();
  REQUIRE(runObjects.size() == 22);

  artboard->advance(0.0f);
  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);
}

TEST_CASE("a text's first build sizes its style paths for its glyphs", "[text]")
{
  auto file = ReadRiveFile("assets/new_text.riv");
  auto artboard = file->artboard()->instance();
  auto texts = artboard->find<rive::Text>();
  REQUIRE(!texts.empty());
  for (rive::Text* text : texts)
  {
    text->overflowValue((uint32_t)rive::TextOverflow::visible);
  }
  artboard->advance(0.0f);

  // Each style's path has room for exactly the outlines of its glyphs, not
  // what growing an outline at a time left.
  size_t paths = 0;
  for (rive::Text* text : texts)
  {
    std::unordered_map<rive::TextStylePaint*, std::pair<size_t, size_t>>
        outlines;
    for (const rive::Paragraph& paragraph : text->shape())
    {
      for (const rive::GlyphRun& run : paragraph.runs)
      {
        auto& total = outlines[text->runs()[run.styleId]->style()];
        for (rive::GlyphID glyph : run.glyphs)
        {
          const rive::RawPath& path = run.font->glyphPath(glyph);
          total.first += path.verbs().size();
          total.second += path.points().size();
        }
      }
    }
    for (const auto& entry : outlines)
    {
      const rive::RawPath* path = entry.first->localPath()->rawPath();
      CHECK(path->verbCapacity() == entry.second.first);
      CHECK(path->pointCapacity() == entry.second.second);
      paths++;
    }
  }
  CHECK(paths > 0);
}

TEST_CASE(
    "sizing a text's paths outlines no glyph twice when the font's "
    "cache is short of room",
    "[text]")
{
  auto file = ReadRiveFile("assets/new_text.riv");

  // The font, from a first instance.
  auto first = file->artboard()->instance();
  first->advance(0.0f);
  auto firstTexts = first->find<rive::Text>();
  REQUIRE(!firstTexts.empty());
  REQUIRE(!firstTexts[0]->shape().empty());
  REQUIRE(!firstTexts[0]->shape()[0].runs.empty());
  rive::rcp<rive::Font> font = firstTexts[0]->shape()[0].runs[0].font;

  // A second instance draws one text of glyphs that are all distinct.
  const char* distinct = "abcdefghijklmnop";
  auto artboard = file->artboard()->instance();
  auto texts = artboard->find<rive::Text>();
  for (rive::Text* text : texts)
  {
    text->overflowValue((uint32_t)rive::TextOverflow::visible);
  }
  auto runs = artboard->find<rive::TextValueRun>();
  REQUIRE(!runs.empty());
  for (rive::TextValueRun* run : runs)
  {
    run->text(run == runs[0] ? distinct : "");
  }

  // Start the cache over, so none of them is cached, then leave it room
  // for only a few of them: drawing them starts it over again partway.
  const size_t room = 5;
  rive::GlyphID junk = 60000;
  while (font->glyphPathCacheRoom() != 0)
  {
    font->glyphPath(junk++);
  }
  font->glyphPath(junk++);
  while (font->glyphPathCacheRoom() > room)
  {
    font->glyphPath(junk++);
  }

  const uint64_t drawn = HBFont::sm_glyphPathsDrawn.load();
  artboard->advance(0.0f);
  size_t glyphs = 0;
  for (rive::Text* text : texts)
  {
    for (const rive::Paragraph& paragraph : text->shape())
    {
      for (const rive::GlyphRun& run : paragraph.runs)
      {
        REQUIRE(run.font == font);
        glyphs += run.glyphs.size();
      }
    }
  }
  REQUIRE(glyphs == strlen(distinct));
  // Drawing outlines each glyph once; looking at them first to size the
  // paths must not drop ones it outlined before the draw gets to them.
  CHECK(HBFont::sm_glyphPathsDrawn.load() - drawn == glyphs);
}

TEST_CASE("can query for all text runs", "[text]")
{
  auto file = ReadRiveFile("assets/new_text.riv");
  auto artboard = file->artboard();

  auto textRunCount = artboard->count<rive::TextValueRun>();
  REQUIRE(textRunCount == 22);
}

TEST_CASE("can query for a text run at a given index", "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();

  auto textRun = artboard->objectAt<rive::TextValueRun>(0);
  REQUIRE(textRun->text() == "Hello World!");
}

TEST_CASE("simple text loads", "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);

  auto styleObjects = artboard->find<rive::TextStyle>();
  REQUIRE(styleObjects.size() == 1);

  auto runObjects = artboard->find<rive::TextValueRun>();
  REQUIRE(runObjects.size() == 1);
  REQUIRE(runObjects[0]->text() == "Hello World!");

  rive::NoOpRenderer renderer;

  artboard->advance(0.0f);
  artboard->draw(&renderer);
  {
    REQUIRE(textObjects[0]->shape().size() == 1);
    const rive::Paragraph& paragraph = textObjects[0]->shape()[0];
    REQUIRE(paragraph.runs.size() == 1);
    REQUIRE(paragraph.runs[0].glyphs.size() == 12);
  }

  // Changing to "Just Hello" works.
  runObjects[0]->text("Just Hello");
  artboard->advance(0.0f);
  artboard->draw(&renderer);
  {
    REQUIRE(textObjects[0]->shape().size() == 1);
    const rive::Paragraph& paragraph = textObjects[0]->shape()[0];
    REQUIRE(paragraph.runs.size() == 1);
    REQUIRE(paragraph.runs[0].glyphs.size() == 10);
  }

  // Changing to an empty space " " works.
  runObjects[0]->text(" ");
  artboard->advance(0.0f);
  artboard->draw(&renderer);
  {
    REQUIRE(textObjects[0]->shape().size() == 1);
    const rive::Paragraph& paragraph = textObjects[0]->shape()[0];
    REQUIRE(paragraph.runs.size() == 1);
    REQUIRE(paragraph.runs[0].glyphs.size() == 1);
  }

  // Changing to completely empty works.
  runObjects[0]->text("");
  artboard->advance(0.0f);
  artboard->draw(&renderer);
  {
    REQUIRE(textObjects[0]->shape().size() == 0);
    REQUIRE(textObjects[0]->localBounds().width() == 0.0f);
    REQUIRE(textObjects[0]->localBounds().height() == 0.0f);
  }
}

TEST_CASE("a text run cut short mid sequence decodes inside its text", "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  auto run = artboard->find<rive::TextValueRun>()[0];
  run->text("Hello\xE2"
            "!");
  CHECK(run->length() == 7);
  rive::NoOpRenderer renderer;
  artboard->advance(0.0f);
  artboard->draw(&renderer);
  REQUIRE(text->shape().size() == 1);
  CHECK(text->shape()[0].runs[0].glyphs.size() == 7);
}

TEST_CASE("vertical trim shrinks the box to the chosen band", "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  rive::NoOpRenderer renderer;

  auto measureHeight = [&](rive::TextTrimTop top, rive::TextTrimBottom bottom) {
    text->verticalTrimValue(rive::packTextVerticalTrim(top, bottom));
    artboard->advance(0.0f);
    artboard->draw(&renderer);
    return text->localBounds().height();
  };

  // Auto-width so the height is driven entirely by the line metrics.
  text->sizingValue((uint32_t)rive::TextSizing::autoWidth);
  float normalHeight = measureHeight(
      rive::TextTrimTop::none,
      rive::TextTrimBottom::none);
  float normalWidth = text->localBounds().width();
  REQUIRE(normalHeight > 0.0f);

  // Cap + baseline removes the ascent above the caps and the whole descent.
  float capHeight = measureHeight(
      rive::TextTrimTop::cap,
      rive::TextTrimBottom::alphabetic);
  REQUIRE(capHeight > 0.0f);
  REQUIRE(capHeight < normalHeight);
  REQUIRE(text->localBounds().width() == Approx(normalWidth));

  // x-height sits below the cap line, so trimming to it removes even more.
  float exHeight = measureHeight(
      rive::TextTrimTop::ex,
      rive::TextTrimBottom::alphabetic);
  REQUIRE(exHeight > 0.0f);
  REQUIRE(exHeight < capHeight);

  // Trimming only the top leaves a taller box than also trimming the bottom.
  float topOnlyHeight = measureHeight(
      rive::TextTrimTop::cap,
      rive::TextTrimBottom::none);
  REQUIRE(topOnlyHeight > capHeight);
  REQUIRE(topOnlyHeight < normalHeight);
}

TEST_CASE(
    "vertical trim top/bottom uint passthroughs pack into the mask",
    "[text]")
{
  rive::Text text;

  // The two uint bitmask passthroughs write disjoint byte-wide fields of the
  // single packed verticalTrimValue, matching packTextVerticalTrim().
  rive::CoreRegistry::setUint(
      &text,
      rive::TextBase::verticalTrimTopValuePropertyKey,
      (uint32_t)rive::TextTrimTop::ex);
  rive::CoreRegistry::setUint(
      &text,
      rive::TextBase::verticalTrimBottomValuePropertyKey,
      (uint32_t)rive::TextTrimBottom::text);

  REQUIRE(
      text.verticalTrimValue() == rive::packTextVerticalTrim(
                                      rive::TextTrimTop::ex,
                                      rive::TextTrimBottom::text));
  REQUIRE(text.verticalTrimTop() == rive::TextTrimTop::ex);
  REQUIRE(text.verticalTrimBottom() == rive::TextTrimBottom::text);

  // Read-back through the registry returns the per-field values.
  REQUIRE(
      rive::CoreRegistry::getUint(
          &text,
          rive::TextBase::verticalTrimTopValuePropertyKey) ==
      (uint32_t)rive::TextTrimTop::ex);
  REQUIRE(
      rive::CoreRegistry::getUint(
          &text,
          rive::TextBase::verticalTrimBottomValuePropertyKey) ==
      (uint32_t)rive::TextTrimBottom::text);

  // Rewriting one field leaves the other untouched.
  rive::CoreRegistry::setUint(
      &text,
      rive::TextBase::verticalTrimTopValuePropertyKey,
      (uint32_t)rive::TextTrimTop::cap);
  REQUIRE(text.verticalTrimTop() == rive::TextTrimTop::cap);
  REQUIRE(text.verticalTrimBottom() == rive::TextTrimBottom::text);

  // Overflow beyond the 8-bit field is masked off, never bleeding into the
  // neighbouring field.
  rive::CoreRegistry::setUint(
      &text,
      rive::TextBase::verticalTrimTopValuePropertyKey,
      0x1FF);
  REQUIRE(
      rive::CoreRegistry::getUint(
          &text,
          rive::TextBase::verticalTrimTopValuePropertyKey) == 0xFF);
  REQUIRE(text.verticalTrimBottom() == rive::TextTrimBottom::text);
}

TEST_CASE("ink trim hugs the glyph outlines", "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  auto run = artboard->find<rive::TextValueRun>()[0];
  rive::NoOpRenderer renderer;
  text->sizingValue((uint32_t)rive::TextSizing::autoWidth);

  auto measureHeight = [&](const char* value,
                           rive::TextTrimTop top,
                           rive::TextTrimBottom bottom) {
    run->text(value);
    text->verticalTrimValue(rive::packTextVerticalTrim(top, bottom));
    artboard->advance(0.0f);
    artboard->draw(&renderer);
    return text->localBounds().height();
  };
  auto inkHeight = [&](const char* value) {
    return measureHeight(
        value,
        rive::TextTrimTop::ink,
        rive::TextTrimBottom::ink);
  };

  // 'H' and 'x' stand on the baseline and are what the font measures its
  // cap- and x-height from, so the ink box is exactly that tall.
  float hHeight = inkHeight("H");
  const rive::GlyphRun& glyphRun = text->shape()[0].runs[0];
  const rive::Font::LineMetrics& metrics = glyphRun.font->lineMetrics();
  float size = glyphRun.size;
  CHECK(hHeight == Approx(-metrics.capHeight * size));
  CHECK(inkHeight("x") == Approx(-metrics.xHeight * size));

  // The first line's highest outline sits on the box top.
  inkHeight("H");
  CHECK(
      text->orderedLines()[0].y() + metrics.capHeight * size ==
      Approx(text->localBounds().minY));

  // The box follows the text: a descender extends it below the baseline,
  // but no further than the font's descent.
  float descenderHeight = inkHeight("xg");
  CHECK(descenderHeight > inkHeight("x"));
  CHECK(
      descenderHeight <
      measureHeight("xg", rive::TextTrimTop::ex, rive::TextTrimBottom::none));

  // The edges are independent: ink at the top only keeps the descent band.
  CHECK(
      measureHeight("x", rive::TextTrimTop::ink, rive::TextTrimBottom::none) ==
      Approx(measureHeight(
          "x",
          rive::TextTrimTop::ex,
          rive::TextTrimBottom::none)));

  // Nothing to hug: a line of spaces keeps the untrimmed box.
  CHECK(
      inkHeight(" ") == Approx(measureHeight(
                            " ",
                            rive::TextTrimTop::none,
                            rive::TextTrimBottom::none)));
}

TEST_CASE(
    "ink trim grows the box around outlines that leave the line",
    "[text]")
{
  auto file = ReadRiveFile("assets/hello_world.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  auto style = artboard->find<rive::TextStyle>()[0];
  auto run = artboard->find<rive::TextValueRun>()[0];
  rive::NoOpRenderer renderer;
  text->sizingValue((uint32_t)rive::TextSizing::autoWidth);

  auto layout = [&](const char* value,
                    rive::TextTrimTop top,
                    rive::TextTrimBottom bottom) {
    run->text(value);
    text->verticalTrimValue(rive::packTextVerticalTrim(top, bottom));
    artboard->advance(0.0f);
    artboard->draw(&renderer);
  };

  // The first line's top is the font's ascent whatever the line height, so
  // only a glyph taller than the font, like stacked accents, leaves it at
  // the top. The box grows above the line to keep them. Inter positions
  // each mark on the one below it.
  auto inter = HBFont::Decode(ReadFile("assets/fonts/Inter_18pt-Regular.ttf"));
  file->asset(style->fontAssetId())->as<rive::FontAsset>()->font(inter);
  const char* stacked = "H\xCC\x81\xCC\x81\xCC\x81";
  layout(stacked, rive::TextTrimTop::ink, rive::TextTrimBottom::none);
  CHECK(text->orderedLines()[0].top() > text->localBounds().minY);
  // The font-metric edges never grow it.
  layout(stacked, rive::TextTrimTop::cap, rive::TextTrimBottom::none);
  CHECK(text->orderedLines()[0].top() <= text->localBounds().minY);

  // A line height far shorter than the glyphs lifts the line's bottom above
  // its descenders, and the box grows below the line to keep them.
  layout("Hg", rive::TextTrimTop::ink, rive::TextTrimBottom::ink);
  float inkHeight = text->localBounds().height();
  style->lineHeight(style->fontSize() * 0.3f);
  layout("Hg", rive::TextTrimTop::ink, rive::TextTrimBottom::ink);
  // The outlines don't move with the line height, so neither does the box.
  CHECK(text->localBounds().height() == Approx(inkHeight));
  CHECK(text->orderedLines()[0].bottom() < text->localBounds().maxY);
  layout("Hg", rive::TextTrimTop::ink, rive::TextTrimBottom::text);
  CHECK(text->orderedLines()[0].bottom() == Approx(text->localBounds().maxY));
}

TEST_CASE("ellipsis is shown", "[text]")
{
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);

  auto styleObjects = artboard->find<rive::TextStyle>();
  REQUIRE(styleObjects.size() == 1);

  auto runObjects = artboard->find<rive::TextValueRun>();
  REQUIRE(runObjects.size() == 1);

  artboard->advance(0.0f);
  auto text = textObjects[0];
  auto lines = text->orderedLines();
  REQUIRE(lines.size() == 1);

  auto orderedLine = lines[0];
  int glyphCount = 0;
  std::vector<rive::GlyphID> glyphIds;
  // for (auto itr = orderedLine.begin(); itr != orderedLine.end(); ++itr)
  for (auto glyphItr : orderedLine)
  {
    auto run = std::get<0>(glyphItr);
    size_t glyphIndex = std::get<1>(glyphItr);
    glyphIds.push_back(run->glyphs[glyphIndex]);
    glyphCount++;
  }
  // Expect 10 glyphs 'one two...'
  REQUIRE(glyphCount == 10);
  // Third to last glyph should be the "." for Inter.
  REQUIRE(glyphIds[7] == 1405);
  // Last three glyphs should be the same '.'
  REQUIRE(glyphIds[7] == glyphIds[8]);
  REQUIRE(glyphIds[8] == glyphIds[9]);

  // now set overflow to visible.
  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);
  lines = text->orderedLines();

  // 2 lines after we set overflow to visible and advance which updates the
  // ordered lines.
  REQUIRE(lines.size() == 2);

  orderedLine = lines[0];
  glyphCount = 0;
  for (auto itr = orderedLine.begin(); itr != orderedLine.end(); ++itr)
  {
    glyphCount++;
  }
  // Expect 7 glyphs 'one two' as now 'three' is on line 2.
  REQUIRE(glyphCount == 7);

  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);

  rive::GlyphLookup lookup;
  lookup.compute(text->unichars(), text->shape());
  REQUIRE(lookup.count(0) == 1);

  runObjects[0]->text("a -> b");
  artboard->advance(0.0f);
  lookup.compute(text->unichars(), text->shape());
  REQUIRE(lookup.count(0) == 1); // a
  REQUIRE(lookup.count(1) == 1); // space
  REQUIRE(lookup.count(2) == 2); // - ligates > to ->
  REQUIRE(lookup.count(4) == 1); // space
  REQUIRE(lookup.count(5) == 1); // b
}

TEST_CASE("a paint-only rebuild keeps one ordered line per line", "[text]")
{
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];

  artboard->advance(0.0f);
  REQUIRE(text->orderedLines().size() == 1);

  // An animating modifier dirties paint every frame; each rebuild lays the
  // same lines out again.
  for (int i = 0; i < 3; i++)
  {
    text->markPaintDirty();
    artboard->advance(0.0f);
    CHECK(text->orderedLines().size() == 1);
  }

  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);
  REQUIRE(text->orderedLines().size() == 2);
  text->markPaintDirty();
  artboard->advance(0.0f);
  CHECK(text->orderedLines().size() == 2);
}

// Each line's baseline and glyphs.
static std::vector<std::pair<float, std::vector<rive::GlyphID>>> laidOutLines(
    rive::Text* text)
{
  std::vector<std::pair<float, std::vector<rive::GlyphID>>> lines;
  for (const rive::OrderedLine& line : text->orderedLines())
  {
    std::vector<rive::GlyphID> glyphs;
    for (auto glyph : line)
    {
      glyphs.push_back(std::get<0>(glyph)->glyphs[std::get<1>(glyph)]);
    }
    lines.emplace_back(line.y(), std::move(glyphs));
  }
  return lines;
}

TEST_CASE("a width change breaks the lines again without reshaping", "[text]")
{
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);
  REQUIRE(text->orderedLines().size() == 2);
  const size_t shaped = text->shapeCount();
  const float width = text->width();

  text->width(width * 3.0f);
  artboard->advance(0.0f);
  CHECK(text->shapeCount() == shaped);
  CHECK(text->orderedLines().size() == 1);

  // As a text laid out at that width from the start.
  auto freshFile = ReadRiveFile("assets/ellipsis.riv");
  auto freshArtboard = freshFile->artboard();
  auto fresh = freshArtboard->find<rive::Text>()[0];
  fresh->overflow(rive::TextOverflow::visible);
  fresh->width(width * 3.0f);
  freshArtboard->advance(0.0f);
  CHECK(laidOutLines(text) == laidOutLines(fresh));
  CHECK(text->localBounds() == fresh->localBounds());

  text->width(width);
  artboard->advance(0.0f);
  CHECK(text->shapeCount() == shaped);
  CHECK(text->orderedLines().size() == 2);
}

TEST_CASE("fitFontSize shrinks the font to fit the bounds", "[text]")
{
  // ellipsis.riv is a fixed-size text box whose content overflows (that's why
  // it ellipsizes), making it a good fixture for the fit-by-font-size mode.
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);
  auto text = textObjects[0];

  // Authored size: shape the text as-is (no fitting) and read the run size.
  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float authoredSize = text->shape()[0].runs[0].size;
  REQUIRE(authoredSize > 1.0f);

  // With fitFontSize the text is re-shaped at a smaller integer size so that
  // it fits, and -- unlike fit -- it is NOT scaled via the transform.
  text->overflow(rive::TextOverflow::fitFontSize);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float fittedSize = text->shape()[0].runs[0].size;

  // Shrunk to fit, never below the minimum of 1.
  REQUIRE(fittedSize < authoredSize);
  REQUIRE(fittedSize >= 1.0f);
  // Single run => fontScale = bestInt / authoredSize, so the shaped size is
  // exactly an integer.
  REQUIRE(fittedSize == std::floor(fittedSize));
  // No post-scaling of the laid-out glyphs.
  REQUIRE(text->m_transform.xx() == Approx(1.0f));
}

// Shapes ellipsis.riv at fontSize in a width x height fitFontSize box and
// returns the shaped run size.
static float fitRunSize(float fontSize, float width, float height)
{
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>()[0];
  for (auto style : artboard->find<rive::TextStyle>())
  {
    style->fontSize(fontSize);
  }
  text->sizingValue((uint32_t)rive::TextSizing::fixed);
  text->width(width);
  text->height(height);
  text->overflow(rive::TextOverflow::fitFontSize);
  artboard->advance(0.0f);
  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  return text->shape()[0].runs[0].size;
}

TEST_CASE("fitFontSize keeps a non-finite font size", "[text]")
{
  // inf used to overflow the int search and never return.
  CHECK(std::isinf(fitRunSize(INFINITY, 300.0f, 60.0f)));
  CHECK(std::isnan(fitRunSize(NAN, 300.0f, 60.0f)));
}

TEST_CASE("fitFontSize caps the search at 2^24", "[text]")
{
  // Every size fits, so the search tops out at the cap.
  CHECK(fitRunSize(3e9f, 1e38f, 1e38f) == Approx((float)(1 << 24)));
  // Too big for a normal box: shrinks to the size a normal font fits at.
  float fitted = fitRunSize(3e9f, 300.0f, 60.0f);
  CHECK(fitted < 60.0f);
  CHECK(fitted == Approx(fitRunSize(100.0f, 300.0f, 60.0f)));
}

TEST_CASE(
    "fitFontSize scales custom line height and letter spacing "
    "proportionally",
    "[text]")
{
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);
  auto text = textObjects[0];

  // Author absolute custom line height and letter spacing on every style so
  // we can verify they track the fitted font size.
  const float authoredLineHeight = 40.0f;
  const float authoredLetterSpacing = 3.0f;
  auto styles = artboard->find<rive::TextStyle>();
  REQUIRE(!styles.empty());
  for (auto style : styles)
  {
    style->lineHeight(authoredLineHeight);
    style->letterSpacing(authoredLetterSpacing);
  }

  // Authored (unscaled) size: the custom values pass through as-is.
  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float authoredSize = text->shape()[0].runs[0].size;
  REQUIRE(authoredSize > 1.0f);
  REQUIRE(text->shape()[0].runs[0].lineHeight == Approx(authoredLineHeight));
  REQUIRE(
      text->shape()[0].runs[0].letterSpacing == Approx(authoredLetterSpacing));

  // With fitFontSize the font shrinks; the custom line height and letter
  // spacing must shrink by the same multiplier so the layout stays a uniform
  // scale of the authored one.
  text->overflow(rive::TextOverflow::fitFontSize);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float fittedSize = text->shape()[0].runs[0].size;
  REQUIRE(fittedSize < authoredSize);

  float expectedScale = fittedSize / authoredSize;
  REQUIRE(
      text->shape()[0].runs[0].lineHeight ==
      Approx(authoredLineHeight * expectedScale));
  REQUIRE(
      text->shape()[0].runs[0].letterSpacing ==
      Approx(authoredLetterSpacing * expectedScale));
}

TEST_CASE("fitFontSize scales paragraph spacing proportionally", "[text]")
{
  // double_line.riv has multiple paragraphs (explicit new lines), so the
  // paragraph gap actually contributes to the vertical layout.
  auto file = ReadRiveFile("assets/double_line.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);
  auto text = textObjects[0];

  // A large absolute paragraph gap so any (mis)scaling of it is obvious.
  text->paragraphSpacing(30.0f);

  // A wide fixed box keeps line breaking identical between the two passes
  // (only the width affects breaking), so the ordered lines line up 1:1.
  text->sizingValue((uint32_t)rive::TextSizing::fixed);
  text->width(2000.0f);
  text->height(2000.0f);

  // Authored pass: visible never shrinks, so this is the natural layout.
  text->overflow(rive::TextOverflow::visible);
  artboard->advance(0.0f);

  // The fixture must actually have multiple paragraphs or the gap is never
  // exercised.
  REQUIRE(text->shape().size() >= 2);
  REQUIRE(!text->shape()[0].runs.empty());
  float authoredSize = text->shape()[0].runs[0].size;
  REQUIRE(authoredSize > 1.0f);

  std::vector<float> authoredY;
  for (const rive::OrderedLine& line : text->orderedLines())
  {
    authoredY.push_back(line.y());
  }
  REQUIRE(authoredY.size() >= 2);

  // Fitted pass: same width (same breaking) but a short box forces the font
  // to shrink. Everything absolute -- including the paragraph gap -- must
  // shrink with it.
  text->height(40.0f);
  text->overflow(rive::TextOverflow::fitFontSize);
  artboard->advance(0.0f);

  REQUIRE(!text->shape()[0].runs.empty());
  float fittedSize = text->shape()[0].runs[0].size;
  REQUIRE(fittedSize < authoredSize);

  const auto& fittedLines = text->orderedLines();
  REQUIRE(fittedLines.size() == authoredY.size());

  const float scale = fittedSize / authoredSize;

  // A true uniform scale: every line's y (which accumulates line heights AND
  // the paragraph gap) tracks the font size. Without scaling the paragraph
  // gap, lines past the first paragraph would sit too low.
  for (size_t i = 0; i < authoredY.size(); i++)
  {
    REQUIRE(fittedLines[i].y() == Approx(authoredY[i] * scale));
  }

  // The vertical span across paragraphs (which is dominated by the gap) must
  // itself have shrunk by the same ratio -- guards against a trivial pass at
  // y == 0.
  float authoredSpan = authoredY.back() - authoredY.front();
  float fittedSpan = fittedLines.back().y() - fittedLines.front().y();
  REQUIRE(authoredSpan > 0.0f);
  REQUIRE(fittedSpan < authoredSpan);
  REQUIRE(fittedSpan == Approx(authoredSpan * scale));
}

TEST_CASE("changing paragraph spacing reshapes fitFontSize text", "[text]")
{
  auto file = ReadRiveFile("assets/double_line.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);
  auto text = textObjects[0];

  // A fixed box that forces the multi-paragraph text to shrink to fit.
  text->sizingValue((uint32_t)rive::TextSizing::fixed);
  text->width(2000.0f);
  text->height(150.0f);
  text->overflow(rive::TextOverflow::fitFontSize);

  text->paragraphSpacing(0.0f);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float sizeWithoutGap = text->shape()[0].runs[0].size;
  REQUIRE(sizeWithoutGap > 1.0f);

  // Growing the paragraph gap eats vertical space, so the fitted font must
  // shrink. This only happens if the change re-runs the fit search (a
  // reshape); a plain paint rebuild would leave the size untouched.
  text->paragraphSpacing(60.0f);
  artboard->advance(0.0f);
  REQUIRE(!text->shape().empty());
  REQUIRE(!text->shape()[0].runs.empty());
  float sizeWithGap = text->shape()[0].runs[0].size;

  REQUIRE(sizeWithGap < sizeWithoutGap);
}

static std::vector<rive::Unichar> toUnicode(const char text[])
{
  std::vector<rive::Unichar> codePoints;
  const uint8_t* ptr = (const uint8_t*)text;
  const uint8_t* end = ptr + strlen(text);
  while (ptr < end)
  {
    codePoints.push_back(rive::UTF::NextUTF8(&ptr, end));
  }
  return codePoints;
}

TEST_CASE("range mapper maps words", "[text]")
{
  auto codePoints = toUnicode("one two three four");
  rive::RangeMapper rangeMapper;
  rangeMapper.fromWords(codePoints, 0, (uint32_t)codePoints.size());
  REQUIRE(rangeMapper.unitCount() == 4);
}

TEST_CASE("a run modifier range follows only the runs shaped", "[text]")
{
  auto file = ReadRiveFile("assets/modifier_to_run.riv");
  auto artboard = file->artboard();
  auto text = artboard->find<rive::Text>("Characters");
  REQUIRE(text != nullptr);
  auto group = text->modifierGroups()[0];
  auto run = group->ranges()[0]->run();
  REQUIRE(run->offset() == 4);

  text->runs()[0]->style(nullptr);
  text->markShapeDirty();
  artboard->advance(0.0f);
  CHECK(run->offset() == 0);
  for (int i = 0; i < 22; i++)
  {
    CHECK((group->coverage(i) != 0.0f) == (i < 5));
  }

  run->style(nullptr);
  text->markShapeDirty();
  artboard->advance(0.0f);
  for (int i = 0; i < 17; i++)
  {
    CHECK(group->coverage(i) == 0.0f);
  }
}

TEST_CASE("run modifier ranges select runs", "[text]")
{
  auto file = ReadRiveFile("assets/modifier_to_run.riv");
  auto artboard = file->artboard();

  artboard->advance(0.0f);
  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);

  {
    auto characterSelectedText = artboard->find<rive::Text>("Characters");
    REQUIRE(characterSelectedText != nullptr);
    REQUIRE(characterSelectedText->haveModifiers());
    REQUIRE(characterSelectedText->modifierGroups().size() == 2);
    auto firstModifierGroup = characterSelectedText->modifierGroups()[0];
    REQUIRE(firstModifierGroup->ranges().size() == 1);
    auto firstRange = firstModifierGroup->ranges()[0];
    REQUIRE(firstRange->run() != nullptr);
    for (int i = 0; i < 4; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
    // Run from 4-9 got selected.
    REQUIRE(firstRange->run()->offset() == 4);
    REQUIRE(firstRange->run()->length() == 5);
    for (int i = 4; i < 9; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) != 0.0f);
    }
    for (int i = 9; i < 26; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
  }
  {
    auto wordSelectedText = artboard->find<rive::Text>("Words");
    REQUIRE(wordSelectedText != nullptr);
    REQUIRE(wordSelectedText->haveModifiers());
    REQUIRE(wordSelectedText->modifierGroups().size() == 1);
    auto firstModifierGroup = wordSelectedText->modifierGroups()[0];
    REQUIRE(firstModifierGroup->ranges().size() == 1);
    auto firstRange = firstModifierGroup->ranges()[0];
    REQUIRE(firstRange->run() != nullptr);
    for (int i = 0; i < 4; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
    // Run from 4-34 got selected.
    REQUIRE(firstRange->run()->offset() == 4);
    auto text = firstRange->run()->text();
    REQUIRE(text.size() == 34);
    for (int i = 4; i < 39; i++)
    {
      if (rive::isWhiteSpace(text[i - 4]))
      {
        REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
      }
      else
      {
        REQUIRE(firstModifierGroup->coverage(i) != 0.0f);
      }
    }
    for (int i = 39; i < 50; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
  }
}

TEST_CASE("run modifier ranges select runs with varying text size", "[text]")
{
  auto file = ReadRiveFile("assets/test_modifier_run.riv");
  auto artboard = file->artboard();

  artboard->advance(0.0f);
  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);

  {
    /*
    Full text is:
    text for first run[UN]line separator[UN]text for second run
    [UN] is the united nations flag
    the first run is 18 characters long
    the second run is 16 characters long
    the second run is 20 characters long
    */
    auto characterSelectedText = artboard->find<rive::Text>("MultiRunText");
    REQUIRE(characterSelectedText != nullptr);
    REQUIRE(characterSelectedText->haveModifiers());
    REQUIRE(characterSelectedText->modifierGroups().size() == 1);
    auto firstModifierGroup = characterSelectedText->modifierGroups()[0];
    REQUIRE(firstModifierGroup->ranges().size() == 1);
    auto firstRange = firstModifierGroup->ranges()[0];
    REQUIRE(firstRange->run() != nullptr);
    for (int i = 0; i < 18; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
    // // Run from 18-33 got selected.
    REQUIRE(firstRange->run()->offset() == 18);
    REQUIRE(firstRange->run()->length() == 16);
    // We confirm that the size and the length of the text are different and
    // they're both correct
    REQUIRE(firstRange->run()->text().size() == 22);
    for (int i = 18; i < 34; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) != 0.0f);
    }
    for (int i = 34; i < 54; i++)
    {
      REQUIRE(firstModifierGroup->coverage(i) == 0.0f);
    }
  }
}

TEST_CASE("double new line type works", "[text]")
{
  auto file = ReadRiveFile("assets/double_line.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);

  auto styleObjects = artboard->find<rive::TextStyle>();
  REQUIRE(styleObjects.size() == 1);

  auto runObjects = artboard->find<rive::TextValueRun>();
  REQUIRE(runObjects.size() == 9);

  artboard->advance(0.0f);
  auto text = textObjects[0];
  auto lines = text->orderedLines();
  REQUIRE(lines.size() == 3);
}

TEST_CASE("can load and run opacity modifiers", "[text]")
{
  auto file = ReadRiveFile("assets/text_opacity_modifier.riv");
  auto artboard = file->artboardDefault();

  artboard->advance(0.0f);
  rive::NoOpRenderer renderer;
  artboard->draw(&renderer);
}

namespace
{
// Remembers the last color pushed, so a draw can tell which opacity it used.
class ColorRecordingPaint : public rive::RenderPaint
{
public:
  rive::ColorInt lastColor = 0;

  void style(rive::RenderPaintStyle) override {}
  void color(rive::ColorInt value) override { lastColor = value; }
  void thickness(float) override {}
  void join(rive::StrokeJoin) override {}
  void cap(rive::StrokeCap) override {}
  void blendMode(rive::BlendMode) override {}
  void shader(rive::rcp<rive::RenderShader>) override {}
  void shaderTransform(const rive::Mat2D&) override {}
  void invalidateStroke() override {}
};

class ColorRecordingFactory : public rive::NoOpFactory
{
public:
  rive::rcp<rive::RenderPaint> makeRenderPaint() override
  {
    return rive::make_rcp<ColorRecordingPaint>();
  }
};

// Records the alpha of every draw's paint.
class DrawCountingRenderer : public rive::NoOpRenderer
{
public:
  void drawPath(rive::RenderPath*, rive::RenderPaint* paint) override
  {
    alphas.push_back(
        rive::colorAlpha(static_cast<ColorRecordingPaint*>(paint)->lastColor));
  }
  std::vector<unsigned int> alphas;
};
} // namespace

TEST_CASE("a text paint's effect draws once across opacity buckets", "[text]")
{
  // Two texts, "afafafaf" each, whose modifier fades the first half to 0.5,
  // so their glyphs sit in two opacity buckets. WithTrim's fill also trims.
  ColorRecordingFactory factory;
  auto file = ReadRiveFile("assets/text_effect_opacity_buckets.riv", &factory);
  auto artboard = file->artboard();
  artboard->advance(0.0f);
  auto noTrim = artboard->find<rive::Text>("NoTrim");
  auto withTrim = artboard->find<rive::Text>("WithTrim");
  REQUIRE(noTrim != nullptr);
  REQUIRE(withTrim != nullptr);

  DrawCountingRenderer plain;
  noTrim->draw(&plain);
  REQUIRE(plain.alphas.size() == 2);
  CHECK(plain.alphas[0] == 255);
  CHECK(plain.alphas[1] < 255);

  // The trim is built from every glyph whichever bucket is drawing, so
  // drawing it per bucket would stack the same outline twice. It draws once,
  // at the highest opacity a glyph has.
  DrawCountingRenderer trimmed;
  withTrim->draw(&trimmed);
  REQUIRE(trimmed.alphas.size() == 1);
  CHECK(trimmed.alphas[0] == 255);
}

TEST_CASE("Zero width spaces are used to break words", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/zero_width_space_line_break.riv", &silver);

  auto artboard = file->artboardNamed("main");

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);
  auto textProp = vmi->propertyValue("txt")
                      ->as<rive::ViewModelInstanceString>();
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // set a long text that will cause an arbitrary text break looking like this
  // 12345678901234567
  // 890
  silver.addFrame();
  std::string text = "12345678901234567890";
  textProp->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  auto zeroWidthSpace = 8203;
  char c = static_cast<char>(zeroWidthSpace);
  silver.addFrame();
  // Insert a zero width space between the two number sequences
  // Now text should look like this
  // 1234567890
  // 1234567890
  text.insert(10, 1, c);
  textProp->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("zero_width_space_line_break"));
}

TEST_CASE("Word joiners are not used to break words", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/word_joiner_test.riv", &silver);

  auto artboard = file->artboardNamed("main");

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);
  auto textProp1 = vmi->propertyValue("txt1")
                       ->as<rive::ViewModelInstanceString>();
  auto textProp2 = vmi->propertyValue("txt2")
                       ->as<rive::ViewModelInstanceString>();
  auto textProp3 = vmi->propertyValue("txt3")
                       ->as<rive::ViewModelInstanceString>();
  auto textProp4 = vmi->propertyValue("txt4")
                       ->as<rive::ViewModelInstanceString>();
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // set a long text that will cause an arbitrary text break looking like this
  // 12345678901234567
  // 890
  silver.addFrame();
  std::string text = "123456789012345678901234567890";
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Word joiner character (U+2060) - insert as Unicode code point, not UTF-8
  // bytes
  auto wordJoiner = 0x2060; // Unicode code point for word joiner
  silver.addFrame();

  // Convert to UTF-8 using the existing UTF::Encode function
  uint8_t utf8Buffer[4];
  uint32_t utf8Length = rive::UTF::Encode(utf8Buffer, wordJoiner);
  std::string wordJoinerUtf8(reinterpret_cast<char*>(utf8Buffer), utf8Length);

  // The last 10 numbers will be joined and the word breaker won't apply
  // between them
  int ind = 30;
  while (ind-- > 21)
  {
    text.insert(ind, wordJoinerUtf8);
  }
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  ind++;
  // The middle 10 numbers are now also joined
  while (ind-- > 11)
  {
    text.insert(ind, wordJoinerUtf8);
  }
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Two sequences of 60 numbers separated by a new line
  text = "123456789012345678901234567890123456789012345678901234567890|\n12345"
         "6789012345678901234567890123456789012345678901234567890\n";

  silver.addFrame();
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  // Adding word joiners that spans both lines. New lines are still respected.
  ind = 51;
  while (ind-- > 21)
  {
    text.insert(ind, wordJoinerUtf8);
  }
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Two sequences of 60 numbers separated by a new line
  text = "123456789012345678901234567890123456789012345678901234567890|\n12345"
         "6789012345678901234567890123456789012345678901234567890\n";

  silver.addFrame();
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  // Adding multiple word joiners that spans both lines. New lines are still
  // respected. Extra joiners are skipped correctly
  ind = 51;
  while (ind-- > 21)
  {
    text.insert(ind, wordJoinerUtf8);
    text.insert(ind, wordJoinerUtf8);
    text.insert(ind, wordJoinerUtf8);
  }
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // six sequences of 10 numbers separated with spaces and a new line
  text = "1234567890 1234567890 1234567890 1234567890 1234567890 "
         "1234567890|\n12345"
         "67890 1234567890 1234567890 1234567890 1234567890 1234567890\n";

  silver.addFrame();
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  // Spaces and new lines take precedence over word joins
  ind = 51;
  while (ind-- > 21)
  {
    text.insert(ind, wordJoinerUtf8);
    text.insert(ind, wordJoinerUtf8);
    text.insert(ind, wordJoinerUtf8);
  }
  textProp1->propertyValue(text);
  textProp2->propertyValue(text);
  textProp3->propertyValue(text);
  textProp4->propertyValue(text);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("word_joiner_test"));
}

TEST_CASE("Fit font size", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/fit_font_size_test.riv", &silver);

  auto artboard = file->artboardDefault();

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);
  auto triggerProp = vmi->propertyValue("trigger")
                         ->as<rive::ViewModelInstanceTrigger>();

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  silver.addFrame();
  triggerProp->trigger();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("fit_font_size_test"));
}

TEST_CASE("Vertical Trim", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/text_vertical_trim_test.riv", &silver);

  auto artboard = file->artboardDefault();

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  int frames = (int)(1.0f / 0.16f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.16f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("text_vertical_trim_test"));
}

// Renders a text/layout matrix for five frames against the named silver.
static void checkTextLayoutSilver(const char* asset, const char* silverName)
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile(asset, &silver);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->defaultStateMachine();
  auto vmi = file->createDefaultViewModelInstance(artboard.get());
  if (vmi != nullptr)
  {
    if (stateMachine != nullptr)
    {
      stateMachine->bindViewModelInstance(vmi);
    }
    else
    {
      artboard->bindViewModelInstance(vmi);
    }
  }

  auto advance = [&](float dt) {
    if (stateMachine != nullptr)
    {
      stateMachine->advanceAndApply(dt);
    }
    else
    {
      artboard->advance(dt);
    }
  };

  advance(0.0f);
  artboard->draw(renderer.get());
  for (int i = 0; i < 4; i++)
  {
    silver.addFrame();
    advance(0.016f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches(silverName));
}

// These two assets are the same scene and differ only in their header's minor
// version (see gen_layout_text_match.py), so any difference between the two
// silvers is attributable to the Text::import gate and nothing else.
//
// Below 7.3, FileFeatures::layoutSizesBox stays off: an auto-sized text keeps
// content-sized bounds and every overflow mode stays inert, so the six
// overflow modes in each half of the matrix all render identically.
TEST_CASE("Text box keeps its content size before 7.3", "[silver]")
{
  checkTextLayoutSilver("assets/layout_text_match.riv", "layout_text_match");
}

// At 7.3 the box takes the layout's size and the overflow modes engage, so the
// matrix fans out. Rows 15-18 cover verticalAlign middle/bottom over both a
// taller box (minHeight) and a shorter one (maxHeight, where align and line
// culling interact).
TEST_CASE("Text box matches layout-controlled size", "[silver]")
{
  checkTextLayoutSilver(
      "assets/layout_text_match_7_3.riv",
      "layout_text_match_7_3");
}

// The two assets are the same scene apart from the version stamp and two
// inert ComponentOrigin children (the editor materialises those on selection;
// neither file carries a pivotOrigin), so they are authored exports rather
// than a generated pair.
TEST_CASE("Middle-aligned hug-layout text before 7.3", "[silver]")
{
  checkTextLayoutSilver(
      "assets/layout/text_layout_pre_7_3.riv",
      "text_layout_pre_7_3");
}

TEST_CASE("Middle-aligned hug-layout text at 7.3", "[silver]")
{
  checkTextLayoutSilver("assets/layout/text_layout_7_3.riv", "text_layout_7_3");
}

TEST_CASE("Fit font size with varying sizes", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/text_fit_test.riv", &silver);

  auto artboard = file->artboardDefault();

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.032f);
  artboard->draw(renderer.get());

  int frames = (int)(3.0f / 0.032f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.032f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("text_fit_test"));
}

TEST_CASE("Text with background color with active feather", "[text]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/text_background_feather_test.riv", &silver);

  auto artboard = file->artboardDefault();

  silver.frameSize(artboard->width(), artboard->height());

  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get()->viewModelId(), 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.032f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("text_background_feather_test"));
}
// A fitFontSize text used to leave dead space under itself: measure() sized
// the box from the *authored* font, so a hug slot reserved room the shrunk
// text never filled. `fit_font_size_hug_test.riv` is a 175pt no-wrap title in
// a hug layout with a bar below it; the fit drops the font to 121pt (0.691x),
// which used to leave ~131px of gap.
//
// The new measure is gated on the file version (7.4) *and* the authored
// Text::fitFontSizeResizesBox flag, so all three combinations are walked off
// one asset -- the 7.4 copy is the same bytes with the header's minor version
// stamped up.
static rive::rcp<rive::File> importTextWithMinorVersion(uint8_t minor)
{
  auto bytes = ReadFile("assets/fit_font_size_hug_test.riv");
  // "RIVE", then varuint major, varuint minor. Both versions in play here
  // are single-byte varuints, so the minor is just byte 5.
  REQUIRE(bytes.size() > 5);
  REQUIRE(bytes[4] == 7);
  bytes[5] = minor;

  rive::ImportResult result;
  auto file = rive::File::import(bytes, &gNoOpFactory, &result);
  REQUIRE(result == rive::ImportResult::success);
  REQUIRE(file != nullptr);
  return file;
}

// Advances the artboard and reports (hug slot height, y of the bar below it).
static std::pair<float, float> solveTitleLayout(
    rive::File* file,
    bool resizesBox)
{
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  auto texts = artboard->find<rive::Text>();
  rive::Text* title = nullptr;
  for (auto text : texts)
  {
    if (!text->runs().empty() && !text->runs()[0]->text().empty())
    {
      title = text;
      break;
    }
  }
  REQUIRE(title != nullptr);
  REQUIRE(title->overflow() == rive::TextOverflow::fitFontSize);
  title->fitFontSizeResizesBox(resizesBox);

  auto stateMachine = artboard->stateMachineAt(0);
  REQUIRE(stateMachine != nullptr);
  int viewModelId = artboard->viewModelId();
  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);

  REQUIRE(title->parent()->is<rive::LayoutComponent>());
  auto hug = title->parent()->as<rive::LayoutComponent>();
  REQUIRE(hug->parent()->is<rive::LayoutComponent>());
  auto container = hug->parent()->as<rive::LayoutComponent>();

  rive::LayoutComponent* bar = nullptr;
  for (auto child : container->children())
  {
    if (child != hug && child->is<rive::LayoutComponent>())
    {
      bar = child->as<rive::LayoutComponent>();
      break;
    }
  }
  REQUIRE(bar != nullptr);
  return {hug->layoutHeight(), bar->layoutY()};
}

TEST_CASE("fitFontSize hug slot keeps the authored size before 7.4", "[text]")
{
  auto file = importTextWithMinorVersion(3);
  auto [hugHeight, barY] = solveTitleLayout(file.get(), true);
  // Measured at 175pt even though the text draws at 121pt, so the bar sits
  // ~131px lower than the text it follows. The flag is on here; the version
  // gate is what holds the old behavior in place.
  CHECK(hugHeight == Approx(423.49f).margin(0.5f));
  CHECK(barY == Approx(439.49f).margin(0.5f));
}

TEST_CASE("fitFontSize hug slot tracks the fitted text at 7.4", "[text]")
{
  auto file = importTextWithMinorVersion(4);
  auto [hugHeight, barY] = solveTitleLayout(file.get(), true);
  // 423.49 * (121/175) -- the slot now matches the text actually drawn, and
  // the bar closes up against it (8px padding either side).
  CHECK(hugHeight == Approx(292.81f).margin(0.5f));
  CHECK(barY == Approx(308.81f).margin(0.5f));
}

TEST_CASE("fitFontSize hug slot honors fitFontSizeResizesBox at 7.4", "[text]")
{
  auto file = importTextWithMinorVersion(4);
  auto [hugHeight, barY] = solveTitleLayout(file.get(), false);
  // Version is new enough, but the author turned the behavior off.
  CHECK(hugHeight == Approx(423.49f).margin(0.5f));
  CHECK(barY == Approx(439.49f).margin(0.5f));
}

// A fitFontSize text in a hug slot must not shrink just because it is
// vertically trimmed. The hug box is measured *from the text*, and
// computeVerticalTrim takes the trim band off that measurement, so the slot
// the layout hands back (effectiveHeight()) is already trimmed. The fit
// predicate used to compare the untrimmed content height against it, so the
// trim band was charged twice: the font shrank by exactly the band that had
// been removed, and the dead space the trim was meant to delete came back.
//
// Same asset as the tests above, with a short run so the fit is height-bound
// rather than width-bound -- that is the axis the trim moves.
static void checkTrimmedHugFit(
    rive::TextTrimTop top,
    rive::TextTrimBottom bottom,
    float* outHugHeight,
    float* outFittedSize)
{
  auto file = importTextWithMinorVersion(4);
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  rive::Text* title = nullptr;
  for (auto text : artboard->find<rive::Text>())
  {
    if (!text->runs().empty() && !text->runs()[0]->text().empty())
    {
      title = text;
      break;
    }
  }
  REQUIRE(title != nullptr);
  REQUIRE(title->overflow() == rive::TextOverflow::fitFontSize);
  title->fitFontSizeResizesBox(true);
  title->runs()[0]->text("Ag");
  title->verticalTrimValue(rive::packTextVerticalTrim(top, bottom));

  auto stateMachine = artboard->stateMachineAt(0);
  REQUIRE(stateMachine != nullptr);
  int viewModelId = artboard->viewModelId();
  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);

  REQUIRE(title->parent()->is<rive::LayoutComponent>());
  *outHugHeight = title->parent()->as<rive::LayoutComponent>()->layoutHeight();

  // The shaped runs carry the size the fit actually chose.
  REQUIRE(title->shape().size() == 1);
  REQUIRE(!title->shape()[0].runs.empty());
  *outFittedSize = title->shape()[0].runs[0].size;
}

TEST_CASE("vertical trim does not shrink a fitFontSize hug text", "[text]")
{
  float untrimmedHeight = 0.0f;
  float untrimmedSize = 0.0f;
  checkTrimmedHugFit(
      rive::TextTrimTop::none,
      rive::TextTrimBottom::none,
      &untrimmedHeight,
      &untrimmedSize);

  float trimmedHeight = 0.0f;
  float trimmedSize = 0.0f;
  checkTrimmedHugFit(
      rive::TextTrimTop::cap,
      rive::TextTrimBottom::alphabetic,
      &trimmedHeight,
      &trimmedSize);

  // Nothing constrains this text -- the hug slot comes from the text itself
  // -- so the fit is a no-op on both. The authored size is 175pt.
  CHECK(untrimmedSize == Approx(175.0f).margin(0.01f));
  // Used to fit to 105pt (0.6x): the 84.4px trim band charged twice.
  CHECK(trimmedSize == Approx(untrimmedSize).margin(0.01f));

  // The trim still does its job on the box: the slot loses the band.
  CHECK(trimmedHeight < untrimmedHeight);
  CHECK(untrimmedHeight == Approx(211.74f).margin(0.5f));
  CHECK(trimmedHeight == Approx(127.32f).margin(0.5f));
}

TEST_CASE("fitFontSize measure returns for a huge font size", "[text]")
{
  auto file = importTextWithMinorVersion(4);
  auto artboard = file->artboardDefault();
  rive::Text* title = nullptr;
  for (auto text : artboard->find<rive::Text>())
  {
    if (!text->runs().empty() && !text->runs()[0]->text().empty())
    {
      title = text;
      break;
    }
  }
  REQUIRE(title != nullptr);
  title->fitFontSizeResizesBox(true);
  for (float size : {INFINITY, NAN, 3e9f})
  {
    for (auto style : artboard->find<rive::TextStyle>())
    {
      style->fontSize(size);
    }
    title->measureLayout(
        1e38f,
        rive::LayoutMeasureMode::atMost,
        1e38f,
        rive::LayoutMeasureMode::atMost);
    artboard->advance(0.0f);
  }
}

TEST_CASE("Text with fit font size correctly resizes its text box", "[silver]")
{
  rive::SerializingFactory silver;
  auto file = ReadRiveFile("assets/fit_font_size_hug_test.riv", &silver);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get());

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  silver.addFrame();
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("fit_font_size_hug_test"));
}
TEST_CASE("wordBreak reaches the line breaker from the Text object", "[text]")
{
  // Squeeze ellipsis.riv's copy into a box narrow enough that a word has to
  // overflow it, which is the only situation the three modes disagree in.
  // Overflow has to be visible or the extra lines get clipped away before
  // orderedLines sees them.
  auto file = ReadRiveFile("assets/ellipsis.riv");
  auto artboard = file->artboard();

  auto textObjects = artboard->find<rive::Text>();
  REQUIRE(textObjects.size() == 1);
  auto text = textObjects[0];
  text->overflow(rive::TextOverflow::visible);
  text->sizingValue((uint8_t)rive::TextSizing::fixed);
  text->width(30.0f);

  // Nothing in the file sets the property, so it lands on the historical
  // behavior.
  REQUIRE(text->wordBreak() == rive::TextWordBreak::breakWord);
  artboard->advance(0.0f);
  size_t breakWordLines = text->orderedLines().size();

  text->wordBreakValue((uint8_t)rive::TextWordBreak::normal);
  artboard->advance(0.0f);
  size_t normalLines = text->orderedLines().size();

  text->wordBreakValue((uint8_t)rive::TextWordBreak::breakAll);
  artboard->advance(0.0f);
  size_t breakAllLines = text->orderedLines().size();

  // normal never cuts a word, so it needs the fewest lines. breakAll packs
  // each line to the edge, so it needs fewer than breakWord, which starts a
  // fresh line for a word before it starts cutting it.
  REQUIRE(normalLines < breakAllLines);
  REQUIRE(breakAllLines < breakWordLines);

  // Setting it back restores the original layout.
  text->wordBreakValue((uint8_t)rive::TextWordBreak::breakWord);
  artboard->advance(0.0f);
  REQUIRE(text->orderedLines().size() == breakWordLines);
}

#ifdef WITH_RIVE_TOOLS
// The layout measures a text through measure(), and changing the text marks
// the layout dirty before the solve, so that one solve already sizes it.
// Rebuilding the render styles afterwards used to mark it dirty again, a
// second full solve after every text change -- a HUD updating a lap timer
// paid for two layouts of the whole tree each frame. Driven through the
// artboard alone: the asset's state machine animates a Solo, which re-dirties
// the layout every frame on its own.
TEST_CASE("A text change re-solves its hug layout once", "[text]")
{
  auto file = ReadRiveFile("assets/layout/text_layout_7_3.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);

  rive::TextValueRun* run = nullptr;
  rive::LayoutComponent* layout = nullptr;
  for (auto candidate : artboard->find<rive::TextValueRun>())
  {
    auto parent = candidate->textComponent()->parent();
    if (parent != nullptr && parent->is<rive::LayoutComponent>() &&
        !parent->is<rive::Artboard>())
    {
      run = candidate;
      layout = parent->as<rive::LayoutComponent>();
      break;
    }
  }
  REQUIRE(run != nullptr);
  const float widthBefore = layout->layoutWidth();

  int dirtied = 0;
  artboard->callbackUserData = &dirtied;
  artboard->onLayoutDirty([](void* data) { (*(int*)data)++; });
  artboard->advance(0.0f);
  REQUIRE(dirtied == 0);

  run->text(run->text() + " and then some more words");
  artboard->advance(0.016f);
  CHECK(dirtied == 1);
  // One solve is enough: the hug layout already wraps the longer text.
  CHECK(layout->layoutWidth() > widthBefore);

  // Nothing was left owed.
  dirtied = 0;
  artboard->advance(0.016f);
  CHECK(dirtied == 0);
}

TEST_CASE("A text change in a hug layout shapes the text once", "[text]")
{
  auto file = ReadRiveFile("assets/layout/text_layout_7_3.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);

  rive::TextValueRun* run = nullptr;
  for (auto candidate : artboard->find<rive::TextValueRun>())
  {
    auto parent = candidate->textComponent()->parent();
    if (parent != nullptr && parent->is<rive::LayoutComponent>() &&
        !parent->is<rive::Artboard>())
    {
      run = candidate;
      break;
    }
  }
  REQUIRE(run != nullptr);
  auto text = run->textComponent()->as<rive::Text>();
  artboard->advance(0.0f);
  size_t shaped = text->shapeCount();

  // The layout measures the changed text, then the update lays it out: the
  // update takes the shape the measure made.
  run->text(run->text() + " and then some more words");
  artboard->advance(0.016f);
  CHECK(text->shapeCount() == shaped + 1);

  // Measuring it again, unchanged, takes the update's shape.
  shaped = text->shapeCount();
  text->measureLayout(
      200.0f,
      rive::LayoutMeasureMode::atMost,
      200.0f,
      rive::LayoutMeasureMode::atMost);
  CHECK(text->shapeCount() == shaped);
}
#endif

// The size of the hug layout around [asset]'s first text in a layout, after
// [setup] runs before the first layout and [change] runs after it.
static rive::Vec2D hugTextLayoutSize(
    const char* asset,
    const std::function<void(rive::TextValueRun*)>& setup,
    const std::function<void(rive::Text*)>& change)
{
  auto file = ReadRiveFile(asset);
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  rive::TextValueRun* run = nullptr;
  rive::LayoutComponent* layout = nullptr;
  for (auto candidate : artboard->find<rive::TextValueRun>())
  {
    auto parent = candidate->textComponent()->parent();
    if (parent != nullptr && parent->is<rive::LayoutComponent>() &&
        !parent->is<rive::Artboard>())
    {
      run = candidate;
      layout = parent->as<rive::LayoutComponent>();
      break;
    }
  }
  REQUIRE(run != nullptr);
  setup(run);
  artboard->advance(0.0f);
  if (change)
  {
    change(run->textComponent()->as<rive::Text>());
    artboard->advance(0.016f);
  }
  return rive::Vec2D(layout->layoutWidth(), layout->layoutHeight());
}

// Paragraph spacing changes only the paint, but measure() adds it, so the
// layout has to measure the text again: changing it after the first layout
// has to land where setting it before would have. This asset's layout hugs
// its text's height.
TEST_CASE("Paragraph spacing re-measures a hug layout's text", "[text]")
{
  const char* asset = "assets/layout_text_match_7_3.riv";
  auto twoParagraphs = [](rive::TextValueRun* run) {
    run->text("first paragraph\nsecond paragraph");
  };
  auto spaced = [](rive::Text* text) {
    text->paragraphSpacing(text->paragraphSpacing() + 40.0f);
  };
  auto unspaced = hugTextLayoutSize(asset, twoParagraphs, nullptr);
  auto fresh = hugTextLayoutSize(
      asset,
      [&](rive::TextValueRun* run) {
        twoParagraphs(run);
        spaced(run->textComponent()->as<rive::Text>());
      },
      nullptr);
  auto changed = hugTextLayoutSize(asset, twoParagraphs, spaced);
  REQUIRE(fresh.y > unspaced.y);
  CHECK(changed.x == fresh.x);
  CHECK(changed.y == fresh.y);
}

// Same for the origin: a baseline origin is paint and transform only, but
// measure() reports the first line moved up.
TEST_CASE("Text origin re-measures a hug layout's text", "[text]")
{
  const char* asset = "assets/layout/text_layout_7_3.riv";
  auto nothing = [](rive::TextValueRun*) {};
  auto baseline = [](rive::Text* text) {
    text->originValue((uint8_t)rive::TextOrigin::baseline);
  };
  auto top = hugTextLayoutSize(asset, nothing, nullptr);
  auto fresh = hugTextLayoutSize(
      asset,
      [&](rive::TextValueRun* run) {
        baseline(run->textComponent()->as<rive::Text>());
      },
      nullptr);
  auto changed = hugTextLayoutSize(asset, nothing, baseline);
  REQUIRE(fresh.y != top.y);
  CHECK(changed.x == fresh.x);
  CHECK(changed.y == fresh.y);
}

// text_variation_modifier_hug.riv: a hug layout around a text in a variable
// font, with a modifier group setting the whole text's width axis (wdth 100).
static rive::LayoutComponent* variationModifiedHug(
    rive::Artboard* artboard,
    rive::TextValueRun** run)
{
  *run = artboard->find<rive::TextValueRun>("Run");
  REQUIRE(*run != nullptr);
  return (*run)->textComponent()->parent()->as<rive::LayoutComponent>();
}

#ifdef WITH_RIVE_TOOLS
// The modifier made a new font on every styling pass, so the shape never
// matched what the layout measured and every change solved twice.
TEST_CASE("A variation-modified text re-solves its hug layout once", "[text]")
{
  // Where the layout settles with the longer text from the start.
  float settled = 0.0f;
  {
    auto file = ReadRiveFile("assets/text_variation_modifier_hug.riv");
    auto artboard = file->artboardDefault();
    REQUIRE(artboard != nullptr);
    rive::TextValueRun* run = nullptr;
    auto layout = variationModifiedHug(artboard.get(), &run);
    run->text(run->text() + " text");
    for (int i = 0; i < 10; i++)
    {
      artboard->advance(0.016f);
    }
    settled = layout->layoutWidth();
  }

  auto file = ReadRiveFile("assets/text_variation_modifier_hug.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  rive::TextValueRun* run = nullptr;
  auto layout = variationModifiedHug(artboard.get(), &run);
  for (int i = 0; i < 10; i++)
  {
    artboard->advance(0.016f);
  }

  int dirtied = 0;
  artboard->callbackUserData = &dirtied;
  artboard->onLayoutDirty([](void* data) { (*(int*)data)++; });
  artboard->advance(0.0f);
  REQUIRE(dirtied == 0);

  run->text(run->text() + " text");
  artboard->advance(0.016f);
  CHECK(dirtied == 1);
  // The one solve already lands where the layout settles.
  CHECK(layout->layoutWidth() == settled);

  dirtied = 0;
  artboard->advance(0.016f);
  CHECK(dirtied == 0);
}
#endif

// Keeping the modifier's font must not keep it past a change: a new axis
// value after the first layout has to shape where setting it before would.
// Read off the shaped glyphs, not the layout: a hug layout sizes to the text
// without its modifiers, here and on master alike.
TEST_CASE("A variation modifier change reshapes its text", "[text]")
{
  auto shapedWidthAfter = [](bool before, bool after) {
    auto file = ReadRiveFile("assets/text_variation_modifier_hug.riv");
    auto artboard = file->artboardDefault();
    REQUIRE(artboard != nullptr);
    auto modifier = artboard->find<rive::TextVariationModifier>("Width");
    REQUIRE(modifier != nullptr);
    rive::TextValueRun* run = nullptr;
    variationModifiedHug(artboard.get(), &run);
    if (before)
    {
      modifier->axisValue(200.0f);
    }
    artboard->advance(0.0f);
    if (after)
    {
      modifier->axisValue(200.0f);
      artboard->advance(0.016f);
    }
    float width = 0.0f;
    auto text = run->textComponent()->as<rive::Text>();
    for (const auto& line : text->orderedLines())
    {
      for (auto [glyphRun, glyphIndex] : line)
      {
        width += glyphRun->advances[glyphIndex];
      }
    }
    return width;
  };
  float narrow = shapedWidthAfter(false, false);
  float fresh = shapedWidthAfter(true, false);
  float changed = shapedWidthAfter(false, true);
  REQUIRE(fresh > narrow);
  CHECK(changed == fresh);
}

// text_style_axis_hug.riv, from assets/rml/text_style_axis_hug.rml: a hug
// text in a variable font whose style sets the weight axis.
TEST_CASE("A text style axis change sizes its hug layout at once", "[text]")
{
  auto hugWidthAfter = [](bool before, bool after) {
    auto file = ReadRiveFile("assets/text_style_axis_hug.riv");
    auto artboard = file->artboardDefault();
    REQUIRE(artboard != nullptr);
    auto axes = artboard->find<rive::TextStyleAxis>();
    REQUIRE(axes.size() == 1);
    auto texts = artboard->find<rive::Text>();
    REQUIRE(texts.size() == 1);
    if (before)
    {
      axes[0]->axisValue(700.0f);
    }
    artboard->advance(0.0f);
    if (after)
    {
      axes[0]->axisValue(700.0f);
      artboard->advance(0.016f);
    }
    return rive::LayoutNodeProvider::from(texts[0])->layoutBounds().width();
  };
  float regular = hugWidthAfter(false, false);
  float fresh = hugWidthAfter(true, false);
  float changed = hugWidthAfter(false, true);
  REQUIRE(fresh != regular);
  CHECK(changed == fresh);
}
