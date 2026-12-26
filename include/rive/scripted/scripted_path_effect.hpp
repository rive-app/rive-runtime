#ifndef _RIVE_SCRIPTED_PATH_EFFECT_HPP_
#define _RIVE_SCRIPTED_PATH_EFFECT_HPP_
#include "rive/generated/scripted/scripted_path_effect_base.hpp"
#include "rive/scripted/scripted_object.hpp"
#include "rive/advancing_component.hpp"
#include "rive/shapes/paint/shape_paint.hpp"
#include "rive/shapes/paint/stroke_effect.hpp"
#include <stdio.h>
namespace rive
{

class ScriptedEffectPath : public EffectPath
{
public:
  void invalidateEffect() override;
  ShapePaintPath* path() override { return &m_path; }

private:
  ShapePaintPath m_path;
};
class ScriptedPathEffect : public ScriptedPathEffectBase,
                           public ScriptedObject,
                           public AdvancingComponent,
                           public StrokeEffect
{
public:
#ifdef WITH_RIVE_SCRIPTING
  void didHydrateScriptInputs() override;
#endif
  void addProperty(CustomProperty* prop) override;
  StatusCode onAddedClean(CoreContext* context) override;
#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
#endif
  StatusCode onAddedDirty(CoreContext* context) override;
  uint32_t assetId() override { return scriptAssetId(); }
  bool advanceComponent(
      float elapsedSeconds,
      AdvanceFlags flags = AdvanceFlags::Animate |
                           AdvanceFlags::NewFrame) override;
  // Quiet once its script's advance returned false: whatever runs it again
  // (an update, an input) dirties it, which wakes the row.
  QuietState quietState() override
  {
    return m_isAdvanceActive ? QuietState::busy : QuietState::quiet;
  }
  bool addScriptedDirt(ComponentDirt value, bool recurse = false) override;
  void buildDependencies() override;
  void update(ComponentDirt value) override;
  rcp<DataContext> dataContext() override
  {
    if (artboard() != nullptr)
    {
      return artboard()->dataContext();
    }
    return nullptr;
  }
  ScriptProtocol scriptProtocol() override
  {
    return ScriptProtocol::pathEffect;
  }
  void updateEffect(
      PathProvider* pathProvider,
      const ShapePaintPath* source,
      const ShapePaint* shapePaint) override;
  StatusCode import(ImportStack& importStack) override;
  Core* clone() const override;
  void markNeedsUpdate() override;
  // Neither an idle advance nor the cached path sees what a continuation
  // stored. Updating again invalidates the effect and re-arms advance (see
  // update), and its dirt wakes a resting artboard.
  void asyncWorkDelivered() override { markNeedsUpdate(); }
  Component* component() override { return this; }
  EffectsContainer* parentPaint() override;

protected:
  virtual EffectPath* createEffectPath() override;

private:
  bool m_isAdvanceActive = true;
};
} // namespace rive

#endif