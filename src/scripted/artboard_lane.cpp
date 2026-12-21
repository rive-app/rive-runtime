#include "rive/scripted/artboard_lane.hpp"
// Only AnimaScript opens one.
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/viewmodel/data_enum_custom.hpp"
#include "rive/viewmodel/data_enum_value.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_boolean.hpp"
#include "rive/viewmodel/viewmodel_instance_color.hpp"
#include "rive/viewmodel/viewmodel_instance_enum.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include "rive/viewmodel/viewmodel_instance_trigger.hpp"
#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"
#include "rive/viewmodel/viewmodel_property_boolean.hpp"
#include "rive/viewmodel/viewmodel_property_color.hpp"
#include "rive/viewmodel/viewmodel_property_enum_custom.hpp"
#include "rive/viewmodel/viewmodel_property_number.hpp"
#include "rive/viewmodel/viewmodel_property_string.hpp"
#include "rive/viewmodel/viewmodel_property_trigger.hpp"
#include "rive/viewmodel/viewmodel_property_viewmodel.hpp"
#include <algorithm>
#include <cmath>

using namespace rive;
using Kind = LaneSchema::Kind;

// Both sides stop at the same property and the same depth, so their slots
// match whatever the file holds. The count is of every property visited, a
// nested view model's too, or a few of those nested in each other would
// multiply into millions.
static constexpr size_t kMaxProperties = 4096;
static constexpr size_t kMaxNesting = 8;

static thread_local std::shared_ptr<ScriptCallControl> t_control;

void ArtboardLane::ownThread(std::shared_ptr<ScriptCallControl> control)
{
  t_control = std::move(control);
}

const std::shared_ptr<ScriptCallControl>& ArtboardLane::threadCallControl()
{
  return t_control;
}

static bool kindOf(ViewModelProperty* property, Kind& kind)
{
  if (property->is<ViewModelPropertyNumber>())
  {
    kind = Kind::number;
  }
  else if (property->is<ViewModelPropertyBoolean>())
  {
    kind = Kind::boolean;
  }
  else if (property->is<ViewModelPropertyColor>())
  {
    kind = Kind::color;
  }
  else if (property->is<ViewModelPropertyTrigger>())
  {
    kind = Kind::trigger;
  }
  else if (property->is<ViewModelPropertyString>())
  {
    kind = Kind::string;
  }
  else if (property->is<ViewModelPropertyEnum>())
  {
    kind = Kind::enumeration;
  }
  else if (property->is<ViewModelPropertyViewModel>())
  {
    kind = Kind::viewModel;
  }
  else
  {
    return false;
  }
  return true;
}

LaneSchema LaneSchema::of(const File& file)
{
  LaneSchema schema;
  std::vector<DataEnum*> enums;
  for (size_t i = 0; i < file.viewModelCount(); i++)
  {
    rive::ViewModel* defined = file.viewModel(i);
    ViewModel viewModel;
    viewModel.name = defined->name();
    uint32_t id = 0;
    for (ViewModelProperty* source : defined->properties())
    {
      Property property;
      property.id = id++;
      if (!kindOf(source, property.kind))
      {
        continue;
      }
      property.name = source->name();
      if (property.kind == Kind::viewModel)
      {
        property.reference = source->as<ViewModelPropertyViewModel>()
                                 ->viewModelReferenceId();
      }
      else if (property.kind == Kind::enumeration)
      {
        DataEnum* dataEnum = source->as<ViewModelPropertyEnum>()->dataEnum();
        if (dataEnum == nullptr)
        {
          continue;
        }
        auto found = std::find(enums.begin(), enums.end(), dataEnum);
        property.reference = static_cast<uint32_t>(found - enums.begin());
        if (found == enums.end())
        {
          enums.push_back(dataEnum);
          std::vector<std::string> keys;
          for (DataEnumValue* value : dataEnum->values())
          {
            keys.push_back(value->key());
          }
          schema.enums.push_back(std::move(keys));
        }
      }
      viewModel.properties.push_back(std::move(property));
    }
    schema.viewModels.push_back(std::move(viewModel));
  }
  return schema;
}

