#include "rive/animation/keyed_object.hpp"
#include "rive/animation/keyed_property.hpp"
#include "rive/animation/layer_state_flags.hpp"
#include "rive/animation/linear_animation.hpp"
#include "rive/animation/nested_state_machine.hpp"
#include "rive/animation/state_machine.hpp"
#include "rive/animation/state_machine_input_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/core/binary_data_reader.hpp"
#include "rive/core/reader.h"
#include "rive/core/vector_binary_writer.hpp"
#include "rive/file.hpp"
#include "rive/generated/animation/any_state_base.hpp"
#include "rive/generated/animation/blend_animation_1d_base.hpp"
#include "rive/generated/animation/blend_state_1d_input_base.hpp"
#include "rive/generated/animation/entry_state_base.hpp"
#include "rive/generated/animation/exit_state_base.hpp"
#include "rive/generated/animation/keyed_object_base.hpp"
#include "rive/generated/animation/keyed_property_base.hpp"
#include "rive/generated/animation/keyframe_callback_base.hpp"
#include "rive/generated/animation/keyframe_color_base.hpp"
#include "rive/generated/animation/keyframe_double_base.hpp"
#include "rive/generated/animation/linear_animation_base.hpp"
#include "rive/generated/animation/listener_align_target_base.hpp"
#include "rive/generated/animation/listener_bool_change_base.hpp"
#include "rive/generated/animation/listener_number_change_base.hpp"
#include "rive/generated/animation/listener_trigger_change_base.hpp"
#include "rive/generated/animation/listener_viewmodel_change_base.hpp"
#include "rive/generated/animation/nested_number_base.hpp"
#include "rive/generated/animation/nested_state_machine_base.hpp"
#include "rive/generated/animation/state_machine_base.hpp"
#include "rive/generated/animation/state_machine_bool_base.hpp"
#include "rive/generated/animation/state_machine_layer_base.hpp"
#include "rive/generated/animation/state_machine_listener_single_base.hpp"
#include "rive/generated/animation/state_transition_base.hpp"
#include "rive/generated/animation/transition_property_viewmodel_comparator_base.hpp"
#include "rive/generated/artboard_base.hpp"
#include "rive/generated/artboard_component_list_base.hpp"
#include "rive/generated/backboard_base.hpp"
#include "rive/generated/component_base.hpp"
#include "rive/generated/constraints/translation_constraint_base.hpp"
#include "rive/generated/constraints/scrolling/scroll_constraint_base.hpp"
#include "rive/generated/data_bind/bindable_property_boolean_base.hpp"
#include "rive/generated/data_bind/bindable_property_number_base.hpp"
#include "rive/generated/data_bind/converters/data_converter_boolean_negate_base.hpp"
#include "rive/generated/data_bind/converters/data_converter_group_base.hpp"
#include "rive/generated/data_bind/converters/data_converter_group_item_base.hpp"
#include "rive/generated/data_bind/converters/data_converter_number_to_list_base.hpp"
#include "rive/generated/data_bind/data_bind_base.hpp"
#include "rive/generated/data_bind/data_bind_context_base.hpp"
#include "rive/generated/draw_rules_base.hpp"
#include "rive/generated/foreground_layout_drawable_base.hpp"
#include "rive/generated/nested_artboard_base.hpp"
#include "rive/generated/node_base.hpp"
#include "rive/generated/shapes/shape_base.hpp"
#include "rive/generated/shapes/paint/linear_gradient_base.hpp"
#include "rive/generated/shapes/paint/solid_color_base.hpp"
#include "rive/generated/shapes/paint/feather_base.hpp"
#include "rive/generated/shapes/paint/fill_base.hpp"
#include "rive/generated/shapes/contour_mesh_vertex_base.hpp"
#include "rive/generated/shapes/list_path_base.hpp"
#include "rive/generated/shapes/mesh_vertex_base.hpp"
#include "rive/generated/shapes/rectangle_base.hpp"
#include "rive/generated/shapes/shape_base.hpp"
#include "rive/generated/shapes/straight_vertex_base.hpp"
#include "rive/generated/text/text_base.hpp"
#include "rive/generated/text/text_modifier_group_base.hpp"
#include "rive/generated/text/text_modifier_range_base.hpp"
#include "rive/generated/text/text_style_global_base.hpp"
#include "rive/generated/text/text_value_run_base.hpp"
#include "rive/generated/text/text_variation_modifier_base.hpp"
#include "rive/generated/viewmodel/viewmodel_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_boolean_base.hpp"
#include "rive/generated/viewmodel/viewmodel_instance_number_base.hpp"
#include "rive/generated/viewmodel/viewmodel_property_boolean_base.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/node.hpp"
#include "rive/property_recorder.hpp"
#include "rive/generated/core_registry.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_list_item.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <algorithm>
#include <cstring>

// Importing a damaged Rive file (one that was truncated in transit, cached
// partially, or corrupted on disk) must never crash or corrupt the heap. The
// importer is expected to either succeed or return ImportResult::malformed and
// a null File -- nothing in between.
//
// This guards two memory-safety fixes in the import path:
//
//   * File::m_backboard is now initialized to null. If a read fails before a
//     Backboard object has been parsed, ~File() runs `delete m_backboard`; an
//     uninitialized pointer there is a free() of a garbage address, which
//     corrupts the allocator and later crashes at an unrelated malloc/new.
//
//   * BinaryReader::readBytes() now treats an over-long file-controlled length
//     as overflow and returns an empty Span anchored at the end of the buffer,
//     so a sub-reader built over the returned Span cannot read past the end.
//
// Run under AddressSanitizer to catch the heap violations these fixes prevent:
//   ./test.sh clean asan -m "[malformed]"

// A representative valid file. A data-binding file is used on purpose: its
// data binds carry length-prefixed source-path blobs, so truncating through
// them also exercises BinaryReader::readBytes().
static const char* kAsset = "assets/data_binding_test_2.riv";

TEST_CASE("truncated file import never crashes", "[file][malformed]")
{
  std::vector<uint8_t> bytes = ReadFile(kAsset);

  // Import every prefix of the file, including the empty prefix and the full
  // file. Each must resolve cleanly and the returned File (when the import
  // fails) must destruct without touching uninitialized state.
  for (size_t length = 0; length <= bytes.size(); length++)
  {
    std::vector<uint8_t> truncated(bytes.begin(), bytes.begin() + length);
    rive::ImportResult result;
    auto file = rive::File::import(truncated, &gNoOpFactory, &result, nullptr);
    if (result == rive::ImportResult::success)
    {
      REQUIRE(file != nullptr);
    }
    else
    {
      REQUIRE(file == nullptr);
    }
  }
}

TEST_CASE("full file still imports after the guards", "[file][malformed]")
{
  auto file = ReadRiveFile(kAsset);
  REQUIRE(file->artboard() != nullptr);
}

