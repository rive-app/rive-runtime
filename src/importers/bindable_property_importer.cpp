#include "rive/animation/state_machine.hpp"
#include "rive/importers/bindable_property_importer.hpp"
#include "rive/data_bind/bindable_property.hpp"

using namespace rive;

BindablePropertyImporter::BindablePropertyImporter(
    BindableProperty* bindableProperty,
    StateMachine* stateMachine)
    : m_bindableProperty(bindableProperty)
    , m_stateMachine(stateMachine)
{}

BindablePropertyImporter::~BindablePropertyImporter()
{
  delete m_bindableProperty;
}

StatusCode BindablePropertyImporter::resolve()
{
  // Nothing took it, but the machine's binds may target it.
  if (m_stateMachine != nullptr && m_bindableProperty != nullptr)
  {
    m_stateMachine->m_untakenBindableProperties.emplace_back(
        bindableProperty());
  }
  return StatusCode::Ok;
}
