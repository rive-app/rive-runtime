#ifndef _RIVE_SCROLL_BAR_CONSTRAINT_BASE_HPP_
#define _RIVE_SCROLL_BAR_CONSTRAINT_BASE_HPP_
#include "rive/constraints/draggable_constraint.hpp"
#include "rive/core/field_types/core_bool_type.hpp"
#include "rive/core/field_types/core_double_type.hpp"
#include "rive/core/field_types/core_id_type.hpp"
#include "rive/core/id.hpp"
namespace rive
{
class ScrollBarConstraintBase : public DraggableConstraint
{
protected:
  typedef DraggableConstraint Super;

public:
  static const uint16_t typeKey = 522;

  uint16_t coreType() const override { return typeKey; }

  static const uint16_t scrollConstraintIdPropertyKey = 725;
  static const uint16_t autoSizePropertyKey = 734;
  static const uint16_t minThumbSizePropertyKey = 1212;

protected:
  Id m_ScrollConstraintId = kEmptyId;
  bool m_AutoSize = true;
  float m_MinThumbSize = 0.0f;

public:
  inline Id scrollConstraintId() const { return m_ScrollConstraintId; }
  void scrollConstraintId(Id value)
  {
    if (m_ScrollConstraintId == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(
        scrollConstraintIdPropertyKey,
        &m_ScrollConstraintId,
        &value);
    m_ScrollConstraintId = value;
    notifyPropertyChanged(scrollConstraintIdPropertyKey);
  }

  inline bool autoSize() const { return m_AutoSize; }
  void autoSize(bool value)
  {
    if (m_AutoSize == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(autoSizePropertyKey, &m_AutoSize, &value);
    m_AutoSize = value;
    notifyPropertyChanged(autoSizePropertyKey);
  }

  inline float minThumbSize() const { return m_MinThumbSize; }
  void minThumbSize(float value)
  {
    if (m_MinThumbSize == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(minThumbSizePropertyKey, &m_MinThumbSize, &value);
    m_MinThumbSize = value;
    RIVE_EDITOR_CHANGED(minThumbSizeChanged());
    notifyPropertyChanged(minThumbSizePropertyKey);
  }

  Core* clone() const override;
  void copy(const ScrollBarConstraintBase& object)
  {
    m_ScrollConstraintId = object.m_ScrollConstraintId;
    m_AutoSize = object.m_AutoSize;
    m_MinThumbSize = object.m_MinThumbSize;
    DraggableConstraint::copy(object);
  }

  bool deserialize(uint16_t propertyKey, BinaryReader& reader) override
  {
    switch (propertyKey)
    {
      case scrollConstraintIdPropertyKey:
        m_ScrollConstraintId = CoreIdType::runtimeDeserialize(reader);
        return true;
      case autoSizePropertyKey:
        m_AutoSize = CoreBoolType::deserialize(reader);
        return true;
      case minThumbSizePropertyKey:
        m_MinThumbSize = CoreDoubleType::deserialize(reader);
        return true;
    }
    return DraggableConstraint::deserialize(propertyKey, reader);
  }

protected:
  virtual void minThumbSizeChanged() {}
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/constraints/scrolling/scroll_bar_constraint_ext.inl"
#endif
};
} // namespace rive

#endif