// Scripts can now import bytes from anywhere (context:decodeFile), so crafted
// files have to fail as malformed rather than crash. The cases below each
// used to abort, overflow the stack, or loop until out of memory.

namespace
{
// kAsset with the length prefix of its first artboard's name replaced by
// `encodedLength` (a varuint as written in the file).
std::vector<uint8_t> withNameLength(const std::vector<uint8_t>& encodedLength)
{
  std::vector<uint8_t> bytes = ReadFile(kAsset);
  auto file = ReadRiveFile(kAsset);
  std::string name = file->artboardNameAt(0);
  REQUIRE(!name.empty());
  REQUIRE(name.size() < 128); // one-byte varuint length in the file
  std::vector<uint8_t> needle;
  needle.push_back((uint8_t)name.size());
  needle.insert(needle.end(), name.begin(), name.end());
  auto at = std::search(
      bytes.begin(),
      bytes.end(),
      needle.begin(),
      needle.end());
  REQUIRE(at != bytes.end());
  size_t offset = (size_t)(at - bytes.begin());
  std::vector<uint8_t> patched(bytes.begin(), bytes.begin() + offset);
  patched.insert(patched.end(), encodedLength.begin(), encodedLength.end());
  patched.insert(patched.end(), bytes.begin() + offset + 1, bytes.end());
  return patched;
}

rive::ImportResult importResult(const std::vector<uint8_t>& bytes)
{
  rive::ImportResult result = rive::ImportResult::success;
  auto file = rive::File::import(bytes, &gNoOpFactory, &result, nullptr);
  CHECK((file == nullptr) == (result != rive::ImportResult::success));
  return result;
}
} // namespace

TEST_CASE(
    "string lengths past the end of the file are refused",
    "[file][malformed]")
{
  // 2^40: used to be allocated up front, which aborts without exceptions.
  CHECK(
      importResult(withNameLength({0x80, 0x80, 0x80, 0x80, 0x80, 0x20})) ==
      rive::ImportResult::malformed);
  // UINT64_MAX: length + 1 used to wrap to a 0-byte buffer that the whole
  // string was then copied into.
  CHECK(
      importResult(withNameLength(
          {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01})) ==
      rive::ImportResult::malformed);
}

TEST_CASE("an over-long varuint is refused", "[file][malformed]")
{
  // Eleven continuation bytes: the shift used to run past 63 bits, which
  // is undefined.
  CHECK(
      importResult(withNameLength(
          {0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x80,
           0x01})) == rive::ImportResult::malformed);
}

TEST_CASE("a varuint with bits past 64 is refused", "[file][malformed]")
{
  // The artboard name's own length, spread over ten groups: bit 64 in the
  // last one used to fall off the shift and leave a valid file behind.
  size_t length = ReadRiveFile(kAsset)->artboardNameAt(0).size();
  REQUIRE(length < 128);
  uint8_t first = (uint8_t)(length | 0x80);
  CHECK(
      importResult(withNameLength(
          {first, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02})) ==
      rive::ImportResult::malformed);
  // The same ten groups without the stray bit still import.
  CHECK(
      importResult(withNameLength(
          {first, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00})) ==
      rive::ImportResult::success);
}

