#ifndef _RIVE_BINDABLE_PROPERTY_IMPORTER_HPP_
#define _RIVE_BINDABLE_PROPERTY_IMPORTER_HPP_

#include "rive/importers/import_stack.hpp"

namespace rive
{
class Core;
class BindableProperty;
class StateMachine;
class BindablePropertyImporter : public ImportStackObject
{
private:
  BindableProperty* m_bindableProperty;
  StateMachine* m_stateMachine;

public:
  BindablePropertyImporter(
      BindableProperty* bindableProperty,
      StateMachine* stateMachine);
  ~BindablePropertyImporter() override;
  StatusCode resolve() override;
  BindableProperty* bindableProperty()
  {
    auto bindableProperty = m_bindableProperty;
    m_bindableProperty = nullptr;
    return bindableProperty;
  }
};
} // namespace rive
#endif