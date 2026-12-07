#ifndef _RIVE_SCRIPT_INPUT_VECTOR_BASE_HPP_
#define _RIVE_SCRIPT_INPUT_VECTOR_BASE_HPP_
#include "rive/core/field_types/core_double_type.hpp"
#include "rive/custom_property.hpp"
namespace rive
{
class ScriptInputVectorBase : public CustomProperty
{
protected:
  typedef CustomProperty Super;

public:
  static const uint16_t typeKey = 205;

  uint16_t coreType() const override { return typeKey; }

  static const uint16_t xPropertyKey = 1144;
  static const uint16_t yPropertyKey = 1145;
  static const uint16_t zPropertyKey = 1146;

protected:
  float m_X = 0.0f;
  float m_Y = 0.0f;
  float m_Z = 0.0f;

public:
  inline float x() const { return m_X; }
  void x(float value)
  {
    if (m_X == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(xPropertyKey, &m_X, &value);
    m_X = value;
    RIVE_EDITOR_CHANGED(xChanged());
    notifyPropertyChanged(xPropertyKey);
  }

  inline float y() const { return m_Y; }
  void y(float value)
  {
    if (m_Y == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(yPropertyKey, &m_Y, &value);
    m_Y = value;
    RIVE_EDITOR_CHANGED(yChanged());
    notifyPropertyChanged(yPropertyKey);
  }

  inline float z() const { return m_Z; }
  void z(float value)
  {
    if (m_Z == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(zPropertyKey, &m_Z, &value);
    m_Z = value;
    RIVE_EDITOR_CHANGED(zChanged());
    notifyPropertyChanged(zPropertyKey);
  }

  Core* clone() const override;
  void copy(const ScriptInputVectorBase& object)
  {
    m_X = object.m_X;
    m_Y = object.m_Y;
    m_Z = object.m_Z;
    CustomProperty::copy(object);
  }

  bool deserialize(uint16_t propertyKey, BinaryReader& reader) override
  {
    switch (propertyKey)
    {
      case xPropertyKey:
        m_X = CoreDoubleType::deserialize(reader);
        return true;
      case yPropertyKey:
        m_Y = CoreDoubleType::deserialize(reader);
        return true;
      case zPropertyKey:
        m_Z = CoreDoubleType::deserialize(reader);
        return true;
    }
    return CustomProperty::deserialize(propertyKey, reader);
  }

protected:
  virtual void xChanged() {}
  virtual void yChanged() {}
  virtual void zChanged() {}
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/script_input_vector_ext.inl"
#endif
};
} // namespace rive

#endif