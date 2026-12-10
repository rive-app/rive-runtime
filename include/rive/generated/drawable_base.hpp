#ifndef _RIVE_DRAWABLE_BASE_HPP_
#define _RIVE_DRAWABLE_BASE_HPP_
#include "rive/core/field_types/core_int_type.hpp"
#include "rive/core/field_types/core_uint_type.hpp"
#include "rive/node.hpp"
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/editor_field_types.hpp"
#endif
namespace rive
{
class DrawableBase : public Node
{
protected:
  typedef Node Super;

public:
  static const uint16_t typeKey = 13;

  uint16_t coreType() const override { return typeKey; }

  static const uint16_t blendModeValuePropertyKey = 23;
  static const uint16_t additiveAmountPropertyKey = 450;
  static const uint16_t drawableFlagsPropertyKey = 129;
  static const uint16_t drawingPassPropertyKey = 1132;

protected:
  uint8_t m_BlendModeValue = 3;
  uint8_t m_AdditiveAmount = 255;
  uint16_t m_DrawableFlags = 0;
  int16_t m_DrawingPass = -32768;

public:
  inline uint8_t blendModeValue() const { return m_BlendModeValue; }
  void blendModeValue(uint8_t value)
  {
    if (m_BlendModeValue == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(blendModeValuePropertyKey, &m_BlendModeValue, &value);
    m_BlendModeValue = value;
    notifyPropertyChanged(blendModeValuePropertyKey);
  }

  inline uint8_t additiveAmount() const { return m_AdditiveAmount; }
  void additiveAmount(uint8_t value)
  {
    if (m_AdditiveAmount == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(additiveAmountPropertyKey, &m_AdditiveAmount, &value);
    m_AdditiveAmount = value;
    RIVE_EDITOR_CHANGED(additiveAmountChanged());
    notifyPropertyChanged(additiveAmountPropertyKey);
  }

  inline uint16_t drawableFlags() const { return m_DrawableFlags; }
  void drawableFlags(uint16_t value)
  {
    if (m_DrawableFlags == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(drawableFlagsPropertyKey, &m_DrawableFlags, &value);
    m_DrawableFlags = value;
    notifyPropertyChanged(drawableFlagsPropertyKey);
  }

  inline int16_t drawingPass() const { return m_DrawingPass; }
  void drawingPass(int16_t value)
  {
    if (m_DrawingPass == value)
    {
      return;
    }
    RIVE_EDITOR_CHANGING(drawingPassPropertyKey, &m_DrawingPass, &value);
    m_DrawingPass = value;
    RIVE_EDITOR_CHANGED(drawingPassChanged());
    notifyPropertyChanged(drawingPassPropertyKey);
  }

  void copy(const DrawableBase& object)
  {
    m_BlendModeValue = object.m_BlendModeValue;
    m_AdditiveAmount = object.m_AdditiveAmount;
    m_DrawableFlags = object.m_DrawableFlags;
    m_DrawingPass = object.m_DrawingPass;
    RIVE_EDITOR_COPY(object);
    Node::copy(object);
  }

  bool deserialize(uint16_t propertyKey, BinaryReader& reader) override
  {
    switch (propertyKey)
    {
      case blendModeValuePropertyKey:
        m_BlendModeValue = CoreUintType::deserialize(reader);
        return true;
      case additiveAmountPropertyKey:
        m_AdditiveAmount = CoreUintType::deserialize(reader);
        return true;
      case drawableFlagsPropertyKey:
        m_DrawableFlags = CoreUintType::deserialize(reader);
        return true;
      case drawingPassPropertyKey:
        m_DrawingPass = CoreIntType::deserialize(reader);
        return true;
    }
    RIVE_EDITOR_DESERIALIZE(propertyKey, reader);
    return Node::deserialize(propertyKey, reader);
  }

protected:
  virtual void additiveAmountChanged() {}
  virtual void drawingPassChanged() {}
#ifdef WITH_RIVE_EDITOR
#include "editor_native/generated/drawable_ext.inl"
#endif
};
} // namespace rive

#endif