TEST_CASE("a 32 bit varuint with bits past 31 is refused", "[file][malformed]")
{
  uint8_t overflowing[] = {0x80, 0x80, 0x80, 0x80, 0x10};
  rive::BinaryDataReader reader(overflowing, sizeof(overflowing));
  reader.readVarUint32();
  CHECK(reader.didOverflow());
  uint8_t largest[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
  rive::BinaryDataReader max(largest, sizeof(largest));
  CHECK(max.readVarUint32() == 0xFFFFFFFFu);
  CHECK_FALSE(max.didOverflow());
}

TEST_CASE("the largest 64 bit varuint decodes", "[file][malformed]")
{
  uint8_t largest[] =
      {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
  uint64_t value = 0;
  CHECK(
      decode_uint_leb(largest, largest + sizeof(largest), &value) ==
      sizeof(largest));
  CHECK(value == UINT64_MAX);
}

TEST_CASE(
    "a nested artboard cycle loads without the references closing it",
    "[file][malformed]")
{
  // Main and Widget nest each other. Instancing either recursed until the
  // stack overflowed.
  std::vector<uint8_t> bytes = ReadFile("assets/nested_artboard_cycle.riv");
  auto sources = [](const std::vector<uint8_t>& bytes) {
    rive::ImportResult result;
    auto file = rive::File::import(bytes, &gNoOpFactory, &result, nullptr);
    REQUIRE(result == rive::ImportResult::success);
    REQUIRE(file->artboardCount() == 2);
    std::vector<rive::Artboard*> referenced;
    for (size_t i = 0; i < file->artboardCount(); i++)
    {
      auto nested = file->artboard(i)->find<rive::NestedArtboard>();
      REQUIRE(nested.size() == 1);
      referenced.push_back(nested[0]->sourceArtboard());
      CHECK(file->artboardAt(i) != nullptr);
    }
    return std::make_pair(file, referenced);
  };
  auto mutual = sources(bytes);
  CHECK(mutual.second[0] == nullptr);
  CHECK(mutual.second[1] == nullptr);

  // Widget's NestedArtboard (type 92) with its artboardId (key 197) moved
  // from Main to Widget: Main's reference is no longer on the cycle.
  const uint8_t widgetNestsMain[] = {0x5C, 0xC5, 0x01, 0x00};
  auto at = std::search(
      bytes.begin(),
      bytes.end(),
      std::begin(widgetNestsMain),
      std::end(widgetNestsMain));
  REQUIRE(at != bytes.end());
  at[3] = 0x01;
  auto self = sources(bytes);
  CHECK(self.second[0] == self.first->artboard(1));
  CHECK(self.second[1] == nullptr);
}

TEST_CASE(
    "a view model that contains itself creates a finite instance",
    "[file][malformed]")
{
  // Built by rive-cli from:
  //   <ViewModel name="Node" id="0:40">
  //       <ViewModelPropertyNumber name="value" id="0:42"/>
  //       <ViewModelPropertyViewModel viewModelReferenceId="0:40"
  //                                   name="child" id="0:41"/>
  //   </ViewModel>
  // Creating a blank instance recursed until the stack overflowed.
  auto file = ReadRiveFile("assets/viewmodel_self_reference.riv");
  auto viewModel = file->viewModel("Node");
  REQUIRE(viewModel != nullptr);
  auto instance = file->createViewModelInstance(viewModel);
  REQUIRE(instance != nullptr);
  auto child = instance->propertyValue("child");
  REQUIRE(child != nullptr);
  CHECK(
      child->as<rive::ViewModelInstanceViewModel>()
          ->referenceViewModelInstance() == nullptr);
  CHECK(file->createViewModelInstance(file->artboard()) != nullptr);
}

namespace
{
// The instance a view model property holds, or null when it holds none.
rive::ViewModelInstance* nested(
    rive::ViewModelInstance* instance,
    const std::string& name)
{
  auto value = instance->propertyValue(name);
  if (value == nullptr)
  {
    return nullptr;
  }
  return value->as<rive::ViewModelInstanceViewModel>()
      ->referenceViewModelInstance()
      .get();
}
} // namespace

TEST_CASE(
    "a view model chain deeper than an authored file stops nesting",
    "[file][malformed]")
{
  // Built by rive-cli from 300 view models, VM0 to VM299, each one's
  // "child" holding the next. A crafted file can make such a chain long
  // enough to overflow the stack, so nesting stops at 256 instances.
  auto file = ReadRiveFile("assets/viewmodel_deep_chain.riv");
  auto instance = file->createViewModelInstance(file->viewModel("VM0"));
  REQUIRE(instance != nullptr);
  size_t depth = 1;
  for (auto* at = nested(instance.get(), "child"); at != nullptr;
       at = nested(at, "child"))
  {
    depth++;
  }
  CHECK(depth == 256);
}

TEST_CASE(
    "a view model graph that fans out stops at an instance budget",
    "[file][malformed]")
{
  // Built by rive-cli from 24 view models, L0 to L23, each one's "a" and
  // "b" both holding the next: 2^24 - 1 instances in full, a count a
  // crafted file can push past any memory. Creation stops at the budget,
  // a small one here, since the default's 100000 instances are slow under
  // the sanitizers.
  auto file = ReadRiveFile("assets/viewmodel_fan_out.riv");
  auto instance = file->createBoundedViewModelInstance(
      file->viewModel("L0"),
      1000);
  REQUIRE(instance != nullptr);
  size_t count = 0;
  std::vector<rive::ViewModelInstance*> pending = {instance.get()};
  while (!pending.empty())
  {
    auto* at = pending.back();
    pending.pop_back();
    count++;
    for (const char* name : {"a", "b"})
    {
      if (auto* next = nested(at, name))
      {
        pending.push_back(next);
      }
    }
  }
  CHECK(count == 1000);
}

TEST_CASE(
    "copying an authored instance chain stops nesting",
    "[file][malformed]")
{
  // Built by rive-cli from a view model Node whose "child" holds a Node,
  // with 300 authored instances, each one's child the next. The artboard's
  // default instance copies that chain, which a crafted file can make deep
  // enough to overflow the stack, so the copy stops at 256.
  auto file = ReadRiveFile("assets/viewmodel_instance_chain.riv");
  auto instance = file->createDefaultViewModelInstance(file->artboard());
  REQUIRE(instance != nullptr);
  size_t depth = 1;
  for (auto* at = nested(instance.get(), "child"); at != nullptr;
       at = nested(at, "child"))
  {
    depth++;
  }
  CHECK(depth == 256);
  // Completing the file's own instances walks the same chain, and stops at
  // the same depth.
  file->completeViewModelProperties(file->viewModel("Node")->instance(0));
}

namespace
{
// Writes a file record by record, for shapes no exporter makes.
class RivWriter
{
public:
  RivWriter() : m_writer(&m_bytes)
  {
    m_writer.write((const uint8_t*)"RIVE", 4);
    m_writer.writeVarUint((uint32_t)rive::File::majorVersion);
    m_writer.writeVarUint((uint32_t)rive::File::minorVersion);
    m_writer.writeVarUint((uint32_t)0);
    // No table of contents: every key is one the runtime knows.
    m_writer.writeVarUint((uint32_t)0);
    record(rive::BackboardBase::typeKey);
  }

  struct Property
  {
    uint16_t key;
    uint32_t value;
    enum : uint8_t
    {
      uint,
      number,
      path
    } kind = uint;
  };

  static Property number(uint16_t key, float value)
  {
    Property property = {key, 0, Property::number};
    memcpy(&property.value, &value, sizeof(value));
    return property;
  }

  // A path of two ids, as its bytes.
  static Property path(uint16_t key, uint8_t first, uint8_t second)
  {
    return {key, (uint32_t)first | (uint32_t)second << 8, Property::path};
  }

  void record(uint16_t typeKey, std::initializer_list<Property> properties = {})
  {
    m_writer.writeVarUint((uint32_t)typeKey);
    for (const auto& property : properties)
    {
      m_writer.writeVarUint((uint32_t)property.key);
      switch (property.kind)
      {
        case Property::uint:
          m_writer.writeVarUint(property.value);
          break;
        case Property::number:
          m_writer.write(property.value);
          break;
        case Property::path:
          m_writer.writeVarUint((uint32_t)2);
          m_writer.write((uint8_t)property.value);
          m_writer.write((uint8_t)(property.value >> 8));
          break;
      }
    }
    m_writer.writeVarUint((uint32_t)0);
  }

  // An artboard with a shape a pointer at its center hits, as object 1.
  void hittableShape(uint32_t viewModelId = rive::Core::emptyId)
  {
    record(
        rive::ArtboardBase::typeKey,
        {number(rive::LayoutComponentBase::widthPropertyKey, 500),
         number(rive::LayoutComponentBase::heightPropertyKey, 500),
         {rive::ArtboardBase::viewModelIdPropertyKey, viewModelId}});
    record(
        rive::ShapeBase::typeKey,
        {number(rive::NodeBase::xPropertyKey, 250),
         number(rive::NodeBase::yPropertyKey, 250)});
    record(
        rive::RectangleBase::typeKey,
        {{rive::ComponentBase::parentIdPropertyKey, 1},
         number(rive::ParametricPathBase::widthPropertyKey, 200),
         number(rive::ParametricPathBase::heightPropertyKey, 200)});
  }

  const std::vector<uint8_t>& bytes() const { return m_bytes; }

private:
  std::vector<uint8_t> m_bytes;
  rive::VectorBinaryWriter m_writer;
};
} // namespace

TEST_CASE(
    "a bind to a property its target doesn't have is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::NodeBase::typeKey);
  riv.record(
      rive::DataBindBase::typeKey,
      {{rive::DataBindBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(rive::NodeBase::typeKey);
  // Applying it used to write the node as draw rules.
  riv.record(
      rive::DataBindBase::typeKey,
      {{rive::DataBindBase::propertyKeyPropertyKey,
        rive::DrawRulesBase::drawTargetIdPropertyKey}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  REQUIRE(file->artboard()->dataBinds().size() == 1);
  CHECK(
      file->artboard()->dataBinds()[0]->propertyKey() ==
      (uint32_t)rive::NodeBase::xPropertyKey);
}

TEST_CASE(
    "a bind to a bindable view model is kept with a key of its own",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::BindablePropertyViewModelBase::typeKey);
  // The editor writes these with the key of an instance's value.
  riv.record(
      rive::DataBindBase::typeKey,
      {{rive::DataBindBase::propertyKeyPropertyKey,
        rive::ViewModelInstanceViewModelBase::propertyValuePropertyKey}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto machine = file->artboard()->stateMachine(0);
  REQUIRE(machine->dataBindCount() == 1);
  CHECK(
      machine->dataBind(0)->propertyKey() ==
      (uint32_t)rive::BindablePropertyIdBase::propertyValuePropertyKey);
}

TEST_CASE(
    "a keyframe after the next artboard starts joins no earlier animation",
    "[file][malformed]")
{
  // The first artboard's keyed object names no object, so it's dropped as
  // that artboard initializes: when the second one's record is read.
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 99}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(rive::KeyFrameDoubleBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  // Used to be added to the dropped keyed property.
  riv.record(rive::KeyFrameDoubleBase::typeKey);
  CHECK(importResult(riv.bytes()) == rive::ImportResult::success);
}

TEST_CASE(
    "a state after a new state machine joins no earlier layer",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineNumberBase::typeKey);
  // Both used to join the first machine's layer, the blend state checked
  // against the second machine's input.
  riv.record(
      rive::StateTransitionBase::typeKey,
      {{rive::StateTransitionBase::stateToIdPropertyKey, 3}});
  riv.record(
      rive::BlendState1DInputBase::typeKey,
      {{rive::BlendState1DInputBase::inputIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->stateMachine(0)->layer(0)->stateCount() == 3);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  machine->advanceAndApply(0.1f);
}

TEST_CASE(
    "a transition after a new layer joins no earlier state",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  // Used to join the first layer's entry state.
  riv.record(rive::StateTransitionBase::typeKey);
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto machine = file->artboard()->stateMachine(0);
  REQUIRE(machine->layerCount() == 2);
  CHECK(machine->layer(0)->state(2)->transitionCount() == 0);
}

TEST_CASE(
    "a keyed object after the next artboard starts joins no earlier animation",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  // Used to join the first artboard's animation, past its validation.
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  REQUIRE(file->artboard(0)->animationCount() == 1);
  CHECK(file->artboard(0)->animation(0)->numKeyedObjects() == 0);
}

TEST_CASE(
    "draw rules with a child that isn't a draw target import",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(
      rive::DrawRulesBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  // Used to be read as a DrawTarget.
  riv.record(
      rive::SolidColorBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 2}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);
}

TEST_CASE(
    "a type this runtime doesn't know inside a state machine imports",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  // Holds an input's place as null, which used to be dereferenced.
  riv.record(60000);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto stateMachine = file->artboard()->stateMachine(0);
  REQUIRE(stateMachine != nullptr);
  CHECK(stateMachine->inputCount() == 1);
  CHECK(stateMachine->input("missing") == nullptr);
  auto artboard = file->artboardDefault();
  auto instance = artboard->stateMachineAt(0);
  REQUIRE(instance != nullptr);
  CHECK(instance->getBool("missing") == nullptr);
  instance->advanceAndApply(0.0f);
}

TEST_CASE(
    "an input after an unknown one keeps its recorded default",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(60000);
  riv.record(
      rive::StateMachineBoolBase::typeKey,
      {{rive::StateMachineBoolBase::valuePropertyKey, 1}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  rive::PropertyRecorder recorder;
  recorder.recordStateMachineInputs(file->artboard()->stateMachine(0));
  auto artboard = file->artboardDefault();
  auto instance = artboard->stateMachineAt(0);
  REQUIRE(instance != nullptr);
  auto input = instance->getBool("");
  REQUIRE(input != nullptr);
  CHECK(input->value());
  input->value(false);
  recorder.apply(instance.get());
  CHECK(input->value());
}

TEST_CASE(
    "a gradient outside a fill or stroke imports and updates",
    "[file][malformed]")
{
  // Under a second node, building its dependencies used to assert.
  uint32_t parent = GENERATE(1, 2);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  // Gets no render paint, which its update used to write to.
  riv.record(
      rive::LinearGradientBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, parent}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);
}

TEST_CASE(
    "a nested animation listed before its nested artboard is torn down",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  // Deleted first, and the nested artboard's destructor used to read it.
  riv.record(
      rive::NestedStateMachineBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 2}});
  riv.record(
      rive::NestedArtboardBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  importResult(riv.bytes());
}

TEST_CASE(
    "a view model value read under one instance and parented to another has "
    "one owner",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::ViewModelInstanceBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(
      rive::ViewModelInstanceBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  // Used to be freed by both.
  riv.record(
      rive::ViewModelInstanceNumberBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  importResult(riv.bytes());
}

TEST_CASE(
    "a comparator that fails to import leaves its bindable property alive",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::BindablePropertyNumberBase::typeKey);
  // Targets the property, and the machine keeps it.
  riv.record(rive::DataBindBase::typeKey);
  // No condition to join, so it fails, and used to free the property.
  riv.record(rive::TransitionPropertyViewModelComparatorBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  REQUIRE(artboard->stateMachineAt(0) != nullptr);
}

TEST_CASE(
    "every object type is freed wherever a damaged file puts it",
    "[file][malformed]")
{
  // What takes a record depends on the records before it.
  const std::vector<std::vector<uint16_t>> contexts = {
      {},
      {rive::ArtboardBase::typeKey},
      {rive::ArtboardBase::typeKey,
       rive::LinearAnimationBase::typeKey,
       rive::KeyedObjectBase::typeKey,
       rive::KeyedPropertyBase::typeKey},
      {rive::ArtboardBase::typeKey,
       rive::StateMachineBase::typeKey,
       rive::StateMachineLayerBase::typeKey,
       rive::AnimationStateBase::typeKey,
       rive::StateTransitionBase::typeKey,
       rive::TransitionViewModelConditionBase::typeKey},
      {rive::ViewModelBase::typeKey, rive::ViewModelInstanceBase::typeKey},
      {rive::ViewModelBase::typeKey,
       rive::ViewModelInstanceBase::typeKey,
       rive::ArtboardBase::typeKey},
  };
  for (int typeKey = 0; typeKey <= UINT16_MAX; typeKey++)
  {
    std::unique_ptr<rive::Core> known(
        rive::CoreRegistry::makeCoreInstance(typeKey));
    // A second backboard is a case of its own.
    if (known == nullptr || typeKey == rive::BackboardBase::typeKey)
    {
      continue;
    }
    // Alone, three in a row, and with a bind on it.
    const std::vector<std::vector<uint16_t>> shapes = {
        {(uint16_t)typeKey},
        {(uint16_t)typeKey, (uint16_t)typeKey, (uint16_t)typeKey},
        {(uint16_t)typeKey, rive::DataBindContextBase::typeKey},
    };
    for (const auto& context : contexts)
    {
      for (const auto& shape : shapes)
      {
        RivWriter riv;
        for (auto key : context)
        {
          riv.record(key);
        }
        for (auto key : shape)
        {
          riv.record(key);
        }
        auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
        if (file == nullptr)
        {
          continue;
        }
        for (size_t i = 0; i < file->artboardCount(); i++)
        {
          if (auto artboard = file->artboardAt(i))
          {
            artboard->advance(0.0f);
          }
        }
      }
    }
  }
}

TEST_CASE(
    "an instance value outside an instance is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ViewModelBase::typeKey);
  riv.record(rive::ViewModelInstanceBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  // Nothing took the copy each artboard instance made of it.
  riv.record(rive::ViewModelInstanceNumberBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[1] == nullptr);
  CHECK(file->artboardAt(0) != nullptr);
}

TEST_CASE(
    "a view model instance doesn't refer back to itself",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ViewModelBase::typeKey);
  riv.record(
      rive::ViewModelPropertyViewModelBase::typeKey,
      {{rive::ViewModelPropertyViewModelBase::viewModelReferenceIdPropertyKey,
        0}});
  riv.record(
      rive::ViewModelInstanceBase::typeKey,
      {{rive::ViewModelInstanceBase::viewModelIdPropertyKey, 0}});
  riv.record(rive::ArtboardBase::typeKey);
  // Joins the instance above and names it as its own value.
  riv.record(
      rive::ViewModelInstanceViewModelBase::typeKey,
      {{rive::ViewModelInstanceValueBase::viewModelPropertyIdPropertyKey, 0},
       {rive::ViewModelInstanceViewModelBase::propertyValuePropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto instance = file->viewModel((size_t)0)->instance(0);
  REQUIRE(instance != nullptr);
  REQUIRE(instance->propertyValues().size() == 1);
  CHECK(
      instance->propertyValues()[0]
          ->as<rive::ViewModelInstanceViewModel>()
          ->referenceViewModelInstance() == nullptr);
}

TEST_CASE("a bone outside a bone is dropped", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::RootBoneBase::typeKey);
  riv.record(
      rive::BoneBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  // Used to read the artboard as a bone for its length.
  riv.record(rive::BoneBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[1] != nullptr);
  CHECK(file->artboard()->objects()[2] != nullptr);
  CHECK(file->artboard()->objects()[3] == nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE(
    "a mesh vertex or a part of a text outside its parent is dropped",
    "[file][malformed]")
{
  auto type = GENERATE(
      (uint16_t)rive::MeshVertexBase::typeKey,
      (uint16_t)rive::ContourMeshVertexBase::typeKey,
      (uint16_t)rive::TextValueRunBase::typeKey,
      (uint16_t)rive::TextModifierGroupBase::typeKey,
      (uint16_t)rive::TextModifierRangeBase::typeKey,
      (uint16_t)rive::TextVariationModifierBase::typeKey);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::NodeBase::typeKey);
  // Used to tell the node of a change as its mesh, text or modifier group.
  riv.record(type, {{rive::ComponentBase::parentIdPropertyKey, 1}});
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(
      rive::StateMachineListenerSingleBase::typeKey,
      {{rive::StateMachineListenerBase::targetIdPropertyKey, 2}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[1] != nullptr);
  CHECK(file->artboard()->objects()[2] == nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
}

TEST_CASE(
    "a listener action leaves alone an object read after it",
    "[file][malformed]")
{
  auto action = GENERATE(
      (uint16_t)rive::ListenerTriggerChangeBase::typeKey,
      (uint16_t)rive::ListenerNumberChangeBase::typeKey,
      (uint16_t)rive::ListenerBoolChangeBase::typeKey);
  RivWriter riv;
  riv.hittableShape();
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(
      rive::StateMachineListenerSingleBase::typeKey,
      {{rive::StateMachineListenerBase::targetIdPropertyKey, 1}});
  // Names the constraint, which the check at import has yet to see, and
  // used to fire it or set it as a nested input.
  riv.record(
      action,
      {{rive::ListenerInputChangeBase::nestedInputIdPropertyKey, 3}});
  riv.record(
      rive::TranslationConstraintBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  CHECK(machine->pointerMove(rive::Vec2D(250, 250)) != rive::HitResult::none);
  machine->advanceAndApply(0.1f);
}

// Its lowest byte is 1, so it reads as true where a bool is kept.
static const float kOddNumber = 1.00000012f;

TEST_CASE(
    "a listener action leaves alone an input of another kind read after it",
    "[file][malformed]")
{
  RivWriter riv;
  riv.hittableShape();
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(
      rive::StateMachineListenerSingleBase::typeKey,
      {{rive::StateMachineListenerBase::targetIdPropertyKey, 1}});
  // Used to set the bool below as a number.
  riv.record(
      rive::ListenerNumberChangeBase::typeKey,
      {{rive::ListenerInputChangeBase::inputIdPropertyKey, 0},
       RivWriter::number(
           rive::ListenerNumberChangeBase::valuePropertyKey,
           kOddNumber)});
  riv.record(rive::StateMachineBoolBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  CHECK(machine->pointerMove(rive::Vec2D(250, 250)) != rive::HitResult::none);
  auto input = rive::SMIBool::from(machine->input(0));
  REQUIRE(input != nullptr);
  CHECK(!input->value());
}

TEST_CASE(
    "a nested number leaves alone an input of another kind",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NestedArtboardBase::typeKey,
      {{rive::NestedArtboardBase::artboardIdPropertyKey, 1}});
  riv.record(
      rive::NestedStateMachineBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1},
       {rive::NestedAnimationBase::animationIdPropertyKey, 0}});
  // Used to set the nested artboard's bool as a number.
  riv.record(
      rive::NestedNumberBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 2},
       {rive::NestedInputBase::inputIdPropertyKey, 0},
       RivWriter::number(
           rive::NestedNumberBase::nestedValuePropertyKey,
           kOddNumber)});
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineBoolBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
  auto nested = artboard->find<rive::NestedStateMachine>();
  REQUIRE(nested.size() == 1);
  REQUIRE(nested[0]->stateMachineInstance() != nullptr);
  auto input = rive::SMIBool::from(nested[0]->stateMachineInstance()->input(0));
  REQUIRE(input != nullptr);
  CHECK(!input->value());
}

TEST_CASE(
    "a ping pong animation with nothing to cross finishes its advance",
    "[file][malformed]")
{
  bool workArea = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  // Each pass of its advance used to land outside the range again.
  if (workArea)
  {
    riv.record(
        rive::LinearAnimationBase::typeKey,
        {{rive::LinearAnimationBase::loopValuePropertyKey, 2},
         {rive::LinearAnimationBase::enableWorkAreaPropertyKey, 1},
         {rive::LinearAnimationBase::workStartPropertyKey, 10},
         {rive::LinearAnimationBase::workEndPropertyKey, 5}});
  }
  else
  {
    riv.record(
        rive::LinearAnimationBase::typeKey,
        {{rive::LinearAnimationBase::loopValuePropertyKey, 2},
         {rive::LinearAnimationBase::durationPropertyKey, 0}});
  }
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto animation = artboard->animationAt(0);
  REQUIRE(animation != nullptr);
  animation->advanceAndApply(1.0f / 60.0f);
  animation->advanceAndApply(1.0f / 60.0f);
}

TEST_CASE(
    "a listener that aligns the artboard itself does nothing",
    "[file][malformed]")
{
  RivWriter riv;
  riv.hittableShape();
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(
      rive::StateMachineListenerSingleBase::typeKey,
      {{rive::StateMachineListenerBase::targetIdPropertyKey, 1}});
  // The artboard has no parent, whose transform this used to read.
  riv.record(
      rive::ListenerAlignTargetBase::typeKey,
      {{rive::ListenerAlignTargetBase::targetIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  CHECK(machine->pointerMove(rive::Vec2D(250, 250)) != rive::HitResult::none);
  machine->advanceAndApply(0.1f);
  CHECK(artboard->x() == 0.0f);
  CHECK(artboard->y() == 0.0f);
}

TEST_CASE(
    "a listener's bind with no value to give is skipped",
    "[file][malformed]")
{
  // A converter used to be handed the missing value.
  bool converts = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::DataConverterBooleanNegateBase::typeKey);
  riv.record(rive::ViewModelBase::typeKey);
  riv.record(rive::ViewModelInstanceBase::typeKey);
  riv.record(
      rive::ViewModelInstanceBooleanBase::typeKey,
      {{rive::ViewModelInstanceValueBase::viewModelPropertyIdPropertyKey, 1}});
  riv.hittableShape(0);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(
      rive::StateMachineListenerSingleBase::typeKey,
      {{rive::StateMachineListenerBase::targetIdPropertyKey, 1}});
  riv.record(rive::BindablePropertyBooleanBase::typeKey);
  // Names a property the view model doesn't have, so it never gets a value,
  // which the listener's change used to read.
  riv.record(
      rive::DataBindContextBase::typeKey,
      {{rive::DataBindBase::flagsPropertyKey, 1},
       {rive::DataBindBase::converterIdPropertyKey,
        converts ? 0 : rive::Core::emptyId},
       RivWriter::path(
           rive::DataBindContextBase::sourcePathIdsPropertyKey,
           0,
           1)});
  riv.record(rive::ListenerViewModelChangeBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto instance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(instance != nullptr);
  artboard->bindViewModelInstance(instance);
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->bindViewModelInstance(instance);
  machine->advanceAndApply(0.1f);
  CHECK(machine->pointerMove(rive::Vec2D(250, 250)) != rive::HitResult::none);
  machine->advanceAndApply(0.1f);
}

TEST_CASE(
    "a converter group stops at a converter that takes no such value",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::DataConverterGroupBase::typeKey);
  riv.record(
      rive::DataConverterGroupItemBase::typeKey,
      {{rive::DataConverterGroupItemBase::converterIdPropertyKey, 1}});
  riv.record(
      rive::DataConverterGroupItemBase::typeKey,
      {{rive::DataConverterGroupItemBase::converterIdPropertyKey, 2}});
  // Gives back nothing for a boolean, which the next converter used to read.
  riv.record(rive::DataConverterNumberToListBase::typeKey);
  riv.record(rive::DataConverterBooleanNegateBase::typeKey);
  riv.record(rive::ViewModelBase::typeKey);
  riv.record(rive::ViewModelPropertyBooleanBase::typeKey);
  riv.record(rive::ViewModelInstanceBase::typeKey);
  riv.record(rive::ViewModelInstanceBooleanBase::typeKey);
  riv.record(
      rive::ArtboardBase::typeKey,
      {{rive::ArtboardBase::viewModelIdPropertyKey, 0}});
  riv.record(rive::NodeBase::typeKey);
  riv.record(
      rive::DataBindContextBase::typeKey,
      {{rive::DataBindBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey},
       {rive::DataBindBase::converterIdPropertyKey, 0},
       RivWriter::path(
           rive::DataBindContextBase::sourcePathIdsPropertyKey,
           0,
           0)});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto instance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(instance != nullptr);
  artboard->bindViewModelInstance(instance);
  artboard->advance(0.0f);
  CHECK(artboard->resolve(1)->as<rive::Node>()->x() == 0.0f);
}

TEST_CASE(
    "a list bound through a converter that gives no list is left alone",
    "[file][malformed]")
{
  struct Consumer
  {
    uint16_t type;
    uint16_t listKey;
  };
  auto consumer = GENERATE(
      Consumer{
          rive::ArtboardComponentListBase::typeKey,
          rive::ArtboardComponentListBase::listSourcePropertyKey},
      Consumer{
          rive::ListPathBase::typeKey,
          rive::ListPathBase::listSourcePropertyKey},
      Consumer{
          rive::TextBase::typeKey,
          rive::TextBase::textRunListSourcePropertyKey});
  RivWriter riv;
  // Gives back nothing for a boolean, which the list used to read as its
  // rows.
  riv.record(rive::DataConverterNumberToListBase::typeKey);
  riv.record(rive::ViewModelBase::typeKey);
  riv.record(rive::ViewModelPropertyBooleanBase::typeKey);
  riv.record(rive::ViewModelInstanceBase::typeKey);
  riv.record(rive::ViewModelInstanceBooleanBase::typeKey);
  riv.record(
      rive::ArtboardBase::typeKey,
      {{rive::ArtboardBase::viewModelIdPropertyKey, 0}});
  riv.record(rive::ShapeBase::typeKey);
  riv.record(consumer.type, {{rive::ComponentBase::parentIdPropertyKey, 1}});
  riv.record(
      rive::DataBindContextBase::typeKey,
      {{rive::DataBindBase::propertyKeyPropertyKey, consumer.listKey},
       {rive::DataBindBase::converterIdPropertyKey, 0},
       RivWriter::path(
           rive::DataBindContextBase::sourcePathIdsPropertyKey,
           0,
           0)});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  REQUIRE(file->artboard()->objects()[2] != nullptr);
  auto artboard = file->artboardDefault();
  auto instance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(instance != nullptr);
  artboard->bindViewModelInstance(instance);
  artboard->advance(0.0f);
}

TEST_CASE(
    "a list item leaves alone an index symbol of another kind",
    "[file][malformed]")
{
  rive::ViewModelInstanceNumber number;
  number.propertyValue(2.0f);
  auto instance = rive::make_rcp<rive::ViewModelInstance>();
  instance->propertyValue(rive::SymbolType::itemIndex, &number);
  rive::ViewModelInstanceListItem item;
  item.viewModelInstance(instance);
  // Used to write the index into the number as a list index.
  item.assignListIndex(7);
  CHECK(number.propertyValue() == 2.0f);
}

TEST_CASE(
    "a scroll bar constraint with no parent is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::LayoutComponentBase::typeKey);
  riv.record(
      rive::LayoutComponentBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  riv.record(
      rive::ScrollConstraintBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 2}});
  // Its scroll constraint is there, which used to be all it checked.
  riv.record(
      rive::ScrollBarConstraintBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 99},
       {rive::ScrollBarConstraintBase::scrollConstraintIdPropertyKey, 3}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[3] != nullptr);
  CHECK(file->artboard()->objects()[4] == nullptr);
}

TEST_CASE(
    "a direct blend animation with an unknown source needs its input",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  riv.record(
      rive::StateTransitionBase::typeKey,
      {{rive::StateTransitionBase::stateToIdPropertyKey, 3}});
  riv.record(rive::BlendStateDirectBase::typeKey);
  // Plays as an input, and the machine has none.
  riv.record(
      rive::BlendAnimationDirectBase::typeKey,
      {{rive::BlendAnimationDirectBase::blendSourcePropertyKey, 3}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  machine->advanceAndApply(0.1f);
}

TEST_CASE(
    "a nested artboard keeps one bind path however many it is given",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::DataBindPathBase::typeKey);
  // Two empty paths of its own, after the path record above.
  riv.record(
      rive::NestedArtboardBase::typeKey,
      {{rive::NestedArtboardBase::dataBindPathIdsPropertyKey, 0},
       {rive::NestedArtboardBase::dataBindPathIdsPropertyKey, 0}});
  CHECK(importResult(riv.bytes()) == rive::ImportResult::success);
}

TEST_CASE("a bindable property nothing takes is freed", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::BindablePropertyNumberBase::typeKey);
  importResult(riv.bytes());
}

TEST_CASE("a keyed property with no keyframes is skipped", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  // Applying it used to read the keyframe before its first.
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto animation = artboard->animationAt(0);
  REQUIRE(animation != nullptr);
  animation->advanceAndApply(0.1f);
}

TEST_CASE(
    "a blend state resets a keyed property with no keyframes to its own value",
    "[file][malformed]")
{
  // The reset used to read a color keyframe on a number as a number's.
  auto keyFrame = GENERATE(
      (uint16_t)rive::KeyFrameDoubleBase::typeKey,
      (uint16_t)rive::KeyFrameColorBase::typeKey);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  // The reset used to store no value for it, and read the next key as one.
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::yPropertyKey}});
  riv.record(keyFrame);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  riv.record(
      rive::StateTransitionBase::typeKey,
      {{rive::StateTransitionBase::stateToIdPropertyKey, 3}});
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(
      rive::BlendState1DInputBase::typeKey,
      {{rive::LayerStateBase::flagsPropertyKey,
        (uint32_t)rive::LayerStateFlags::Reset}});
  riv.record(
      rive::BlendAnimation1DBase::typeKey,
      {{rive::BlendAnimationBase::animationIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  machine->advanceAndApply(0.1f);
  CHECK(artboard->resolve(1)->as<rive::Node>()->x() == 0.0f);
}

// Imports eagerly or with deferred decoding, where the first artboard is never
// deferred, and returns the second.
static rive::Artboard* importSecondArtboard(
    const RivWriter& riv,
    bool deferDecoding,
    rive::rcp<rive::File>& file)
{
  rive::FileImportOptions options;
  options.deferDecoding = deferDecoding;
  file = rive::File::import(
      riv.bytes(),
      &gNoOpFactory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(file != nullptr);
  REQUIRE(file->artboardCount() == 2);
  auto instance = file->artboardAt(1);
  REQUIRE(instance != nullptr);
  for (size_t i = 0; i < instance->animationCount(); i++)
  {
    auto animation = instance->animationAt(i);
    animation->advanceAndApply(0.5f);
    animation->advanceAndApply(0.5f);
  }
  return file->artboard(1);
}

TEST_CASE(
    "a keyframe of another type than its property's first is dropped",
    "[file][malformed]")
{
  bool deferDecoding = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::NodeBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(
      rive::KeyFrameDoubleBase::typeKey,
      {{rive::InterpolatingKeyFrameBase::interpolationTypePropertyKey, 1}});
  // Interpolating to it used to read it as a number keyframe.
  riv.record(
      rive::KeyFrameColorBase::typeKey,
      {{rive::KeyFrameBase::framePropertyKey, 60}});
  riv.record(
      rive::KeyFrameDoubleBase::typeKey,
      {{rive::KeyFrameBase::framePropertyKey, 120}});
  rive::rcp<rive::File> file;
  auto artboard = importSecondArtboard(riv, deferDecoding, file);
  REQUIRE(artboard->animationCount() == 1);
  REQUIRE(artboard->animation(0)->numKeyedObjects() == 1);
  auto keyedObject = artboard->animation(0)->getObject(0);
  REQUIRE(keyedObject->numKeyedProperties() == 1);
  CHECK(keyedObject->getProperty(0)->numKeyFrames() == 2);
}

TEST_CASE(
    "a bind on a keyframe the import drops names no converter",
    "[file][malformed]")
{
  bool deferDecoding = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::DataConverterBooleanNegateBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::NodeBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(rive::KeyFrameDoubleBase::typeKey);
  riv.record(
      rive::KeyFrameColorBase::typeKey,
      {{rive::KeyFrameBase::framePropertyKey, 60}});
  // Dropped with the color keyframe it's on, but a body not yet decoded
  // used to report its converter.
  riv.record(
      rive::DataBindBase::typeKey,
      {{rive::DataBindBase::converterIdPropertyKey, 0}});
  rive::FileImportOptions options;
  options.deferDecoding = deferDecoding;
  auto file = rive::File::import(
      riv.bytes(),
      &gNoOpFactory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(file != nullptr);
  REQUIRE(file->artboardAt(1) != nullptr);
  auto animation = file->artboard(1)->animation(0);
  REQUIRE(animation != nullptr);
  CHECK(animation->hasDeferredBody() == deferDecoding);
  CHECK(!animation->anyKeyFrameBindConverter(
      [](rive::DataConverter*) { return true; }));
}

TEST_CASE(
    "a keyframe after the next animation starts joins no earlier property",
    "[file][malformed]")
{
  bool deferDecoding = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::NodeBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  riv.record(rive::KeyFrameDoubleBase::typeKey);
  riv.record(rive::LinearAnimationBase::typeKey);
  // Used to join the first animation's property, unless decoding was
  // deferred.
  riv.record(
      rive::KeyFrameDoubleBase::typeKey,
      {{rive::KeyFrameBase::framePropertyKey, 30}});
  rive::rcp<rive::File> file;
  auto artboard = importSecondArtboard(riv, deferDecoding, file);
  REQUIRE(artboard->animationCount() == 2);
  REQUIRE(artboard->animation(0)->numKeyedObjects() == 1);
  auto keyedObject = artboard->animation(0)->getObject(0);
  REQUIRE(keyedObject->numKeyedProperties() == 1);
  CHECK(keyedObject->getProperty(0)->numKeyFrames() == 1);
  CHECK(artboard->animation(1)->numKeyedObjects() == 0);
}

TEST_CASE(
    "a callback keyframe on a property that isn't a callback is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(rive::LinearAnimationBase::typeKey);
  riv.record(
      rive::KeyedObjectBase::typeKey,
      {{rive::KeyedObjectBase::objectIdPropertyKey, 1}});
  riv.record(
      rive::KeyedPropertyBase::typeKey,
      {{rive::KeyedPropertyBase::propertyKeyPropertyKey,
        rive::NodeBase::xPropertyKey}});
  // Used to be applied as an interpolating keyframe.
  riv.record(rive::KeyFrameCallbackBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto animation = artboard->animationAt(0);
  REQUIRE(animation != nullptr);
  animation->advanceAndApply(0.1f);
}

TEST_CASE(
    "a scroll constraint outside a layout is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  // Used to read the node and the artboard as its content and viewport.
  riv.record(
      rive::ScrollConstraintBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  // The artboard is a layout, but has no parent to be the viewport.
  riv.record(
      rive::ScrollConstraintBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[2] == nullptr);
  CHECK(file->artboard()->objects()[3] == nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE("a converter group that holds itself imports", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::DataConverterGroupBase::typeKey);
  // Cloning the group for the bind used to recurse without end.
  riv.record(
      rive::DataConverterGroupItemBase::typeKey,
      {{rive::DataConverterGroupItemBase::converterIdPropertyKey, 0}});
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  riv.record(
      rive::DataBindBase::typeKey,
      {{rive::DataBindBase::converterIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE("a feather on a fill with no color updates", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::FillBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  // Used to set its strength on a render paint the fill never made.
  riv.record(
      rive::FeatherBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE("a path vertex outside a path is dropped", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  // Moving it used to tell the node it was a path.
  riv.record(
      rive::StraightVertexBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[2] == nullptr);
}

TEST_CASE(
    "a transition that leads nowhere leaves its layer running",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::AnyStateBase::typeKey);
  riv.record(rive::ExitStateBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  // Joins the first layer's entry state after that layer resolved, so it
  // leads nowhere. Taken at once, and the layer used to advance the state it
  // then lacked.
  riv.record(rive::StateTransitionBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardDefault();
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.1f);
  machine->advanceAndApply(0.1f);
}

TEST_CASE(
    "a deferred body that fails to decode forgets a bind into its artboard",
    "[file][malformed]")
{
  RivWriter riv;
  // The first artboard is never deferred.
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  // Targets the artboard, which used to keep it after the body was freed.
  riv.record(rive::DataBindBase::typeKey);
  riv.record(rive::StateMachineBase::typeKey);
  riv.record(rive::StateMachineLayerBase::typeKey);
  riv.record(rive::EntryStateBase::typeKey);
  // Leads to a state the layer doesn't have, which fails the read when the
  // next layer starts.
  riv.record(
      rive::StateTransitionBase::typeKey,
      {{rive::StateTransitionBase::stateToIdPropertyKey, 9}});
  riv.record(rive::StateMachineLayerBase::typeKey);
  rive::FileImportOptions options;
  options.deferDecoding = true;
  auto file = rive::File::import(
      riv.bytes(),
      &gNoOpFactory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(file != nullptr);
  file->artboardAt(1);
  CHECK(file->artboard(1)->failedToDecode());
}

TEST_CASE(
    "a foreground drawable outside a layout is dropped",
    "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  // Used to read the node as a layout.
  riv.record(
      rive::ForegroundLayoutDrawableBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  CHECK(file->artboard()->objects()[2] == nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE(
    "a text style that names its own artboard gets no artboard",
    "[file][malformed]")
{
  bool deferDecoding = GENERATE(false, true);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(rive::ArtboardBase::typeKey);
  // Each instance of the artboard used to make another for the style.
  riv.record(
      rive::TextStyleGlobalBase::typeKey,
      {{rive::TextStyleGlobalBase::artboardIdPropertyKey, 1}});
  rive::FileImportOptions options;
  options.deferDecoding = deferDecoding;
  auto file = rive::File::import(
      riv.bytes(),
      &gNoOpFactory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardAt(1);
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);
}

TEST_CASE(
    "a dropped object takes a chain of any depth under it along",
    "[file][malformed]")
{
  const uint32_t depth = 300;
  bool parentsFirst = GENERATE(true, false);
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  // Dropped for having no path above it. Past 100 levels the nodes under it
  // used to stay, with no parent to attach to.
  riv.record(rive::StraightVertexBase::typeKey);
  for (uint32_t i = 0; i < depth; i++)
  {
    uint32_t id = i + 2;
    uint32_t parent = parentsFirst ? id - 1 : id + 1;
    if (!parentsFirst && i == depth - 1)
    {
      parent = 1;
    }
    riv.record(
        rive::NodeBase::typeKey,
        {{rive::ComponentBase::parentIdPropertyKey, parent}});
  }
  // Kept: nothing above it is dropped.
  riv.record(rive::NodeBase::typeKey);
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  auto& objects = file->artboard()->objects();
  REQUIRE(objects.size() == depth + 3);
  for (uint32_t id = 1; id < depth + 2; id++)
  {
    REQUIRE(objects[id] == nullptr);
  }
  CHECK(objects[depth + 2] != nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE("components whose parents loop are dropped", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 1}});
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 3}});
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 2}});
  // Hangs off the loop without being part of it.
  riv.record(
      rive::ShapeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 3}});
  riv.record(
      rive::NodeBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0}});
  auto file = rive::File::import(riv.bytes(), &gNoOpFactory);
  REQUIRE(file != nullptr);
  const auto& objects = file->artboard()->objects();
  for (size_t i = 1; i <= 4; i++)
  {
    CHECK(objects[i] == nullptr);
  }
  CHECK(objects[5] != nullptr);
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);
}

TEST_CASE("a second backboard is refused", "[file][malformed]")
{
  RivWriter riv;
  riv.record(rive::ArtboardBase::typeKey);
  // Nests its own artboard, which the first backboard would let through if
  // the second made it resolve now.
  riv.record(
      rive::NestedArtboardBase::typeKey,
      {{rive::ComponentBase::parentIdPropertyKey, 0},
       {rive::NestedArtboardBase::artboardIdPropertyKey, 0}});
  riv.record(rive::BackboardBase::typeKey);
  CHECK(importResult(riv.bytes()) == rive::ImportResult::malformed);
}
