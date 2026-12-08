#if defined(WITH_RIVE_TEXT) && !defined(RIVE_NO_CORETEXT)

// #if defined(TARGET_OS_IPHONE) || defined(TARGET_OS_SIMULATOR)
// #else
#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include <CoreText/CoreText.h>
#include <CoreText/CTFontManager.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreFoundation/CoreFoundation.h>
// #endif

#include "rive/math/math_types.hpp"
#include "rive/text_engine.hpp"
#include "rive/text/font_hb.hpp"
#include "rive/text/font_hb_apple.hpp"
#include "rive/text/text_language.hpp"
#include "rive/text/utf.hpp"

#include "hb-coretext.h"
#include "hb-ot.h"

constexpr int kStdScale = 2048;
constexpr float gInvScale = 1.0f / kStdScale;

using rive::SystemShaping;

struct AutoUTF16;

class CoreTextHBFont : public HBFont
{
private:
  CTFontRef m_ctFont;
  SystemShaping m_shaping;
  // The language this font shapes fallback text in, or none for the run's
  // own. See makeFontFromSystemInstance.
  rive::TextLanguageId m_shapingLanguage;
  // Guards m_cascadeFonts. Shaping threads share this font.
  std::mutex m_cascadeFontsMutex;
  // Fonts for the cascade fonts Core Text picked, so reshaping reuses them.
  std::vector<std::pair<CTFontRef, rive::rcp<rive::Font>>> m_cascadeFonts;

  // Returns this thread's font for [cascadeFont], a font in this font's
  // cascade, creating it on first use. A font's glyph path cache belongs to one
  // thread, so each thread draws with its own (see HBFont::forThisThread).
  rive::rcp<rive::Font> fontForCascadeFont(CTFontRef cascadeFont);

  // Converts [run], one font's glyphs in a line Core Text shaped for
  // [textRun], to a glyph run in logical order. [runOrigin] is the run's left
  // edge in the line and [runWidth] its width. [utf16] is the text the line
  // was made from, and [clusterStarts] comes from cluster_starts.
  rive::GlyphRun glyphRunForCTRun(
      CTRunRef run,
      double runOrigin,
      double runWidth,
      unsigned textStart,
      const rive::TextRun& textRun,
      const AutoUTF16& utf16,
      const std::vector<uint32_t>& clusterStarts);

public:
  CoreTextHBFont(
      hb_font_t* font,
      CTFontRef ctFont,
      SystemShaping shaping,
      rive::TextLanguageId shapingLanguage);
  ~CoreTextHBFont() override;

  void shapeFallbackRun(
      rive::SimpleArrayBuilder<rive::GlyphRun>& gruns,
      const rive::Unichar text[],
      const unsigned textStart,
      const rive::TextRun& textRun,
      const rive::TextRun& originalTextRun,
      const uint32_t fallbackIndex,
      const FallbackChain* chain) override;

  rive::RawPath drawGlyphPath(rive::GlyphID glyph) const override;
};

struct HBCTFaceData
{
  CTFontRef ctFont;
};

static void hb_ct_face_data_destroy(void* userData)
{
  auto data = static_cast<HBCTFaceData*>(userData);
  if (data != nullptr)
  {
    if (data->ctFont != nullptr)
    {
      CFRelease(data->ctFont);
    }
    delete data;
  }
}

static hb_blob_t* hb_ct_reference_table(
    hb_face_t*, hb_tag_t tag, void* userData)
{
  auto data = static_cast<HBCTFaceData*>(userData);
  if (data == nullptr || data->ctFont == nullptr)
  {
    return hb_blob_get_empty();
  }

  CFDataRef table = CTFontCopyTable(
      data->ctFont,
      static_cast<CTFontTableTag>(tag),
      kCTFontTableOptionNoOptions);
  if (table == nullptr)
  {
    return hb_blob_get_empty();
  }

  const char* bytes = reinterpret_cast<const char*>(CFDataGetBytePtr(table));
  const auto length = static_cast<unsigned int>(CFDataGetLength(table));

  return hb_blob_create(
      bytes,
      length,
      HB_MEMORY_MODE_READONLY,
      (void*)table,
      [](void* blobUserData) {
        CFRelease(static_cast<CFDataRef>(blobUserData));
      });
}

