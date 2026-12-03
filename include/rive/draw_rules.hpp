#ifndef _RIVE_DRAW_RULES_HPP_
#define _RIVE_DRAW_RULES_HPP_
#include "rive/generated/draw_rules_base.hpp"
#ifdef WITH_RIVE_EDITOR
#include "rive/editor/object_arena.hpp"
#endif
#include <stdio.h>
#include <string>
namespace rive
{
class DrawTarget;
class DrawRules : public DrawRulesBase
{
private:
  DrawTarget* m_ActiveTarget = nullptr;
#ifdef WITH_RIVE_EDITOR
  // Slice 6 Phase E dual-storage. See targeted_constraint.hpp.
  CoreHandle m_ActiveTargetHandle;
#endif

public:
#ifdef WITH_RIVE_EDITOR
  // Body in editor_native/native/src/editor/draw_rules_editor.cpp.
  DrawTarget* activeTarget() const;
  void setActiveTargetForEditor(DrawTarget* t);
#else
  inline DrawTarget* activeTarget() const { return m_ActiveTarget; }
#endif

  StatusCode onAddedDirty(CoreContext* context) override;
  StatusCode onAddedClean(CoreContext* context) override;

  // Data binding selects the active rule by position or by name, as it does a
  // Solo's active child. Index 0 is Normal (no rule) and 1..n are the rules in
  // order. It takes the bound float unrounded and rounds to the nearest
  // position, so a value just below 0 still means Normal. NaN and values that
  // round below 0 or past the last rule change nothing, the same on every
  // platform (a float-to-size_t cast is not). A name that matches no rule
  // selects Normal, so an enum can include a value for it.
  void updateByIndex(float index);
  void updateByName(const std::string& name);
  // The active rule's position as updateByIndex counts it: 0 for Normal.
  int getActiveIndex() const;
  // The active rule's name, or empty for Normal.
  const std::string& getActiveName() const;
  // Whether some rule is named `name`, so selecting it picks a rule rather
  // than Normal. An empty name never matches: unnamed rules store one.
  bool namesRule(const std::string& name) const;

protected:
  void drawTargetIdChanged() override;

private:
  DrawTarget* ruleNamed(const std::string& name) const;
};
} // namespace rive

#endif
