#include "rive/generated/script_export_base.hpp"
#include "rive/script_export.hpp"

using namespace rive;

Core* ScriptExportBase::clone() const
{
  auto cloned = new ScriptExport();
  cloned->copy(*this);
  return cloned;
}