static hb_font_t* hb_font_create_from_ct_tables(CTFontRef ctFont)
{
  if (ctFont == nullptr)
  {
    return nullptr;
  }

  auto* faceData = new HBCTFaceData{(CTFontRef)CFRetain(ctFont)};
  hb_face_t* face = hb_face_create_for_tables(
      hb_ct_reference_table, faceData, hb_ct_face_data_destroy);
  if (face == nullptr)
  {
    hb_ct_face_data_destroy(faceData);
    return nullptr;
  }

  const unsigned int upem = (unsigned int)CTFontGetUnitsPerEm(ctFont);
  if (upem > 0)
  {
    hb_face_set_upem(face, upem);
  }

  hb_font_t* font = hb_font_create(face);
  hb_face_destroy(face);
  return font;
}

// The axis values of [ctFont]'s own instance: a system font's weight axis
// doesn't follow the OpenType scale, and its optical size follows its point
// size. When Core Text draws the glyphs (see drawGlyphPath), HarfBuzz must
// measure this instance, or it spaces glyphs for outlines that aren't drawn.
// Core Text leaves out axes at their default.
static std::vector<hb_variation_t> native_variations(CTFontRef ctFont)
{
  std::vector<hb_variation_t> variations;
  CFDictionaryRef axes = CTFontCopyVariation(ctFont);
  if (axes != nullptr)
  {
    CFDictionaryApplyFunction(
        axes,
        [](const void* key, const void* value, void* context) {
          int64_t tag = 0;
          double axisValue = 0;
          if (CFNumberGetValue((CFNumberRef)key, kCFNumberSInt64Type, &tag) &&
              CFNumberGetValue(
                  (CFNumberRef)value, kCFNumberDoubleType, &axisValue))
          {
            static_cast<std::vector<hb_variation_t>*>(context)->push_back(
                {(hb_tag_t)tag, (float)axisValue});
          }
        },
        &variations);
    CFRelease(axes);
  }
  return variations;
}

// Makes the font for [systemFont]. HarfBuzz reads [variations] when it has
// any, and otherwise the native font's own axis values.
static rive::rcp<rive::Font> make_core_text_font(
    void* systemFont,
    SystemShaping shaping,
    const std::vector<hb_variation_t>& variations,
    rive::TextLanguageId shapingLanguage)
{
  CTFontRef ctFont = (CTFontRef)systemFont;
  bool isCopy = false;
  if (CTFontGetSize(ctFont) != kStdScale)
  {
    // Need the font sized at our magic scale so we can extract normalized
    // path data.
    ctFont = CTFontCreateCopyWithAttributes(
        ctFont, kStdScale, nullptr, nullptr);
    isCopy = true;
  }

  rive::rcp<rive::Font> riveFont;
  hb_font_t* font = hb_font_create_from_ct_tables(ctFont);
  if (font == nullptr)
  {
    font = hb_coretext_font_create(ctFont);
  }
  if (font)
  {
    riveFont = rive::rcp<rive::Font>(
        new CoreTextHBFont(font, ctFont, shaping, shapingLanguage));
    const std::vector<hb_variation_t> used = variations.empty()
                                                 ? native_variations(ctFont)
                                                 : variations;
    hb_font_set_variations(font, used.data(), (unsigned int)used.size());
  }
  if (isCopy)
  {
    CFRelease(ctFont);
  }
  return riveFont;
}

rive::rcp<rive::Font> HBFont::FromSystem(
    void* systemFont, bool useSystemShaper, uint16_t weight, uint8_t width)
{
  return make_core_text_font(
      systemFont,
      useSystemShaper ? SystemShaping::coreText : SystemShaping::harfBuzz,
      {
          {HB_OT_TAG_VAR_AXIS_WEIGHT, (float)weight},
          {HB_OT_TAG_VAR_AXIS_WIDTH, (float)width},
      },
      rive::TextLanguages::none);
}

rive::rcp<rive::Font> rive::makeFontFromSystemInstance(
    void* systemFont, SystemShaping shaping, const std::string& shapingLanguage)
{
  return make_core_text_font(
      systemFont, shaping, {}, rive::TextLanguages::intern(shapingLanguage));
}

