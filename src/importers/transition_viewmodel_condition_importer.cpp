#include "rive/importers/transition_viewmodel_condition_importer.hpp"
#include "rive/animation/transition_viewmodel_condition.hpp"
#include "rive/animation/transition_comparator.hpp"
#include "rive/data_bind/data_bind.hpp"

using namespace rive;

TransitionViewModelConditionImporter::TransitionViewModelConditionImporter(
    TransitionViewModelCondition* transitionViewModelCondition)
    : m_TransitionViewModelCondition(transitionViewModelCondition)
{}

bool TransitionViewModelConditionImporter::setComparator(
    TransitionComparator* comparator)
{
  // A condition keeps two sides, a third would replace one and leak it.
  if (m_TransitionViewModelCondition->rightComparator() != nullptr)
  {
    return false;
  }
  m_TransitionViewModelCondition->comparator(comparator);
  return true;
}

StatusCode TransitionViewModelConditionImporter::resolve()
{
  m_TransitionViewModelCondition->initialize();
  return StatusCode::Ok;
}