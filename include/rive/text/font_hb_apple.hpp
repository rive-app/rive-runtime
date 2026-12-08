#ifndef _RIVE_FONT_HB_APPLE_HPP_
#define _RIVE_FONT_HB_APPLE_HPP_

// Fonts made from native Apple fonts. Only Apple builds that shape with Core
// Text have these; see font_hb_apple.mm.
#if defined(__APPLE__) && !defined(RIVE_NO_CORETEXT)

#include "rive/text_engine.hpp"

#include <cstdint>
#include <string>

namespace rive
{
// What shapes the fallback text of a font made from a native font.
enum class SystemShaping : uint8_t
{
  // HarfBuzz alone. The font asks for fallback again for a glyph it lacks.
  harfBuzz,
  // HarfBuzz, then Core Text for text HarfBuzz leaves a glyph missing in.
  // Core Text uses the native font's cascade, so the font never asks for
  // fallback again.
  harfBuzzThenCoreText,
  // Core Text alone, as the system shaper of HBFont::FromSystem.
  coreText,
};

// A font for a native Apple font (a CTFontRef), measured and drawn at that
// font's own variation axis values. A shaper that never asks for fallback
// again shapes in [shapingLanguage] when it isn't empty. Glyph runs keep the
// run's language.
rcp<Font> makeFontFromSystemInstance(
    void* systemFont,
    SystemShaping shaping,
    const std::string& shapingLanguage = std::string());
} // namespace rive

#endif
#endif