template <size_t N, typename T> class AutoSTArray
{
  T m_storage[N];
  T* m_ptr;
  const size_t m_count;

public:
  AutoSTArray(size_t n) : m_count(n)
  {
    m_ptr = m_storage;
    if (n > N)
    {
      m_ptr = new T[n];
    }
  }
  ~AutoSTArray()
  {
    if (m_ptr != m_storage)
    {
      delete[] m_ptr;
    }
  }

  T* data() const { return m_ptr; }

  T& operator[](size_t index)
  {
    assert(index < m_count);
    return m_ptr[index];
  }
};
template <typename T> class AutoCF
{
  T m_obj;

public:
  AutoCF(T obj = nullptr) : m_obj(obj) {}
  AutoCF(const AutoCF& other)
  {
    if (other.m_obj)
    {
      CFRetain(other.m_obj);
    }
    m_obj = other.m_obj;
  }
  AutoCF(AutoCF&& other)
  {
    m_obj = other.m_obj;
    other.m_obj = nullptr;
  }
  ~AutoCF()
  {
    if (m_obj)
    {
      CFRelease(m_obj);
    }
  }

  AutoCF& operator=(const AutoCF& other)
  {
    if (m_obj != other.m_obj)
    {
      if (other.m_obj)
      {
        CFRetain(other.m_obj);
      }
      if (m_obj)
      {
        CFRelease(m_obj);
      }
      m_obj = other.m_obj;
    }
    return *this;
  }

  void reset(T obj)
  {
    if (obj != m_obj)
    {
      if (m_obj)
      {
        CFRelease(m_obj);
      }
      m_obj = obj;
    }
  }

  operator T() const { return m_obj; }
  operator bool() const { return m_obj != nullptr; }
  T get() const { return m_obj; }
};

struct AutoUTF16
{
  std::vector<uint16_t> array;
  std::vector<uint32_t> scalarIndices;

  AutoUTF16(const rive::Unichar uni[], int count)
  {
    array.reserve(count);
    scalarIndices.reserve(count);
    for (int scalarIndex = 0; scalarIndex < count; ++scalarIndex)
    {
      uint16_t tmp[2];
      int n = rive::UTF::ToUTF16(uni[scalarIndex], tmp);

      for (int unitIndex = 0; unitIndex < n; ++unitIndex)
      {
        array.push_back(tmp[unitIndex]);
        scalarIndices.push_back((uint32_t)scalarIndex);
      }
    }
  }
};

static void apply_element(void* ctx, const CGPathElement* element)
{
  auto path = (rive::RawPath*)ctx;
  const CGPoint* points = element->points;

  switch (element->type)
  {
    case kCGPathElementMoveToPoint:
      path->moveTo(
          (float)points[0].x * gInvScale, (float)-points[0].y * gInvScale);
      break;

    case kCGPathElementAddLineToPoint:
      path->lineTo(
          (float)points[0].x * gInvScale, (float)-points[0].y * gInvScale);
      break;

    case kCGPathElementAddQuadCurveToPoint:

      path->quadToCubic(
          (float)points[0].x * gInvScale,
          (float)-points[0].y * gInvScale,
          (float)points[1].x * gInvScale,
          (float)-points[1].y * gInvScale);
      break;

    case kCGPathElementAddCurveToPoint:

      path->cubicTo(
          (float)points[0].x * gInvScale,
          (float)-points[0].y * gInvScale,
          (float)points[1].x * gInvScale,
          (float)-points[1].y * gInvScale,
          (float)points[2].x * gInvScale,
          (float)-points[2].y * gInvScale);
      break;

    case kCGPathElementCloseSubpath:
      path->close();
      break;

    default:
      assert(false);
      break;
  }
}

static bool ct_extract_glyph_path(
    CTFontRef ctFont, rive::GlyphID glyph, rive::RawPath* outPath)
{
  if (ctFont == nullptr)
  {
    return false;
  }
  AutoCF<CGPathRef> cgPath = CTFontCreatePathForGlyph(ctFont, glyph, nullptr);
  if (!cgPath)
  {
    return false;
  }
  CGPathApply(cgPath.get(), outPath, apply_element);
  return true;
}

CoreTextHBFont::CoreTextHBFont(
    hb_font_t* font,
    CTFontRef ctFont,
    SystemShaping shaping,
    rive::TextLanguageId shapingLanguage)
    : m_ctFont(ctFont ? (CTFontRef)CFRetain(ctFont) : nullptr)
    , m_shaping(shaping)
    , m_shapingLanguage(shapingLanguage)
    , HBFont(font)
{}

CoreTextHBFont::~CoreTextHBFont()
{
  if (m_ctFont)
  {
    CFRelease(m_ctFont);
  }
  for (auto& cascadeFont : m_cascadeFonts)
  {
    CFRelease(cascadeFont.first);
  }
}

