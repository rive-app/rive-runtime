#include "rive/file.hpp"
#include "rive/generated/viewmodel/data_enum_custom_base.hpp"
#include "rive/generated/viewmodel/data_enum_value_base.hpp"
#include "rive/generated/viewmodel/viewmodel_base.hpp"
#include "rive/generated/viewmodel/viewmodel_component_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_enum_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_value_base.hpp"
#include "rive/generated/viewmodel/viewmodel_property_enum_base.hpp"
#include "rive/generated/viewmodel/viewmodel_property_enum_custom_base.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_enum_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_runtime.hpp"
#include "riv_bytes.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>

namespace
{
// One enum with the value "a", and a view model "VM" with one enum property
// "e" pointing at enum [enumId], plus one instance of it.
std::vector<uint8_t> enumFile(uint16_t propertyTypeKey, uint32_t enumId)
{
  RivBytes riv;
  riv.object(rive::BackboardBase::typeKey);
  riv.end();
  riv.object(rive::DataEnumCustomBase::typeKey);
  riv.end();
  riv.object(rive::DataEnumValueBase::typeKey);
  riv.propString(rive::DataEnumValueBase::keyPropertyKey, "a");
  riv.end();
  riv.object(rive::ViewModelBase::typeKey);
  riv.propString(rive::ViewModelComponentBase::namePropertyKey, "VM");
  riv.end();
  riv.object(propertyTypeKey);
  riv.propString(rive::ViewModelComponentBase::namePropertyKey, "e");
  if (propertyTypeKey == rive::ViewModelPropertyEnumCustomBase::typeKey)
  {
    riv.propUint(
        rive::ViewModelPropertyEnumCustomBase::enumIdPropertyKey,
        enumId);
  }
  riv.end();
  riv.object(rive::ViewModelInstanceBase::typeKey);
  riv.propUint(rive::ViewModelInstanceBase::viewModelIdPropertyKey, 0);
  riv.end();
  riv.object(rive::ViewModelInstanceEnumBase::typeKey);
  riv.propUint(
      rive::ViewModelInstanceValueBase::viewModelPropertyIdPropertyKey,
      0);
  riv.end();
  writeArtboardObject(riv);
  return riv.bytes();
}

rive::rcp<rive::ViewModelInstanceRuntime> importInstance(
    const std::vector<uint8_t>& bytes)
{
  rive::ImportResult result;
  auto file = rive::File::import(bytes, &gNoOpFactory, &result);
  REQUIRE(result == rive::ImportResult::success);
  REQUIRE(file != nullptr);
  auto viewModel = file->viewModelByName("VM");
  REQUIRE(viewModel != nullptr);
  auto instance = viewModel->createInstanceFromIndex(0);
  REQUIRE(instance != nullptr);
  return instance;
}
} // namespace

TEST_CASE("an enum property reads its enum's values", "[data binding]")
{
  auto instance = importInstance(
      enumFile(rive::ViewModelPropertyEnumCustomBase::typeKey, 0));
  auto property = instance->propertyEnum("e");
  REQUIRE(property != nullptr);
  CHECK(property->value() == "a");
  CHECK(property->values() == std::vector<std::string>{"a"});
}

TEST_CASE(
    "an enum property whose enum did not resolve reads as empty",
    "[data binding][malformed]")
{
  // A custom enum id past the file's enums, or the base enum property, which
  // has no enum at all.
  auto typeKey = GENERATE(
      (uint16_t)rive::ViewModelPropertyEnumCustomBase::typeKey,
      (uint16_t)rive::ViewModelPropertyEnumBase::typeKey);
  CAPTURE(typeKey);
  // Enum 1 does not exist; the base property writes no enum id.
  auto instance = importInstance(enumFile(typeKey, 1));
  auto property = instance->propertyEnum("e");
  REQUIRE(property != nullptr);

  CHECK(property->value() == "");
  CHECK(property->valueIndex() == 0);
  CHECK(property->values().empty());
  CHECK(property->enumType() == "");
  // With no enum to look values up in, the setters do nothing.
  property->value("a");
  property->valueIndex(0);
}
