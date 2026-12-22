/*
 * Copyright 2026 Rive
 */

// Imports the input as a .riv, eagerly and with deferred decoding, and
// advances every artboard, state machine and animation in it once.

#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "utils/no_op_factory.hpp"

using namespace rive;

static void importAndAdvance(Span<const uint8_t> bytes, bool deferDecoding)
{
  NoOpFactory factory;
  FileImportOptions options;
  options.deferDecoding = deferDecoding;
  rcp<File> file = File::import(
      bytes,
      &factory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  if (file == nullptr)
  {
    return;
  }
  const float elapsedSeconds = 1.0f / 60.0f;
  for (size_t i = 0; i < file->artboardCount(); i++)
  {
    std::unique_ptr<ArtboardInstance> artboard = file->artboardAt(i);
    if (artboard == nullptr)
    {
      continue;
    }
    artboard->advance(elapsedSeconds);
    for (size_t j = 0; j < artboard->stateMachineCount(); j++)
    {
      if (auto stateMachine = artboard->stateMachineAt(j))
      {
        stateMachine->advanceAndApply(elapsedSeconds);
      }
    }
    for (size_t j = 0; j < artboard->animationCount(); j++)
    {
      if (auto animation = artboard->animationAt(j))
      {
        animation->advanceAndApply(elapsedSeconds);
      }
    }
  }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
  Span<const uint8_t> bytes(data, size);
  importAndAdvance(bytes, false);
  importAndAdvance(bytes, true);
  return 0;
}