static ViewModelProperty* defineProperty(
    const LaneSchema::Property& property,
    const std::vector<rcp<DataEnum>>& enums)
{
  switch (property.kind)
  {
    case Kind::number:
      return new ViewModelPropertyNumber();
    case Kind::boolean:
      return new ViewModelPropertyBoolean();
    case Kind::color:
      return new ViewModelPropertyColor();
    case Kind::trigger:
      return new ViewModelPropertyTrigger();
    case Kind::string:
      return new ViewModelPropertyString();
    case Kind::enumeration:
    {
      auto defined = new ViewModelPropertyEnumCustom();
      defined->dataEnum(enums[property.reference].get());
      return defined;
    }
    case Kind::viewModel:
    {
      auto defined = new ViewModelPropertyViewModel();
      defined->viewModelReferenceId(property.reference);
      return defined;
    }
  }
  return nullptr;
}

std::vector<rcp<rive::ViewModel>> LaneSchema::define() const
{
  std::vector<rcp<DataEnum>> dataEnums;
  for (const std::vector<std::string>& keys : enums)
  {
    auto dataEnum = make_rcp<DataEnumCustom>();
    for (const std::string& key : keys)
    {
      auto value = new DataEnumValue();
      value->key(key);
      value->value(key);
      dataEnum->addValue(value);
    }
    dataEnums.push_back(std::move(dataEnum));
  }
  std::vector<rcp<rive::ViewModel>> definitions;
  for (const ViewModel& viewModel : viewModels)
  {
    auto definition = make_rcp<rive::ViewModel>();
    definition->name(viewModel.name);
    for (const Property& property : viewModel.properties)
    {
      ViewModelProperty* defined = defineProperty(property, dataEnums);
      defined->name(property.name);
      definition->addProperty(defined);
    }
    definitions.push_back(std::move(definition));
  }
  return definitions;
}

// A number from the other side as a count, an index or a color.
static uint32_t toUint32(double number)
{
  if (!(number >= 1))
  {
    return 0;
  }
  return number >= UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(number);
}

struct LaneData::Slot final : public ViewModelInstanceValueDelegate
{
  LaneData* owner = nullptr;
  uint32_t index = 0;
  Kind kind = Kind::number;
  rcp<ViewModelInstanceValue> value;
  bool changed = false;
  // A trigger's fires since the last take.
  uint32_t fires = 0;

  ~Slot()
  {
    if (value != nullptr)
    {
      value->removeDelegate(this);
    }
  }

  void valueChanged() override
  {
    // Only that write: a listener it wakes may write other slots.
    if (owner->m_applying == this)
    {
      return;
    }
    fires++;
    changed = true;
    owner->m_changed = true;
  }

  Change read() const
  {
    Change change;
    change.slot = index;
    if (value == nullptr)
    {
      return change;
    }
    switch (kind)
    {
      case Kind::number:
        change.number = value->as<ViewModelInstanceNumber>()->propertyValue();
        break;
      case Kind::boolean:
        change.number = value->as<ViewModelInstanceBoolean>()->propertyValue();
        break;
      case Kind::color:
        change.number = static_cast<uint32_t>(
            value->as<ViewModelInstanceColor>()->propertyValue());
        break;
      case Kind::enumeration:
        change.number = value->as<ViewModelInstanceEnum>()->propertyValue();
        break;
      case Kind::string:
        change.text = value->as<ViewModelInstanceString>()->propertyValue();
        break;
      case Kind::trigger:
        change.number = fires;
        break;
      case Kind::viewModel:
        break;
    }
    return change;
  }

  void write(const Change& change)
  {
    if (value == nullptr)
    {
      return;
    }
    switch (kind)
    {
      case Kind::number:
        value->as<ViewModelInstanceNumber>()->propertyValue(
            static_cast<float>(change.number));
        break;
      case Kind::boolean:
        value->as<ViewModelInstanceBoolean>()->propertyValue(
            change.number != 0);
        break;
      case Kind::color:
        value->as<ViewModelInstanceColor>()->propertyValue(
            static_cast<int>(toUint32(change.number)));
        break;
      case Kind::enumeration:
        value->as<ViewModelInstanceEnum>()->value(toUint32(change.number));
        break;
      case Kind::string:
        value->as<ViewModelInstanceString>()->propertyValue(change.text);
        break;
      case Kind::trigger:
        for (auto fire = std::min(toUint32(change.number), kFires); fire > 0;
             fire--)
        {
          value->as<ViewModelInstanceTrigger>()->trigger();
        }
        break;
      case Kind::viewModel:
        break;
    }
  }
};

