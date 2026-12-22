#ifndef _RIVE_KEY_FRAME_CALLBACK_HPP_
#define _RIVE_KEY_FRAME_CALLBACK_HPP_
#include "rive/generated/animation/keyframe_callback_base.hpp"

namespace rive
{
class KeyFrameCallback : public KeyFrameCallbackBase
{
public:
  StatusCode import(ImportStack& importStack) override;
};
} // namespace rive

#endif