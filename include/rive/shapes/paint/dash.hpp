#ifndef _RIVE_DASH_HPP_
#define _RIVE_DASH_HPP_
#include "rive/generated/shapes/paint/dash_base.hpp"
#include <stdio.h>
namespace rive
{
class Dash : public DashBase
{
public:
  Dash();
  Dash(float value, bool percentage);

  float normalizedLength(float length, bool wraps) const;

  StatusCode onAddedClean(CoreContext* context) override;
#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
#endif

  void lengthChanged() override;
  void lengthIsPercentageChanged() override;
};
} // namespace rive

#endif