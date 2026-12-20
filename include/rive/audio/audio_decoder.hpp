#ifdef WITH_RIVE_AUDIO
#ifndef _RIVE_AUDIO_DECODER_HPP_
#define _RIVE_AUDIO_DECODER_HPP_

#include "miniaudio.h"
#include "rive/span.hpp"

namespace rive
{
// Opens a decoder over bytes in any format this build carries.
ma_result audioDecoderInit(
    Span<const uint8_t> bytes,
    ma_decoder_config config,
    ma_decoder* decoder);
} // namespace rive

#endif
#endif