// A nested view model of the bound instance, watched for being replaced.
struct LaneData::Nested final : public ViewModelInstanceValueDelegate
{
  LaneData* owner = nullptr;
  rcp<ViewModelInstanceValue> value;

  ~Nested() { value->removeDelegate(this); }

  // Not rebound here: the value is still telling its listeners.
  void valueChanged() override
  {
    owner->m_stale = true;
    owner->m_changed = true;
  }
};

LaneData::LaneData() = default;
LaneData::~LaneData() = default;

static bool holds(ViewModelInstanceValue* value, Kind kind)
{
  switch (kind)
  {
    case Kind::number:
      return value->is<ViewModelInstanceNumber>();
    case Kind::boolean:
      return value->is<ViewModelInstanceBoolean>();
    case Kind::color:
      return value->is<ViewModelInstanceColor>();
    case Kind::trigger:
      return value->is<ViewModelInstanceTrigger>();
    case Kind::string:
      return value->is<ViewModelInstanceString>();
    case Kind::enumeration:
      return value->is<ViewModelInstanceEnum>();
    case Kind::viewModel:
      return value->is<ViewModelInstanceViewModel>();
  }
  return false;
}

static ViewModelInstanceValue* makeValue(Kind kind)
{
  switch (kind)
  {
    case Kind::number:
      return new ViewModelInstanceNumber();
    case Kind::boolean:
      return new ViewModelInstanceBoolean();
    case Kind::color:
      return new ViewModelInstanceColor();
    case Kind::trigger:
      return new ViewModelInstanceTrigger();
    case Kind::string:
      return new ViewModelInstanceString();
    case Kind::enumeration:
      return new ViewModelInstanceEnum();
    case Kind::viewModel:
      return new ViewModelInstanceViewModel();
  }
  return nullptr;
}

void LaneData::add(Kind kind, ViewModelInstanceValue* value)
{
  auto slot = std::make_unique<Slot>();
  slot->owner = this;
  slot->index = static_cast<uint32_t>(m_slots.size());
  slot->kind = kind;
  if (value != nullptr)
  {
    slot->value = ref_rcp(value);
    value->addDelegate(slot.get());
  }
  m_slots.push_back(std::move(slot));
}

// With definitions it makes the values under instance; without, it finds
// the ones instance has.
void LaneData::walk(
    const LaneSchema& schema,
    size_t viewModel,
    ViewModelInstance* instance,
    const std::vector<rcp<ViewModel>>* definitions,
    std::vector<size_t>& path)
{
  path.push_back(viewModel);
  const auto& properties = schema.viewModels[viewModel].properties;
  for (size_t i = 0; i < properties.size() && m_walked < kMaxProperties; i++)
  {
    m_walked++;
    const LaneSchema::Property& property = properties[i];
    ViewModelInstanceValue* value = nullptr;
    if (definitions != nullptr)
    {
      value = makeValue(property.kind);
      value->viewModelProperty((*definitions)[viewModel]->property(i));
      value->viewModelPropertyId(static_cast<uint32_t>(i));
      instance->appendValue(value);
#ifdef WITH_RIVE_EDITOR
      // An editor build skips a value's change callback until it is validated.
      value->markValidated();
#endif
    }
    else if (instance != nullptr)
    {
      value = instance->propertyValue(property.id);
      if (value != nullptr && !holds(value, property.kind))
      {
        value = nullptr;
      }
    }
    if (property.kind != Kind::viewModel)
    {
      add(property.kind, value);
      continue;
    }
    // A view model inside itself would never end.
    if (property.reference >= schema.viewModels.size() ||
        path.size() >= kMaxNesting ||
        std::find(path.begin(), path.end(), property.reference) != path.end())
    {
      continue;
    }
    auto nested = value != nullptr ? value->as<ViewModelInstanceViewModel>()
                                   : nullptr;
    rcp<ViewModelInstance> child;
    if (definitions != nullptr)
    {
      child = make_rcp<ViewModelInstance>();
      child->viewModel((*definitions)[property.reference].get());
      nested->parentViewModelInstance(instance);
      nested->referenceViewModelInstance(child);
    }
    else if (nested != nullptr)
    {
      child = nested->referenceViewModelInstance();
      auto watch = std::make_unique<Nested>();
      watch->owner = this;
      watch->value = ref_rcp(value);
      value->addDelegate(watch.get());
      m_nested.push_back(std::move(watch));
    }
    walk(schema, property.reference, child.get(), definitions, path);
  }
  path.pop_back();
}

