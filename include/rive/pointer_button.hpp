#ifndef _RIVE_POINTER_BUTTON_HPP_
#define _RIVE_POINTER_BUTTON_HPP_
#include <cstdint>
namespace rive
{
enum class PointerButton : int
{
  primary = 0,
  secondary = 1,
  middle = 2,
};

inline uint8_t pointerButtonBit(PointerButton button)
{
  return static_cast<uint8_t>(1 << static_cast<int>(button));
}
} // namespace rive
#endif
