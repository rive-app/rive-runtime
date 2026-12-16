#include "rive/generated/shapes/paint/color_channels_base.hpp"
#include "rive/core.hpp"
#include "rive/shapes/paint/gradient_stop.hpp"
#include "rive/shapes/paint/solid_color.hpp"
using namespace rive;
ColorChannelsBase* ColorChannelsBase::from(Core* object)
{
  switch (object->coreType())
  {
    case GradientStopBase::typeKey:
      return object->as<GradientStopBase>();
    case SolidColorBase::typeKey:
      return object->as<SolidColorBase>();
  }
  return nullptr;
}