rive::rcp<rive::Font> CoreTextHBFont::fontForCascadeFont(CTFontRef cascadeFont)
{
  rive::rcp<rive::Font> shared;
  {
    std::lock_guard<std::mutex> lock(m_cascadeFontsMutex);
    for (const auto& existing : m_cascadeFonts)
    {
      if (CFEqual(existing.first, cascadeFont))
      {
        shared = existing.second;
        break;
      }
    }
    if (shared == nullptr)
    {
      // Core Text draws these glyphs, at the cascade font's own instance.
      shared = rive::makeFontFromSystemInstance(
          (void*)cascadeFont, SystemShaping::harfBuzzThenCoreText);
      if (shared == nullptr)
      {
        return nullptr;
      }
      m_cascadeFonts.emplace_back((CTFontRef)CFRetain(cascadeFont), shared);
    }
  }
  return static_cast<HBFont*>(shared.get())->forThisThread();
}

// Whether HarfBuzz shaped nothing into [runs], or left a glyph missing.
static bool has_missing_glyphs(
    const rive::SimpleArrayBuilder<rive::GlyphRun>& runs)
{
  if (runs.empty())
  {
    return true;
  }
  for (const rive::GlyphRun& run : runs)
  {
    if (std::find(run.glyphs.begin(), run.glyphs.end(), 0) != run.glyphs.end())
    {
      return true;
    }
  }
  return false;
}

// Returns the text indices where the clusters of HarfBuzz's [runs] start,
// sorted for find_cluster_start.
static std::vector<uint32_t> cluster_starts(
    const rive::SimpleArrayBuilder<rive::GlyphRun>& runs)
{
  std::vector<uint32_t> starts;
  for (const rive::GlyphRun& run : runs)
  {
    starts.insert(starts.end(), run.textIndices.begin(), run.textIndices.end());
  }
  std::sort(starts.begin(), starts.end());
  return starts;
}

// Returns the start of the cluster in [starts] that holds [textIndex], or
// [textIndex] itself when no cluster starts at or before it.
static uint32_t find_cluster_start(
    const std::vector<uint32_t>& starts, uint32_t textIndex)
{
  auto after = std::upper_bound(starts.begin(), starts.end(), textIndex);
  return after == starts.begin() ? textIndex : *(after - 1);
}

