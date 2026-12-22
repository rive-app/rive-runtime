#include <sstream>
#include <iomanip>
#include <array>
#include <unordered_set>
#include <vector>

#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"
#include "rive/data_bind/data_values/data_value_viewmodel.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/viewmodel_property_viewmodel.hpp"
#include "rive/refcnt.hpp"
#include "rive/backboard.hpp"
#include "rive/file.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/backboard_importer.hpp"
#include "rive/importers/artboard_importer.hpp"
#include "rive/importers/viewmodel_instance_importer.hpp"

using namespace rive;

void ViewModelInstanceViewModel::propertyValueChanged()
{
  addDirt(ComponentDirt::Bindings);
#ifdef WITH_RIVE_TOOLS
  if (m_changedCallback != nullptr)
  {
    m_changedCallback(this);
  }
#endif
  onValueChanged();
}

void ViewModelInstanceViewModel::setRoot(rcp<ViewModelInstance> value)
{
  Super::setRoot(value);
  if (m_referenceViewModelInstance)
  {
    m_referenceViewModelInstance->setRoot(value);
  }
}

// Whether following instance references from one instance leads to another.
static bool reaches(ViewModelInstance* from, const ViewModelInstance* to)
{
  std::unordered_set<ViewModelInstance*> seen;
  std::vector<ViewModelInstance*> pending{from};
  while (!pending.empty())
  {
    auto instance = pending.back();
    pending.pop_back();
    if (instance == to)
    {
      return true;
    }
    if (!seen.insert(instance).second)
    {
      continue;
    }
    for (auto& value : instance->propertyValues())
    {
      if (!value->is<ViewModelInstanceViewModel>())
      {
        continue;
      }
      auto next = value->as<ViewModelInstanceViewModel>()
                      ->referenceViewModelInstance();
      if (next != nullptr)
      {
        pending.push_back(next.get());
      }
    }
  }
  return false;
}

StatusCode ViewModelInstanceViewModel::import(ImportStack& importStack)
{
  auto artboardImporter = importStack.latest<ArtboardImporter>(
      ArtboardBase::typeKey);
  auto backboardImporter = importStack.latest<BackboardImporter>(
      Backboard::typeKey);
  // Before Super, which hands this to its instance.
  if (artboardImporter != nullptr && backboardImporter == nullptr)
  {
    return StatusCode::MissingObject;
  }
  auto status = Super::import(importStack);
  if (status != StatusCode::Ok)
  {
    // Super fails without a ViewModelInstanceImporter, which the lookup
    // below dereferences.
    return status;
  }
  if (artboardImporter != nullptr)
  {
    auto file = backboardImporter->file();
    // Look for the referenced view model instance of this property
    // In order to find it we need to go through some steps:
    // - find the view model instance this property belongs to (O(1))
    // - find the view model from which its an instance of (O(1))
    // - find the view model property from which this is an instance of
    // (O(1))
    // - find the view model the property is referencing to (O(1))
    // - find the specific instance this instance value is pointing to
    // (O(1))
    if (file)
    {
      auto viewModelInstanceImporter = importStack
                                           .latest<ViewModelInstanceImporter>(
                                               ViewModelInstance::typeKey);
      auto viewModelInstance = viewModelInstanceImporter->viewModelInstance();
      if (viewModelInstance)
      {
        auto viewModel = file->viewModel(viewModelInstance->viewModelId());
        if (viewModel)
        {
          auto viewModelProperty = viewModel->property(viewModelPropertyId());
          if (viewModelProperty != nullptr &&
              viewModelProperty->is<ViewModelPropertyViewModel>())
          {
            auto viewModelPropertyViewModel = viewModelProperty->as<
                ViewModelPropertyViewModel>();
            auto referencedViewModel = file->viewModel(
                viewModelPropertyViewModel->viewModelReferenceId());
            if (referencedViewModel)
            {
              auto instance = referencedViewModel->instance(propertyValue());
              // A reference back to its own instance would never be freed,
              // and cloning it would never end.
              if (instance && !reaches(instance, viewModelInstance))
              {
                referenceViewModelInstance(ref_rcp(instance));
              }
            }
          }
        }
      }
    }
  }

  return status;
}

void ViewModelInstanceViewModel::updateViewModel(ViewModelInstance* value)
{
  // replaceViewModelByProperty notifies this property's value-dependents.
  if (m_viewModelInstance != nullptr)
  {
    m_viewModelInstance->replaceViewModelByProperty(this, ref_rcp(value));
  }
}

void ViewModelInstanceViewModel::applyValue(DataValueViewModel* dataValue)
{
  updateViewModel(dataValue->value());
}

Core* ViewModelInstanceViewModel::clone() const
{
  ViewModelInstanceViewModel* cloned = ViewModelInstanceViewModelBase::clone()
                                           ->as<ViewModelInstanceViewModel>();
  if (m_referenceViewModelInstance)
  {
    auto clonedInstance = m_referenceViewModelInstance->clone();
    cloned->referenceViewModelInstance(
        rcp<ViewModelInstance>(clonedInstance->as<ViewModelInstance>()));
    cloned->viewModelInstance(m_viewModelInstance);
  }
  return cloned;
}
#ifdef WITH_RIVE_EDITOR
void ViewModelInstanceViewModel::editorPrepareForDestruction()
{
  if (m_referenceViewModelInstance && m_parentViewModelInstance)
    m_referenceViewModelInstance->removeParent(m_parentViewModelInstance);
  m_parentViewModelInstance = nullptr;
  m_referenceViewModelInstance = nullptr;
  ViewModelInstanceValue::editorPrepareForDestruction();
}

#endif