void LaneData::bind(
    const LaneSchema& schema,
    size_t viewModel,
    ViewModelInstance* instance)
{
  m_slots.clear();
  m_nested.clear();
  m_walked = 0;
  m_schema = &schema;
  m_viewModel = viewModel;
  m_instance = instance;
  std::vector<size_t> path;
  if (viewModel < schema.viewModels.size())
  {
    walk(schema, viewModel, instance, nullptr, path);
  }
}

// The schema alone lays the slots out, so those bound again are the same
// slots over what the instance holds now.
void LaneData::rebind()
{
  if (!m_stale)
  {
    return;
  }
  m_stale = false;
  m_resend = true;
  std::vector<std::unique_ptr<Slot>> before = std::move(m_slots);
  bind(*m_schema, m_viewModel, m_instance);
  // A trigger's fires are not values the new instance could say again.
  for (size_t i = 0; i < m_slots.size(); i++)
  {
    if (m_slots[i]->kind == Kind::trigger)
    {
      m_slots[i]->changed = before[i]->changed;
      m_slots[i]->fires = before[i]->fires;
    }
  }
}

rcp<ViewModelInstance> LaneData::mirror(
    const LaneSchema& schema,
    size_t viewModel,
    const std::vector<rcp<ViewModel>>& definitions)
{
  m_slots.clear();
  m_walked = 0;
  if (viewModel >= schema.viewModels.size() ||
      definitions.size() != schema.viewModels.size())
  {
    return nullptr;
  }
  auto instance = make_rcp<ViewModelInstance>();
  instance->viewModel(definitions[viewModel].get());
  std::vector<size_t> path;
  walk(schema, viewModel, instance.get(), &definitions, path);
  return instance;
}

size_t LaneData::slotCount() const { return m_slots.size(); }

bool LaneData::trigger(uint32_t slot) const
{
  return slot < m_slots.size() && m_slots[slot]->kind == Kind::trigger;
}

std::vector<LaneData::Change> LaneData::take(bool everything)
{
  rebind();
  everything = everything || m_resend;
  m_resend = false;
  std::vector<Change> changes;
  if (!m_changed && !everything)
  {
    return changes;
  }
  m_changed = false;
  for (const auto& slot : m_slots)
  {
    // A trigger that did not fire has nothing to catch up on.
    if (slot->changed ||
        (everything && slot->value != nullptr && slot->kind != Kind::trigger))
    {
      changes.push_back(slot->read());
    }
    slot->changed = false;
    slot->fires = 0;
  }
  return changes;
}

// NaN is the same as itself here, or the two sides would never agree on it.
static bool same(const LaneData::Change& a, const LaneData::Change& b)
{
  return a.text == b.text && (a.number == b.number ||
                              (std::isnan(a.number) && std::isnan(b.number)));
}

void LaneData::apply(const Change& change, bool echo)
{
  rebind();
  if (change.slot >= m_slots.size())
  {
    return;
  }
  Slot& slot = *m_slots[change.slot];
  // A trigger's fire is the other side's, never this side's to say back.
  m_applying = !echo || slot.kind == Kind::trigger ? &slot : nullptr;
  slot.write(change);
  m_applying = nullptr;
  // A listener that wrote the slot again changed it on this side, which the
  // value does not report from inside its own change.
  if (slot.value != nullptr && slot.kind != Kind::trigger &&
      !same(slot.read(), change))
  {
    slot.changed = true;
    m_changed = true;
  }
}
#endif