// Has Core Text shape [utf16] with [ctFont] and its cascade, at [textRun]'s
// language and bidi level, and returns the line. The line reads [utf16]'s
// storage, so it must not outlive it.
static AutoCF<CTLineRef> make_ct_line(
    CTFontRef ctFont, const AutoUTF16& utf16, const rive::TextRun& textRun)
{
  CFIndex utf16Length = rive::math::lossless_numeric_cast<CFIndex>(
      utf16.array.size());

  AutoCF<CFStringRef> string = CFStringCreateWithCharactersNoCopy(
      nullptr, utf16.array.data(), utf16Length, kCFAllocatorNull);

  AutoCF<CFMutableDictionaryRef> attr = CFDictionaryCreateMutable(
      kCFAllocatorDefault,
      0,
      &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  CFDictionaryAddValue(attr.get(), kCTFontAttributeName, ctFont);
  // Shape for the run's language, as harfbuzz does (see shape_run).
  std::string language = rive::TextLanguages::shapingLanguage(textRun.language);
  if (!language.empty())
  {
    AutoCF<CFStringRef> languageString = CFStringCreateWithCString(
        kCFAllocatorDefault, language.c_str(), kCFStringEncodingUTF8);
    if (languageString.get() != nullptr)
    {
      CFDictionaryAddValue(
          attr.get(), kCTLanguageAttributeName, languageString.get());
    }
  }

  AutoCF<CFMutableAttributedStringRef>
      attrString = CFAttributedStringCreateMutable(
          kCFAllocatorDefault, utf16Length);
  CFAttributedStringReplaceString(
      attrString.get(), CFRangeMake(0, 0), string.get());
  CFAttributedStringSetAttributes(
      attrString.get(), CFRangeMake(0, utf16Length), attr.get(), false);

  // level is one byte, and the language follows it: widen it before
  // CFNumberCreate reads an int.
  int level = textRun.level;
  AutoCF<CFNumberRef> level_number = CFNumberCreate(
      kCFAllocatorDefault, kCFNumberIntType, &level);
  AutoCF<CFDictionaryRef> options = CFDictionaryCreate(
      kCFAllocatorDefault,
      (const void**)&kCTTypesetterOptionForcedEmbeddingLevel,
      (const void**)&level_number,
      1,
      &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);

  AutoCF<CTTypesetterRef>
      typesetter = CTTypesetterCreateWithAttributedStringAndOptions(
          attrString.get(), options.get());

  return AutoCF<CTLineRef>(CTTypesetterCreateLine(typesetter.get(), {0, 0}));
}

rive::GlyphRun CoreTextHBFont::glyphRunForCTRun(
    CTRunRef run,
    double runOrigin,
    double runWidth,
    unsigned textStart,
    const rive::TextRun& textRun,
    const AutoUTF16& utf16,
    const std::vector<uint32_t>& clusterStarts)
{
  CFIndex count = CTRunGetGlyphCount(run);
  bool isEvenLevel = textRun.level % 2 == 0;
  rive::GlyphRun gr(count);
  const float scale = textRun.size / (float)CTFontGetSize(m_ctFont);
  CTFontRef runFont = (CTFontRef)CFDictionaryGetValue(
      CTRunGetAttributes(run), kCTFontAttributeName);
  bool missingRunFont = runFont == nullptr;
  if (missingRunFont)
  {
    runFont = m_ctFont;
  }
  // The system cascade may use several fonts. Glyph IDs belong to the
  // font that shaped this run, including color glyphs and its outlines.
  gr.font = CFEqual(runFont, m_ctFont) ? textRun.font
                                       : fontForCascadeFont(runFont);
  if (gr.font == nullptr)
  {
    missingRunFont = true;
    gr.font = textRun.font;
  }
  gr.size = (float)CTFontGetSize(runFont) * scale;
  gr.lineHeight = textRun.lineHeight;
  gr.letterSpacing = textRun.letterSpacing;
  gr.styleId = textRun.styleId;
  gr.level = textRun.level;
  gr.language = textRun.language;

  CTRunGetGlyphs(run, {0, count}, gr.glyphs.data());
  if (missingRunFont)
  {
    // Keep the layout, but avoid interpreting another font's glyph IDs.
    std::fill(gr.glyphs.begin(), gr.glyphs.end(), 0);
  }
  if (!isEvenLevel)
  {
    std::reverse(gr.glyphs.begin(), gr.glyphs.end());
  }

  AutoSTArray<1024, CFIndex> indices(count);
  AutoSTArray<1024, CGSize> advances(count);
  AutoSTArray<1024, CGPoint> positions(count);

  CTRunGetAdvances(run, {0, count}, advances.data());
  CTRunGetPositions(run, {0, count}, positions.data());
  CTRunGetStringIndices(run, {0, count}, indices.data());

  CFIndex reverseIndex = count - 1;
  double penX = runOrigin;
  for (CFIndex i = 0; i < count; ++i)
  {
    CFIndex glyphIndex = isEvenLevel ? i : reverseIndex;
    float advance = (float)(advances[i].width * scale) + textRun.letterSpacing;
    gr.xpos[glyphIndex] = gr.advances[glyphIndex] = advance;
    assert(indices[i] >= 0 && (size_t)indices[i] < utf16.scalarIndices.size());
    // Core Text reports each glyph's own character, but core keeps glyphs
    // that share a text index together when it breaks words and lines (see
    // line_breaker.cpp). HarfBuzz's clusters depend on the text, not on which
    // glyphs this font has, so each Core Text glyph takes the start of the
    // HarfBuzz cluster holding its character.
    gr.textIndices[glyphIndex] = find_cluster_start(
        clusterStarts, textStart + utf16.scalarIndices[indices[i]]);
    // Positions include mark placement. Subtract the unspaced pen so
    // letter spacing remains exclusively in the advances above.
    gr.offsets[glyphIndex] = rive::Vec2D(
        (float)((positions[i].x - penX) * scale),
        (float)-positions[i].y * scale);
    penX += advances[i].width;
    reverseIndex--;
  }
  // A leading mark can have a negative advance, so the advances alone
  // need not add up to Core Text's run width. Preserve that width at the
  // last visual glyph so the next font run starts in the right place,
  // without changing mark placement within this run.
  CFIndex lastVisualGlyph = isEvenLevel ? count - 1 : 0;
  float remainingAdvance = (float)((runWidth - (penX - runOrigin)) * scale);
  gr.advances[lastVisualGlyph] += remainingAdvance;
  gr.xpos[lastVisualGlyph] = gr.advances[lastVisualGlyph];
  gr.xpos[count] = 0;
  return gr;
}

void CoreTextHBFont::shapeFallbackRun(
    rive::SimpleArrayBuilder<rive::GlyphRun>& gruns,
    const rive::Unichar text[],
    const unsigned textStart,
    const rive::TextRun& textRun,
    const rive::TextRun& originalTextRun,
    const uint32_t fallbackIndex,
    const FallbackChain* chain)
{
  if (m_shaping == SystemShaping::harfBuzz)
  {
    HBFont::shapeFallbackRun(
        gruns, text, textStart, textRun, originalTextRun, fallbackIndex, chain);
    return;
  }

  // Shape in this font's language when it has one. The glyph runs keep the
  // run's language, which the text's layout reads.
  rive::TextRun shapingRun = textRun;
  if (m_shapingLanguage != rive::TextLanguages::none)
  {
    shapingRun.language = m_shapingLanguage;
  }

  // Shape with HarfBuzz alone first: at kMaxFallbacks the base shaper asks
  // for no more fonts and keeps a missing glyph as 0 (see
  // fall_back_clusters). Its clusters are needed below, and unless Core Text
  // shapes alone, its glyphs are the result when none is missing. Neither
  // path asks for fallback again, which ends the search.
  rive::SimpleArrayBuilder<rive::GlyphRun> harfBuzzRuns;
  HBFont::shapeFallbackRun(
      harfBuzzRuns,
      text,
      textStart,
      shapingRun,
      originalTextRun,
      rive::Font::kMaxFallbacks,
      chain);
  if (m_shaping == SystemShaping::harfBuzzThenCoreText &&
      !has_missing_glyphs(harfBuzzRuns))
  {
    for (rive::GlyphRun& run : harfBuzzRuns)
    {
      run.language = textRun.language;
      gruns.add(std::move(run));
    }
    return;
  }

  AutoUTF16 utf16(&text[textStart], textRun.unicharCount);
  assert(utf16.array.size() >= textRun.unicharCount);
  AutoCF<CTLineRef> line = make_ct_line(m_ctFont, utf16, shapingRun);
  const std::vector<uint32_t> clusterStarts = cluster_starts(harfBuzzRuns);

  CFArrayRef run_array = CTLineGetGlyphRuns(line.get());
  CFIndex runCount = CFArrayGetCount(run_array);
  bool isEvenLevel = textRun.level % 2 == 0;
  // Core Text supplies runs in visual order. Rive stores logical order and
  // applies bidi ordering when laying out the line.
  double runOrigin = isEvenLevel ? 0
                                 : CTLineGetTypographicBounds(
                                       line.get(), nullptr, nullptr, nullptr);
  for (CFIndex runIndex = 0; runIndex < runCount; runIndex++)
  {
    CFIndex visualRunIndex = isEvenLevel ? runIndex : runCount - 1 - runIndex;
    CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(run_array, visualRunIndex);
    double runWidth = CTRunGetTypographicBounds(
        run, {0, 0}, nullptr, nullptr, nullptr);
    if (!isEvenLevel)
    {
      runOrigin -= runWidth;
    }
    if (CTRunGetGlyphCount(run) > 0)
    {
      gruns.add(glyphRunForCTRun(
          run, runOrigin, runWidth, textStart, textRun, utf16, clusterStarts));
    }
    if (isEvenLevel)
    {
      runOrigin += runWidth;
    }
  }
}

rive::RawPath CoreTextHBFont::drawGlyphPath(rive::GlyphID glyph) const
{
  // Unless HarfBuzz shapes alone, Core Text draws the glyphs.
  if (m_shaping != SystemShaping::harfBuzz)
  {
    rive::RawPath ctPath;
    if (ct_extract_glyph_path(m_ctFont, glyph, &ctPath))
    {
      return ctPath;
    }
  }

  rive::RawPath rpath = HBFont::drawGlyphPath(glyph);

  // We didn't use the system shaper, but harfbuzz failed to extract the
  // glyphs. Try getting them from the system.
  if (rpath.empty() && m_shaping == SystemShaping::harfBuzz)
  {
    rive::RawPath ctPath;
    if (ct_extract_glyph_path(m_ctFont, glyph, &ctPath))
    {
      return ctPath;
    }
  }
  return rpath;
}
#endif
